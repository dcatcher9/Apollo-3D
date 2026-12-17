"""Preserve the previous nested native control. Change only the matching expanded slots."""
from env45 import *
from planAB import key
def build(tag):
 paths=[V/f'pool-{tag}.json',V/f'proposal-{tag}.json',V/f'loss-{tag}.json',W/'plan-ab.json',V/'match45.py',W/'planAB.py']
 pool,p,proof,prior=map(get,paths[:4])
 for v in [pool,p,proof]:check(v['files'])
 T=p['text'];assert set(T)==set(proof['checks'])and all(r['ink']==proof['checks'][k]['positive']for k,r in T.items())
 assert all(T[k]==v for k,v in prior['text'].items())
 native=p['arms']['text'];extra,=set(T)-set(prior['text'])
 budget=native['expanded'].count(extra)
 oldtext=prior['arms']['text']
 small=oldtext['control'];large=list(oldtext['expanded']);remaining=Counter(large)
 assert len(small)==len(large)==p['steps']*2 and len(set(small))==152
 changed=[]
 def rank(i):return hashlib.sha256(f"4127|{extra}|{i}".encode()).digest()
 for j in range(budget):
  lo=j*len(large)//budget;hi=(j+1)*len(large)//budget
  slots=[i for i in range(lo,hi) if key(T[large[i]])==key(T[extra]) and T[large[i^1]]['s']!=T[extra]['s'] and remaining[large[i]]>1]
  if not slots:continue
  i=min(slots,key=rank);u=large[i];remaining[u]-=1;large[i]=extra;changed.append([i,u])
 if len(changed)<budget:
  for i in sorted(range(len(large)),key=rank):
   if len(changed)>=budget:break
   u=large[i]
   if u!=extra and key(T[u])==key(T[extra])and T[large[i^1]]['s']!=T[extra]['s'] and remaining[u]>1:
    remaining[u]-=1;large[i]=extra;changed.append([i,u])
 assert len(changed)==large.count(extra)==budget and set(large)==set(T)
 assert all(key(T[u])==key(T[v]) for u,v in zip(large,small,strict=True))
 def summary(seq):
  c=Counter(seq);g=Counter(T[u]['s']for u in seq);ink=Counter({u:v*T[u]['ink']for u,v in c.items()})
  assert all(T[seq[i]]['s']!=T[seq[i+1]]['s'] for i in range(0,len(seq),2))
  return dict(unique=len(c),groups=len(g),draws=len(seq),most=g.most_common(5),max_repeat=max(c.values()),min_repeat=min(c.values()),repeat_batches=0,grids=Counter(T[u]['g'] for u in seq),languages=Counter(T[u]['lang']for u in seq),layout=Counter(T[u]['layout']for u in seq),dates=sum(T[u]['date']for u in seq),top_ink=ink.most_common(1),ink_share=max(ink.values())/sum(ink.values()),ink=sum(ink.values()),legacy=sum(T[u]['legacy']for u in seq))
 stats=dict(control=summary(small),expanded=summary(large))
 for k in ('grids','languages','layout','dates','legacy','draws'):assert stats['control'][k]==stats['expanded'][k]
 print(extra,budget,[(n,v['unique'],v['groups'],v['ink_share'],v['ink'])for n,v in stats.items()])
 print(stats['control']['languages'],stats['control']['layout'])
 native.update(control=small,expanded=large,stats=stats)
 p.update(files=refs(paths),replacement=changed,scope='Training schedule for CPU verification. Native control exactly reproduces Round 44. New title replaces only expanded same language/layout/date/grid/ink-tier slots. No predictions. Not a fit or blind lock.')
 save45(f'matched-{tag}.json',p)
if __name__=='__main__':build(sys.argv[2])
