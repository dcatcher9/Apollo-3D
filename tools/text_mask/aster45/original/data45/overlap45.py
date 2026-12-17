"""Re-index the exact proposed training files (including legacy) against every held-out interval and discovery sample."""
from filter45 import *
def main(tag):
 files=[V/'overlap45.py',V/'bank45.py',V/'extra45.py',V/'filter45.py',V/f'pool-{tag}.json',V/'timed-abcd.json',V/'native-eval.json',V/'survey-review.json']
 pool,timegrid,native,review=map(get,files[4:])
 for d in [pool,timegrid,native,review]:check(d['files'])
 rows=pool['rows'];keys=list(rows)
 assert not pool['collisions']
 def load_image(k):
  r=rows[k];a,h=prepare(Path(r['path']));assert h==r['sha256'];return a
 from concurrent.futures import ThreadPoolExecutor
 with ThreadPoolExecutor(3)as workers:train=list(workers.map(load_image,keys))
 hashes=np.array([ph(z)for z in train],dtype='uint64')
 bank=matrix(train);print('bank',len(train),flush=True)
 flags=defaultdict(dict);counts=Counter()
 def flag(k,u,label,j,mode,v):
  key=keys[u];ref=rows[key]['id']+'_'+mode
  prev=flags[k].get(ref)
  if not prev or (v<prev[-1]if mode=='ph'else v>prev[-1]):flags[k][ref]=[key,label,j,mode,v]
 for idx,k in enumerate(native['order']):
  sub=V/f'eval/audit/{k}.json';a=get(sub);files.append(sub)
  w=timegrid['windows'][k];receipt=V/w['receipt'];files.append(receipt);meta=get(receipt)
  for name,rel,sha256 in [('interval',w['data'],meta['data']),('keyframes',f'eval/audit/{k}.gray',a['sample']),('samples',f'eval/audit/{k}.bin',a['decoded'])]:
   path=V/rel;assert sha(path)==sha256;files.append(path);x=np.fromfile(path,'uint8').reshape(-1,72,128)
   counts[name]+=len(x);assert len(x)
   if name=='interval':assert len(x)==w['frames']
   m=matrix(x)
   for j in range(len(x)):
    value=distance(ph(x[j]),hashes)
    for u in np.flatnonzero(value<=8):flag(k,u,name,j,'ph',int(value[u]))
   for i in range(0,len(x),128):
    block=m[i:i+128]
    corr=block[:,0]@bank[:,0].T
    for c in (1,2):
     np.maximum(corr,block[:,0]@bank[:,c].T,out=corr);np.maximum(corr,block[:,c]@bank[:,0].T,out=corr)
    for j,u in zip(*np.where(corr>=.945)):flag(k,u,name,int(j+i),'corr',float(corr[j,u]))
  if idx%30==29:print(idx+1,len(flags),flush=True)
 assert counts['interval']==sum(native['frames'].values())
 print(counts,len(flags),sum(map(len,flags.values())),flush=True)
 save45(f'overlap-{tag}.json',dict(files=refs(files),counts=counts,flags=flags,images=len(rows),runtime=runtime,scope='Visual audit candidates. One nearest hit per holdout source, training video and method. Before measurement. No automatic acceptance based on a match.'))
if __name__=='__main__':main(sys.argv[2])
