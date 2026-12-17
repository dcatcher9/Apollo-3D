from render45 import *
from concurrent.futures import ThreadPoolExecutor
from PIL import ImageOps
import time
def verify(u):
 if u in bg:
  im=read_frame(u)
  return u,pool[u]['rgb']
 a=native(u)
 return u,signature([a])
def review(i):
 arm='expanded'
 out=[];row=None
 for a in levels:
  pair,item=generate(a,i)
  out.append(item)
  (n,mn),(p,mp)=pair
  yes=mp[...,0]>=38
  assert not mn.any() and not mp[...,1][yes].any() and not mp[...,2].any()
  item['diff']=float((p-n).abs()[:,yes].mean())
  assert item['diff']>.015,(a,item)
  if i in show and a==arm:
   row=Image.new('RGB',(1200,248));draw=ImageDraw.Draw(row)
   for j,x in enumerate([n,p,p]):
    im=(x.permute(1,2,0)*255).round().byte().numpy()
    if j==2:
     im[mp[...,1].numpy()>0]=[255,135,25];im[yes.numpy()]=[0,255,145]
    row.paste(ImageOps.pad(Image.fromarray(im),(399,224)),(400*j,0))
   draw.text((4,226),f"{i}  {item['uid']}  {choice(i)}  {item['info']['grid']}  {item['info']['height_positive']}")
 assert out[0]['attempt']==out[1]['attempt']
 return out,row
def meta():
 for f in ['matched-abc','pool-abc','loss-abc','screened-abc','targets']:
  env.check(get(V/(f+'.json'))['files'])
 assert cudaY.identity()==get(W/'gpu-y.json')['packages']
 for f,d in plan['prior']['files'].items():assert sha(Y/f)==d
 files=[*[V/n for n in ['pilot45.py','render45.py','matched-abc.json','pool-abc.json','loss-abc.json','lossAudit45.py','env45.py']],*[W/n for n in ['renderAC.py','phrasesAB.py','pairY.py','sharedY.py','pilotAC.py','gridPilotV.py','mixedY.py','gpu-y.json','load44.py','cudaY.py']],code/'simple.py']
 return dict(files=env.refs(files),fonts=font_hashes(),characters=glyph_check(),runtime=runtime,packages=cudaY.identity(),simple=sha(code/'simple.py'))
def factorial(step):
 out={}
 for arm in arms:
  rows,rec=batch_at(arm,step)
  raw=signature(rows);assert len(rows)==12 and sorted(rec['order'])==list(range(12))
  order=rec['order'];dig=[raw[2*order.index(i):2*order.index(i)+2]for i in range(12)]
  for i,p in enumerate(rec['pairs']):assert dig[2*i]+dig[2*i+1]==p['dig']
  out[arm]=dict(dig=dig,pairs=rec['pairs'],real=rec['real'],order=order)
 for a,b in [('control','text'),('background','expanded')]:
  assert out[a]['pairs']==out[b]['pairs'] and out[a]['dig'][:10]==out[b]['dig'][:10]
 for a,b in [('control','background'),('text','expanded')]:
  assert out[a]['real']==out[b]['real'] and out[a]['dig'][10:]==out[b]['dig'][10:]
 assert all(out[a]['order']==out['control']['order']for a in arms)
 return out
if __name__=='__main__':
 st=time.monotonic();proof=meta()
 groups=defaultdict(list);fresh=[]
 for i,u in enumerate(plan['arms']['background']['expanded']):
  groups[bg[u]['g'],*choice(i)].append(i)
  if pool[u]['new']:fresh.append(i)
 pick=sorted({*range(30),*(v[0]for v in groups.values()),*fresh[::120]})
 show=[next((i for i in fresh if choice(i)==(m,negative[k%3])),next(i for i in pick if choice(i)==(m,negative[k%3])))for k,m in enumerate(modes)]
 pick=sorted(set(pick)|set(show));board=Image.new('RGB',(1200,len(show)*248))
 with ThreadPoolExecutor(4)as workers:
  logs={}
  for i,(items,row)in zip(pick,workers.map(review,pick)):
   logs[i]=items
   if row:board.paste(row,(0,248*show.index(i)))
  f=V/'pilot-abc.jpg';board.save(f,quality=94)
  print('pair samples',len(pick),len(groups),time.monotonic()-st,flush=True)
  for i,(items,row)in zip(show,workers.map(review,show)):assert items==logs[i]
  steps=sorted({0,plan['steps']-1,plan['replacement'][0][0]//2,plan['replacement'][-1][0]//2})
  combos={j:factorial(j) for j in steps};print('crossed',steps,flush=True)
  audit={}
  for u,dig in workers.map(verify,[*plan['text'],*bg]):
   audit[u]=dig
   if len(audit)%1200==0:print(len(audit),round(time.monotonic()-st),flush=True)
 assert len(set(audit[k][0]for k in plan['text']))==len(plan['text'])
 assert not torch.cuda.is_initialized()
 env.save45('pilot-abc.json',dict(**proof,review=logs,replay=show,grid_modes=len(groups),factorial=combos,raw=audit,board=sha(f),scope='CPU pilot only. No full training draws or scores claimed. Check interval segregation before training.'))
 print('passed',len(audit),len(groups),len(logs),flush=True)
