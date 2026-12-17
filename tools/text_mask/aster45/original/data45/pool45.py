"""Training-only provenance, decoded content and labels. No predictions or candidate scoring."""
from extra45 import *
def build(tag):
 files=[V/'pool45.py',V/'extra45.py',V/'native-eval.json',V/'timed-abcd.json',V/'prior-replay.json',V/f'screened-{tag}.json',V/'queue-d.json',V/'packets.json',old/'frames-train.csv',W/'plan-ab.json',W/'training-text-x.json',W/'training-background-z.json',W/'training-manifest-x.json',W/'training-sources-x.json',W/'group-x.json',W/'guard-x.json',old/'evaluation-quarantine.csv']
 native,timed,prior,new,queue,pk=[get(p)for p in files[2:8]]
 for d in (native,timed,prior,new,queue,pk):check(d['files'])
 assert not native['failed'] and not native['repeats'] and set(native['order'])==set(timed['windows'])
 evaluated={}
 for k in native['order']:
  for i,h in enumerate(get(V/f'intervals/{k}.json')['rgb']):evaluated[h]=[k,i]
 with (old/'evaluation-quarantine.csv').open(encoding='utf-8-sig',newline='')as f:
  locked=set(t for r in csv.DictReader(f)for t in r['member_ids'].split(' / '))|set(queue['quarantine'])
 with (old/'frames-train.csv').open(encoding='utf-8-sig',newline='')as f: rows={r['uid']:r for r in csv.DictReader(f)}
 p=get(W/'plan-ab.json');assert len(rows)==6838 and set(rows)==set(p['text'])|set(p['background'])
 bg=get(W/'training-background-z.json');tx=get(W/'training-text-x.json')
 previous={r['uid']:r for r in bg+tx}
 sources=get(W/'training-sources-x.json');guard=get(W/'guard-x.json')['families']
 groups=get(W/'group-x.json')['groups']
 accepted={};held={};collide={};seen={};tokens={}
 for u,r in rows.items():
  if r['id']in prior['holds'] or u in new['previous_hold']:held[u]=r['id'];continue
  q=previous.get(u)
  if q:assert q['id']==r['id'] and q['frame']==int(r['frame'])
  else:assert u.startswith('r')and r['id'].startswith('legacy:')
  tokens[u]=(r['id'],r['kind'],W/r['file'],r['sha256'],W/r['label']if r['label']else None,r['label_sha256'],q)
 assert len(held)==35
 for q in new['rows']:
  u=q['uid'];assert u not in rows and q['id']not in pk['bad']
  mask=None;target=''
  if q['label']=='native':
   source=V/'targets.json';files.append(source);d=get(source);check(d['files']);fixed=d['rows'][u]
   assert fixed['blocks']==q['blocks']
   mask=Path(fixed['source_label']);target=fixed['target']
  tokens[u]=(q['id'],'text'if q['label']=='native'else 'background',V/q['path'],q['image'],mask,target,q)
 def verify(u):
  k,kind,path,digest,label,target,q=tokens[u];assert k not in locked
  data=path.read_bytes();assert hashlib.sha256(data).hexdigest()==digest
  x=cv2.imdecode(np.frombuffer(data,'uint8'),cv2.IMREAD_COLOR)
  xh=hashlib.sha256(x.tobytes()).hexdigest()
  if q:
   f=q['family'];assert guard[f]=='train' and sources[f]['id']==k and q['bgr_sha256']==xh and list(x.shape[:2])==q['hw']
   src=groups[f]
  else:src=k
  rgb=hashlib.sha256(cv2.cvtColor(x,cv2.COLOR_BGR2RGB).tobytes()).hexdigest()
  if label:
   assert sha(label)==target and kind=='text'
   a=cv2.imread(str(label),-1);assert a.shape==(544,960,4)and a.dtype==np.uint8 and (a[:,:,0]>=38).any()
  else:assert kind=='background'
  return dict(id=k,group=src,kind=kind,path=str(path),sha256=digest,hw=list(x.shape[:2]),rgb=rgb,label=str(label)if label else '',target=target,new=u not in rows)
 with ThreadPoolExecutor(max_workers=2)as pool:
  for i,(u,t) in enumerate(zip(tokens,pool.map(verify,tokens))):
   if t['rgb']in evaluated:collide[u]=evaluated[t['rgb']];continue
   if t['rgb']in seen:collide[u]=['train',seen[t['rgb']]];continue
   seen[t['rgb']]=u;accepted[u]=t
   if i%1200==0:print(i,u,flush=True)
 counts=Counter(r['kind']for r in accepted.values());print(counts,len(collide),len(set(r['id']for r in accepted.values())),len(held))
 save45(f'pool-{tag}.json',dict(files=refs(files),rows=accepted,counts=counts,held=held,collisions=collide,runtime=runtime,scope='Training candidates, hashes and exact overlap only. Pending visual isolation, label and schedule review.'))
if __name__=='__main__':build(sys.argv[2])
