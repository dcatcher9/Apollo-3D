"""Matched arms. Validate layout on BOTH camera rasters, use no evaluation pixels."""
from env44 import *
import cudaY,pairY,sharedY,phrasesAB,threading
from sharedY import *
from gridPilotV import native_grid
torch.set_num_threads(1)
local=threading.local()
def load_font(name,size):
 ft=font.__wrapped__(name,size)
 if name.endswith('-VF.ttf'):ft.set_variation_by_axes([500])
 return ft
def safe_font(name,size):
 if not hasattr(local,'cache'):local.cache=lru_cache(120)(load_font)
 return local.cache(name,size)
pairY.font=safe_font
dialog.extend(tuple(line.split('|'))for line in phrasesAB.rows.splitlines())
for lang in titles:
 titles[lang].extend(phrasesAB.more[lang]);fonts[lang].extend(phrasesAB.extra[lang])
def glyph_check():
 chars={}
 for j,lang in enumerate(['zh','en','ja']):
  keys=set(''.join(r[j]for r in dialog)+''.join(titles[lang])+'0123456789'+(' /ROUNDPartDayEPISODEStageChapterSeason'if lang=='en' else '年月日'))-{' '}
  for name in fonts[lang]:
   ft=safe_font(name,48)
   def sig(k):
    g=ft.getmask(k)
    return g.size,bytes(g)
   miss={sig(k)for k in ['\uffff','\u0378',chr(0x10ffff)]}
   bad=[k for k in keys if sig(k)in miss or not any(sig(k)[1])]
   assert not bad,(name,bad)
   chars[name]=len(keys)
 return chars
plan=get(W/'plan-ab.json')
arms=('control','expanded')
bg={r['uid']:r for r in get(W/'training-background-z.json')}
txt={r['uid']:r for r in get(W/'training-text-x.json')}
mf={r['uid']:r for r in get(W/'training-manifest-x.json')}
assert set(bg)==set(plan['background'])and set(plan['text'])<=set(mf)
@lru_cache(maxsize=1100)
def native(u):
 assert u in plan['text']
 if u.startswith('r'):
  im,lab=sample(mf[u])
  x=torch.from_numpy(im).permute(2,0,1).float().contiguous()/255
 else:
  r=txt[u]
  a=native_grid(r,cv2.imread(str(W/'rawY'/(u+'.png'))))
  x,lab=a['tensor'],a['label']
 assert (lab[:,:,0]>=simple.CUT).sum()==plan['text'][u]['ink']
 return x,torch.from_numpy(lab)
@lru_cache(maxsize=180)
def cached(u):return read_frame(bg[u])
def choice(i):
 # Every 300 pairs have the same content and negative mix, independently shuffled.
 k,j=divmod(i,300)
 return schedule(k)[j]
@lru_cache(maxsize=400)
def schedule(k):
 a=[(m,n)for m,c in zip(modes,[20,18,12,12,6,10,10,6,6])for _ in range(c)for n in negative]
 random.Random(f'4127|schedule|{k}').shuffle(a)
 return a
def layout(rgb,rc):
 h,w=rgb.shape[:2];gh,gw=simple.net_size(h,w)
 pos,b,roi,ink,edge=paint(rgb,rc,False)
 n=rc['negative'];neg=rgb;small=[];tag=None
 if n=='corner':
  neg,small,tag,_,_=paint(rgb,{**rc,'lines':[rc['slug']]},True)
  if not any((r.stop+15)//16+1<=t.start//16 or (t.stop+15)//16+1<=r.start//16 for r,t in zip(roi,tag)):return
  pos[tag]=neg[tag]
 if n=='tiny':
  y,x=roi
  center=[(x.start+x.stop)/(2*w),(y.start+y.stop)/(2*h)]
  neg,small,*_=paint(rgb,{**rc,'anchor':center},True)
 def heights(boxes,vert):
  return [round(a*gh/h/(len(rc['lines'][0][1]) if vert else 1),3) for x,y,z,a in boxes]
 v=rc['mode']=='vertical'
 ph=heights(b,v);nh=heights(small,v and n=='tiny')
 if min(ph)<16 or max(nh,default=0)>11:return
 return pos,neg,roi,ink,edge,tag,dict(pos=b,neg=small,height_positive=ph,height_negative=nh,grid=[gh,gw])
def generate(arm,i):
 ls=plan['arms']['background']
 u=ls[arm][i];other=ls[arms[1-arms.index(arm)]][i]
 rgb=cached(u) if arm=='control' else read_frame(bg[u])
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
 rows=[];pairs=[];real=[]
 for i in range(5*j,5*j+5):
  a,r=generate(arm,i);rows.extend(a);pairs.append(r)
 for u in plan['arms']['text'][arm][2*j:2*j+2]:
  row=native(u);rows.append(row);real.append(u)
 order=list(range(12));random.Random(f'4127|order|{j}').shuffle(order)
 return [rows[i]for i in order],dict(j=j,pairs=pairs,real=real,order=order)
if __name__=='__main__':print(glyph_check(),len(dialog),len(titles['zh']))
