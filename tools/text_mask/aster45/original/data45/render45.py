"""Round 45 matched 2x2 generator. Use the reviewed renderAC layout, deterministic content and explicit storage contract."""
import env45 as env
from renderAC import *
from lossAudit45 import read as load_native
V=env.V
tag='abc'
plan=get(V/f'matched-{tag}.json');pool=get(V/f'pool-{tag}.json')['rows']
arms=('control','background','text','expanded');levels=('control','expanded')
assert set(arms)==set(plan['factors'])
assert set(pool)==set(plan['text'])|set(plan['background'])
bg=plan['background']
def read_frame(u):
 r=pool[u];assert r['kind']=='background'
 img=cv2.cvtColor(cv2.imread(r['path']),cv2.COLOR_BGR2RGB)
 assert list(img.shape[:2])==bg[u]['hw'] and hashlib.sha256(memoryview(img)).hexdigest()==r['rgb']
 return img
@lru_cache(maxsize=1100)
def native(u):
 r=pool[u];assert r['kind']=='text'
 x,lab=load_native(r)
 assert (lab[:,:,0]>=simple.CUT).sum()==plan['text'][u]['ink']
 return x,torch.from_numpy(lab)
@lru_cache(maxsize=180)
def cached(u):return read_frame(u)
def generate(arm,i):
 ls=plan['arms']['background']
 u=ls[arm][i];other=ls[levels[1-levels.index(arm)]][i]
 rgb=cached(u) if arm=='control' else read_frame(u)
 h,w=rgb.shape[:2];alt=tuple(bg[other]['hw'])
 mode,neg=choice(i)
 for attempt in range(32):
  rc=spec('shared',i*32+attempt,mode,neg)
  try:
   data=layout(rgb,rc)
   if data is None:continue
   if (h,w)!=alt and layout(np.broadcast_to(np.uint8(0),(*alt,3)),rc)is None:continue
  except ValueError as exc:
   if 'fit' not in str(exc):raise
   continue
  pos,n,roi,ink,edge,tag,info=data
  lab=project(h,w,roi,ink,edge)
  xp,xn=[simple.model_input(torch.from_numpy(view(im,rc['quality'])))[0]for im in [pos,n]]
  if tag:
   gh,gw=info['grid'];x,y,b,a=info['neg'][0]
   area=np.s_[y*gh//h:math.ceil((y+a)*gh/h),x*gw//w:math.ceil((x+b)*gw/w)]
   assert not lab[area].any()and torch.equal(xn[:,area[0],area[1]],xp[:,area[0],area[1]])
  rows=[(xn,torch.from_numpy(np.zeros_like(lab))),(xp,torch.from_numpy(lab))]
  info.update(pixels=int((lab[:,:,0]>=simple.CUT).sum()),ignore=int((lab[:,:,1]>0).sum()))
  dig=signature(rows)
  assert info['pixels'] and info['ignore'] and dig[0]!=dig[2]
  return rows,dict(uid=u,i=i,dig=dig,attempt=attempt,info=info)
 raise ValueError((i,mode,neg,h,w,alt))
def batch_at(arm,j):
 bg_level,txt_level=plan['factors'][arm]
 rows=[];pairs=[];real=[]
 for i in range(5*j,5*j+5):
  a,r=generate(bg_level,i);rows.extend(a);pairs.append(r)
 for u in plan['arms']['text'][txt_level][2*j:2*j+2]:
  row=native(u);rows.append(row);real.append(u)
 order=list(range(12));random.Random(f'4127|order|{j}').shuffle(order)
 return [rows[i]for i in order],dict(j=j,pairs=pairs,real=real,order=order)
if __name__=='__main__':print(glyph_check(),len(dialog),len(titles['zh']))
