"""Audit actual emitted inputs and sampler records. No model forward or changes."""
from fit45 import *
import hashlib
def validate(test=False):
 verify_split()
 if not test:assert manifest()==get(out/'lock.json')
 all_arms={};attempts=[]
 for arm in arms:
  path=out/(('test-' if test else '')+arm)
  bl,tl=plan['factors'][arm]
  digest=hashlib.sha256();order=hashlib.sha256()
  prior=None;pos=0;unique=set();negative_dig=set();positive=set();real=[];images=[];serial=[];mixes=Counter();metrics=[]
  if test:
   data=get(path/'proof.json')
   assert data['manifest']==manifest()and data['arm']==arm and data['restored']==12 and data['steps']==24
  for i in ([24] if test else range(interval,plan['steps']+1,interval)):
   if test:logs=data['logs']
   else:
    folder=path/f'{i:05}'
    if not folder.is_dir():break
    done=get(folder/'done.json')
    assert done['arm']==arm and done['position']==i and done['lock']==sha(out/'lock.json')and done['previous']==prior
    assert all(sha(folder/n)==v for n,v in done['files'].items())
    prior=sha(folder/'done.json')
    logs=get(folder/'log.json')
   assert len(logs)==i-pos
   for r in logs:
    assert r['j']==pos and sorted(r['order'])==list(range(12))and len(r['pairs'])==5 and len(r['real'])==2
    order.update(bytes(r['order']))
    real.extend(r['real']);metrics.append(r['stats'])
    for p in r['pairs']:
     j=len(images);assert p['i']==j
     images.append(p['uid']);serial.append(p['attempt'])
     mixes['/'.join(choice(j))]+=1
     info=p['info']
     assert min(info['height_positive'])>=16 and max(info['height_negative'],default=0)<=11
     assert info['pixels']>0 and info['ignore']>0
     a,b,c,d=p['dig'];assert a!=c and b!=d
     digest.update(''.join(p['dig']).encode())
     unique.add((a,c));negative_dig.add(a);positive.add(c)
    pos+=1
  assert images==plan['arms']['background'][bl][:5*pos] and real==plan['arms']['text'][tl][:2*pos]
  if not pos:continue
  attempts.append(serial)
  assert np.isfinite(metrics).all()
  all_arms[arm]=dict(pair_stream=digest.hexdigest(),order=order.hexdigest(),steps=pos,prior=prior,background=len(set(images)),text=len(set(real)),pairs=len(unique),unique_negatives=len(negative_dig),unique_positives=len(positive),modes=mixes,loss_grad_and_terms=np.quantile(metrics,[0,.5,.95,1],axis=0).tolist(),retries=Counter(serial))
  if pos==plan['steps']:
   assert len(unique)>=100000
   assert get(path/'complete.json')==dict(arm=arm,steps=pos,lock=sha(out/'lock.json'),last=prior)
  print(arm,pos,len(set(images)),len(set(real)),len(unique),len(negative_dig),len(positive),Counter(serial))
 for x,r in all_arms.items():
  for y,s in all_arms.items():
   if s['steps']==r['steps']:
    assert r['order']==s['order']
    if plan['factors'][x][0]==plan['factors'][y][0]:assert r['pair_stream']==s['pair_stream']
 if len(attempts)>=2:
  n=min(map(len,attempts))
  assert all(t[:n]==attempts[0][:n]for t in attempts)
  if not test and len(attempts)==4 and all(len(a)==5*plan['steps']for a in attempts):
   env.save45('actual-abc.json',dict(arms=all_arms,lock=sha(out/'lock.json'),runtime=runtime,packages=cudaY.identity(),audit=sha(V/'actual45.py')))
 if test:
  assert len(attempts)==4 and all(a['pairs']==120 for a in all_arms.values())
  env.save45('sample-abc.json',dict(arms=all_arms,manifest=manifest(),proofs={a:sha(out/('test-'+a)/'proof.json')for a in arms},audit=sha(V/'actual45.py')))
if __name__=='__main__':validate('test'in sys.argv)
