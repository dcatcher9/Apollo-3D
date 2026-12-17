"""New time samples from pre-existing train-only media. No model predictions and no automatic labels."""
from env45 import *
from concurrent.futures import ThreadPoolExecutor,as_completed
sys.path.append('E:/ApolloDev/venvs/artistic-policy/Lib/site-packages')
os.environ['OPENCV_OPENCL_RUNTIME']='disabled'
import cv2
cv2.setNumThreads(1)
root=V/'additional'
def phash(x):
 gray=cv2.cvtColor(cv2.resize(x,(32,32),interpolation=cv2.INTER_AREA),cv2.COLOR_BGR2GRAY)
 d=cv2.dct(gray.astype(np.float32))[:8,:8].reshape(-1)[1:]
 return int.from_bytes(np.packbits(d>np.median(d)).tobytes(),'big')
def plan():
 check(get(V/'baseline.json')['files'])
 src=get(W/'training-sources-x.json')
 train=get(W/'training-background-z.json')
 tx={r['id']for r in get(W/'training-text-x.json')}
 used=defaultdict(list)
 for r in train:used[r['id']].append(r)
 assert len(used)==379 and len(tx)==116
 split=get(W/'guard-x.json')['families']
 withheld=set(get(W/'credits-x.json')['prior_held'])|set(get(W/'identity-x.json')['exclude'])
 with (old/'evaluation-quarantine.csv').open(encoding='utf-8-sig',newline='')as f:
  reserved={t for r in csv.DictReader(f)for t in r['member_ids'].split(' / ')}
 assert not (set(used)&reserved)
 checks=[V/'baseline.json',V/'extra45.py',W/'training-background-z.json',W/'training-text-x.json',W/'training-sources-x.json',old/'evaluation-quarantine.csv',W/'group-x.json']
 entries=[];skip=Counter()
 for k,li in sorted(used.items()):
  a=li[0];s=a['family'];j=a['uid'][:2];r=src[s]
  assert all(q['family']==s and q['source']==r['path'] for q in li) and r['id']==k
  assert split[s]=='train' and s not in withheld and r['path'].startswith('raw/')
  doc=W/f'review{j}/{k}.json';d=get(doc)
  if k in tx:skip['has_native_text']+=1;continue
  if d['nonincreasing'] or not all(q['timing_ok']for q in li):skip['timing']+=1;continue
  if d['decoded']/d['fps']<21 or min(q['hw'][0]for q in li)<540:skip['short_or_low_resolution']+=1;continue
  assert d['video']==r['sha256'] and d['id']==k
  for q in li:assert any(t['frame']==q['frame']and t['bgr_sha256']==q['bgr_sha256']for t in d['records'])
  checks.append(doc)
  entries.append(dict(id=k,family=s,sha256=r['sha256'],path=r['path'],review=doc.relative_to(W).as_posix(),existing=[q['sec']for q in li],hw=a['hw'],samples=d['sampled']))
 entries.sort(key=lambda r:hashlib.sha256(('4127'+r['id']).encode()).digest())
 print('eligible',len(entries),skip,flush=True)
 save45('train-extra-plan.json',dict(runtime=runtime,cv=cv2.__version__,files=refs(checks),entries=entries,skipped=skip,scope='Existing historical training sources only. One more sampling pass, exclude all old timepoints, no model use. Candidate only. Require later cross-pool similarity review, per-frame human labels, original-resolution replay and fresh split checks before use.'))
def task(r):
 k=r['id'];out=root/(k+'.json')
 if out.exists():
  ok=get(out);assert ok['plan']==sha(V/'train-extra-plan.json')
  for x in ok['candidates']:assert sha(root/(x['uid']+'.jpg'))==x['preview']
  return len(ok['candidates'])
 assert shutil.disk_usage(V).free>18*2**30
 a=get(W/r['review']);path=W/r['path']
 assert sha(path)==a['video']==r['sha256']
 rows=a['records'];marks={q['frame']:q for q in rows}
 hashes=[int(e['phash'],16)for e in rows];seen={q['bgr_sha256']for q in rows}
 cap=cv2.VideoCapture(str(path),cv2.CAP_FFMPEG,[cv2.CAP_PROP_N_THREADS,2])
 assert cap.isOpened()
 frame=-1;last=-1e10;diff=Counter();pool=[];prior=0
 try:
  while cap.grab():
   frame+=1;t=cap.get(cv2.CAP_PROP_POS_MSEC)/1000
   if not np.isfinite(t) or t<=last:diff['timing']+=1
   last=t
   if frame in marks:
    ok,x=cap.retrieve();q=marks[frame]
    if not ok or abs(t-q['sec'])>1.e-5 or hashlib.sha256(x.tobytes()).hexdigest()!=q['bgr_sha256']:diff['mismatch']+=1
    else:prior+=1
    continue
   if t<.6 or t>a['decoded']/a['fps']-.6:continue
   if min(abs(t-e)for e in r['existing'])<1.5 or min(abs(t-e['sec'])for e in rows)<.21:continue
   if pool and t-pool[-1]['sec']<.38:continue
   ok,x=cap.retrieve()
   if not ok or list(x.shape[:2])!=r['hw']:diff['decode']+=1;continue
   ph=phash(x);gap=min((ph^v).bit_count()for v in hashes)
   if gap<11:continue
   thumb=cv2.resize(x,(128,72),interpolation=cv2.INTER_AREA)
   gray=cv2.cvtColor(thumb,cv2.COLOR_BGR2GRAY)
   if gray.std()<12 or (gray<8).mean()>.68 or (gray>247).mean()>.68:continue
   dig=hashlib.sha256(x.tobytes()).hexdigest()
   if dig in seen:continue
   scale=min(352/x.shape[1],198/x.shape[0])
   small=cv2.resize(x,(round(x.shape[1]*scale),round(x.shape[0]*scale)),interpolation=cv2.INTER_AREA)
   ok,jpg=cv2.imencode('.jpg',small,[cv2.IMWRITE_JPEG_QUALITY,90]);assert ok
   pool.append(dict(uid=f't{k}_{frame}',frame=frame,sec=t,phash=f'{ph:016x}',gap=gap,bgr_sha256=dig,preview=hashlib.sha256(jpg.tobytes()).hexdigest(),jpg=jpg))
 finally:cap.release()
 if frame+1!=a['decoded']or prior!=len(marks):diff['incomplete']+=1
 selected=[]
 if not diff:
  for v in sorted(pool,key=lambda q:(-q['gap'],q['frame'])):
   if len(selected)>=32:break
   if any(abs(v['sec']-u['sec'])<1.5 or (int(u['phash'],16)^int(v['phash'],16)).bit_count()<11 for u in selected):continue
   fp=root/(v['uid']+'.jpg');buf=v.pop('jpg')
   if not fp.exists():
    with fp.open('xb')as h:h.write(buf.tobytes())
   assert sha(fp)==v['preview'];selected.append(v)
 save45(out.relative_to(V),dict(id=k,family=r['family'],plan=sha(V/'train-extra-plan.json'),prior=prior,frames=frame+1,issues=diff,eligible=len(pool),candidates=sorted(selected,key=lambda v:v['frame'])))
 return len(selected)
if __name__=='__main__':
 if sys.argv[2]=='plan':plan()
 else:
  info=get(V/'train-extra-plan.json')
  assert info['runtime']==runtime and info['cv']==cv2.__version__;check(info['files'])
  root.mkdir(exist_ok=True)
  assert root.resolve()==root
  n=0
  with ThreadPoolExecutor(2)as ex:
   jobs=[ex.submit(task,r)for r in info['entries'][:int(sys.argv[2])]]
   for idx,f in enumerate(as_completed(jobs),1):
    n+=f.result()
    if idx%10==0 or idx==len(jobs):print(idx,n,round(shutil.disk_usage(V).free/2**30,2),flush=True)

