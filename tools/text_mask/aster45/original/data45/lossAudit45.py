"""Use actual model input, OpenCV decoding and CPU loss targets for every prospective native sample."""
from env45 import *
import cudaY,gridPilotV as grid
from load44 import sample,torch,cv2,simple,code
torch.set_num_threads(3)
def read(q):
 img=Path(q['path']);mask=Path(q['label'])
 assert sha(img)==q['sha256'] and sha(mask)==q['target']
 x=cv2.cvtColor(cv2.imread(str(img)),cv2.COLOR_BGR2RGB)
 assert list(x.shape[:2])==q['hw']and hashlib.sha256(x.tobytes()).hexdigest()==q['rgb']
 assert simple.TRAINING_KEYS==('stroke','ignore','deco','deco_ignore')
 a=cv2.imread(str(mask),-1)
 assert a.shape==(544,960,4) and a.dtype==np.uint8
 y=simple.model_input(torch.from_numpy(x))[0].contiguous()
 h,w=simple.net_size(*q['hw'])
 assert y.shape==(3,h,w)
 if q['id'].startswith('legacy:'):
  assert (h,w)==(544,960)
  y=torch.from_numpy(x).permute(2,0,1).float().contiguous()/255
 return y,cv2.resize(a,(w,h),interpolation=cv2.INTER_NEAREST_EXACT)
def audit(tag):
 files=[V/f'pool-{tag}.json',W/'training-manifest-x.json',V/'targets.json',V/'lossAudit45.py',W/'gridPilotV.py',W/'load44.py',code/'simple.py',W/'plan-ab.json']
 p=get(files[0]);check(p['files']);assert not p['collisions']
 labels={a['uid']:a for a in get(files[1])}
 labels.update(get(files[2])['rows'])
 reference=get(files[-1])['text']
 checks={};batches=defaultdict(list)
 def batch(rows):
  if not rows:return
  grid.audit_native(rows)
  for row in rows:
   u=row['uid'];m=row['measured']
   if u in reference:assert m['positive']==reference[u]['ink']
   checks[u]=m
  rows.clear()
 for u,q in p['rows'].items():
  if q['kind']!='text':continue
  raw=labels[u];assert raw['target']==q['target']
  x,l=read(q)
  h,w=l.shape[:2];b=batches[h,w];b.append(dict(uid=u,tensor=x,label=l,blocks=raw['blocks']))
  if len(b)==4:batch(b)
  if len(checks)%160==0 and not b:print(len(checks),flush=True)
 for rows in batches.values():batch(rows)
 assert len(checks)==p['counts']['text'] and not torch.cuda.is_initialized()
 groups=Counter(str(m['shape']) for m in checks.values())
 print(len(checks),groups)
 save45(f'loss-{tag}.json',dict(files=refs(files),checks=checks,groups=groups,runtime=runtime,torch=torch.__version__,scope='Actual native-grid Simple CPU loss targets, ignore masks, line targets and gradient direction. No fitting or predictions.'))
if __name__=='__main__':audit(sys.argv[2])
