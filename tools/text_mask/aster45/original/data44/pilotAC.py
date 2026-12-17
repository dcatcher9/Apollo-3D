from renderAC import *
from concurrent.futures import ThreadPoolExecutor
from PIL import ImageOps
import time
def verify(u):
 if u in bg:
  im=read_frame(bg[u])
  return u,bg[u]['bgr_sha256']
 a=native(u)
 return u,signature([a])
def review(i):
 arm='expanded'
 out=[];row=None
 for a in arms:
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
files=['renderAC.py','phrasesAB.py','plan-ab.json','pilotAC.py','pairY.py','sharedY.py','gridPilotV.py','mixedY.py']
def check():
 assert cudaY.identity()==get(W/'gpu-y.json')['packages']
 for f,d in plan['files'].items():assert sha(W/f)==d
 for f,d in plan['prior']['files'].items():assert sha(Y/f)==d
 return dict(files={f:sha(W/f)for f in files},fonts=font_hashes(),characters=glyph_check(),runtime=runtime,packages=cudaY.identity(),simple=sha(code/'simple.py'))
if __name__=='__main__':
 st=time.monotonic();meta=check()
 groups=defaultdict(list)
 for i,u in enumerate(plan['arms']['background']['expanded']):
  groups[plan['background'][u]['g'],*choice(i)].append(i)
 pick=sorted({*range(30),*(v[0]for v in groups.values())})
 show=[next(i for i in pick if choice(i)==(m,negative[k%3]))for k,m in enumerate(modes)]
 board=Image.new('RGB',(1200,len(show)*248))
 with ThreadPoolExecutor(6)as pool:
  logs={}
  for i,(items,row)in zip(pick,pool.map(review,pick)):
   logs[i]=items
   if row:board.paste(row,(0,248*show.index(i)))
  board.save(W/'pilotAC.jpg',quality=94)
  print('pair samples',len(pick),time.monotonic()-st,flush=True)
  for i,(items,row)in zip(show,pool.map(review,show)):assert items==logs[i]
  audit={}
  for u,dig in pool.map(verify,[*plan['text'],*bg]):
   audit[u]=dig
   if len(audit)%1000==0:print(len(audit),round(time.monotonic()-st),flush=True)
 assert len(set(audit[k][0]for k in plan['text']))==len(plan['text'])
 assert not torch.cuda.is_initialized()
 save('pilot-ac.json',dict(**meta,review=logs,replay=show,grid_modes=len(groups),raw=audit,board=sha(W/'pilotAC.jpg')))
 print('passed',len(audit),len(groups),len(logs),flush=True)
