"""Reject historical and near-duplicate previews. Greedy in frozen source and frame order."""
from bank45 import *
from extra45 import root
from PIL import ImageDraw
def distance(x,arr):
 b=np.bitwise_xor(arr,np.uint64(x)).view('uint8').reshape(-1,8)
 return table[b].sum(1,dtype='uint16')
table=np.unpackbits(np.arange(256,dtype='uint8')[:,None],axis=1).sum(1).astype('uint8')
def matrix(a):
 return np.stack([features(a,pct/100)for pct in [0,5,10]],1)
def most(a,bank):
 best=np.full(len(a),-2.,dtype='float32');idx=np.zeros(len(a),dtype='int64')
 for mat in bank:
  y=(a.reshape(-1,576)@mat.T).reshape(len(a),3,-1).max(1)
  j=y.argmax(1);v=y[np.arange(len(y)),j];idx[v>best]=j[v>best];best=np.maximum(best,v)
 return idx,best
def grid(rows,start):
 out=Image.new('RGB',(4*352,5*220),'#202020')
 draw=ImageDraw.Draw(out)
 for j,r in enumerate(rows):
  x=j%4*352;y=j//4*220
  draw.text((x+6,y+3),f"{start+j:04}    {r['uid']}    {r['sec']:.1f}s")
  with Image.open(root/(r['uid']+'.jpg'))as im:out.paste(im,(x+(352-im.width)//2,y+20))
 return out
def main(n):
 q=get(V/'bank.json');check(q['products']);check(q['files'])
 spec=get(V/'train-extra-plan.json');check(spec['files'])
 assert n<=len(spec['entries'])
 inputs=[V/'train-extra-plan.json',V/'bank.json',V/'filter45.py']
 totals=Counter();rows=[];imgs=[];oldkeys=list(q['prior']);oldhash=np.asarray(list(q['prior'].values()),dtype='uint64')
 for r in spec['entries'][:n]:
  f=root/(r['id']+'.json');d=get(f);inputs.append(f);assert d['plan']==sha(V/'train-extra-plan.json')and d['id']==r['id']
  if d['issues']:assert not d['candidates'];totals['failed_sources']+=1
  for t in d['candidates']:
   g,h=prepare(root/(t['uid']+'.jpg'));assert h==t['preview']
   t.update(id=r['id'],family=r['family'],mini=ph(g));rows.append(t);imgs.append(g)
 u=matrix(imgs);idx=[];vals=[]
 bank=[np.load(V/f'bank-{pct}.npy',mmap_mode='r')for pct in [0,5,10]]
 for i in range(0,len(u),64):
  j,v=most(u[i:i+64],bank);idx.extend(j);vals.extend(v)
 keep=[];hist=[];dropped={};names=[];histidx=[]
 for i,t in enumerate(rows):
  uid=t['uid'];x=int(t['phash'],16);y=t['mini']
  if vals[i]>=.925:dropped[uid]=['old_corr',q['keys'][idx[i]],float(vals[i])];continue
  gap=np.minimum(distance(x,oldhash),distance(y,oldhash));j=gap.argmin()
  if gap[j]<=8:dropped[uid]=['old_hash',oldkeys[j],int(gap[j])];continue
  if hist:
   h=np.array(hist,dtype='uint64');gap=np.minimum(distance(x,h),distance(y,h));j=gap.argmin()
   if gap[j]<=8:dropped[uid]=['new_hash',keep[j//2]['uid'],int(gap[j])];continue
   cor=(u[histidx]@u[i].T).max((1,2));j=cor.argmax()
   if cor[j]>=.925:dropped[uid]=['new_corr',keep[j]['uid'],float(cor[j])];continue
  histidx.append(i);keep.append(t);hist.extend([x,y])
 totals.update(v[0]for v in dropped.values())
 for f in V.glob('filtered-*.json'):
  prev=get(f)
  if prev['n']<n:assert keep[:len(prev['kept'])]==prev['kept']
 dest=V/f'boards-{n}';dest.mkdir(exist_ok=True)
 for j in range(0,len(keep),20):
  path=dest/f'{j//20:03}.jpg';names.append(path)
  if not path.exists():grid(keep[j:j+20],j).save(path,quality=92,subsampling=0)
 save45(f'filtered-{n}.json',dict(files=refs(inputs),boards=refs(names),n=n,total=len(rows),kept=keep,dropped=dropped,totals=totals,scope='Preview screening only. No new accepted labels here.'))
 print(n,len(rows),len(keep),len(set(r['id']for r in keep)),totals,len(names))
if __name__=='__main__':main(int(sys.argv[2]))
