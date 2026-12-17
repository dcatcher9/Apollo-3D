"""Disjoint from any calibration and blind pixels. Select a nested volume control, not an old recipe replay."""
from env44 import *
import cudaY,random,math
from load44 import *
seed=4127
steps=20480
base=get(W/'gpu-y.json')['base']
files=['planAB.py','env44.py','load44.py','cudaY.py','checkpoint44aa.json','checkpoint44z2.json','training-background-z.json','training-text-x.json','training-manifest-x.json','training-languages-x.json','group-x.json','all-grid-y.json','shape-review-y.json','gpu-y.json','guard-x.json','sources-aa.json','raw-y.json','training-sources-x.json']+[f'batch{i:02}.json' for i in range(1,16)]
def prior():
 p=Y/'pair38';d=Y/'dose40';lock=get(d/'lock.json');done=get(d/'L/done.json')
 assert sha(d/'lock.json')==done['lock'] and sha(d/'L/history.json')==done['history']
 assert done['weights']['4096']==sha(d/'L/net4096.pt')==base['model'] and sha(Y/base['relative'])==base['resume']
 assert all(sha(p/f)==h for f,h in lock['files'].items())
 assert sha(G/'plan.json')==get(p/'T/lock.json')['plan']==get(G/'T/lock.json')['plan']
 order=get(G/'plan.json')['order']
 assert order==get(Y/'factor35/plan.json')['order'] and len(order)==256
 assets=get(G/'gate.json')['assets']
 for r in order:
  for k,path in [('photo','source24/'),('video','rate32/')]:
   assert assets[path+r[k]['file']]==[k,r[k]['sha']]
 hist=get(p/'T/history.json')
 log=get(d/'L/history.json')
 assert all(e['base']==hist[(e['j']-1)%256]['meta']['final'] for e in log)
 assert len(log)==3072 and len(set(e['digest']for e in log))==256
 count={k:len({r[k]['sha'] for r in order}) for k in ('photo','video')}
 count.update(real=len({j for r in order for j in r['real']}),replay=len({tuple(j)for r in order for j in r['replay']}),date=len({r['date']['data']for r in order}),videos=len({r['video']['k']for r in order}))
 assert count==dict(photo=27,video=144,real=152,replay=196,date=7,videos=12)
 return dict(count=count,baseline=base,files={f:sha(Y/f)for f in ['factor35/plan.json','factor35/pairs35.py','align37/plan.json','align37/gate.json','pair38/T/lock.json','pair38/T/history.json','dose40/lock.json','dose40/L/done.json','dose40/L/history.json']})
def grid(hw):return 'x'.join(map(str,simple.net_size(*hw)))
def pool():
 for name in ('checkpoint44aa','gpu-y','all-grid-y','shape-review-y'):
  assert all(sha(W/f)==h for f,h in get(W/(name+'.json'))['files'].items())
 assert cudaY.identity()==get(W/'gpu-y.json')['packages']
 guards=get(W/'guard-x.json')['families']
 groups=get(W/'group-x.json')['groups']
 strata={r['family']:r['stratum'] for i in range(1,16)for r in get(W/f'batch{i:02}.json')}
 blocked={r['family']for r in get(W/'sources-aa.json')['records'].values()}
 lang={r['uid']:r for r in get(W/'training-languages-x.json')}
 mf={r['uid']:r for r in get(W/'training-manifest-x.json')}
 tx={r['uid']:r for r in get(W/'training-text-x.json')}
 bg={r['uid']:r for r in get(W/'training-background-z.json')}
 assert not set(tx)&set(bg) and set(mf)==set(lang) and set(tx)=={k for k in mf if not k.startswith('r')}
 assert len(set(r['bgr_sha256']for r in [*tx.values(),*bg.values()]))==6742
 media=get(W/'training-sources-x.json')
 for r in [*tx.values(),*bg.values()]:
  f=r['family'];assert guards[f]=='train' and f not in blocked and media[f]['id']==r['id']
  assert r['timing_ok'] or r['uid'].startswith('01-00-') # still images only
 B={};T={}
 for u,r in bg.items():
  f=r['family'];h,w=r['hw']
  tier='hi' if h>=900 else ('mid' if h>=650 else 'lo')
  topic=strata[f];B[u]=dict(g=grid((h,w)),s=groups[f],topic=topic,tier=tier,hw=[h,w])
 for u,r in lang.items():
  a=mf[u];assert (r['image_sha'],r['mask_sha'])==(a['image'],a['target'])
  if a['set']!='focus':
   assert r['group']=='supplement';continue
  s=r['source']
  if u in tx:
   f=tx[u]['family'];assert s=='commons:'+f and tx[u]['target']==a['target']
   s='commons:'+groups[f]
  else:assert u.startswith('r') and s.startswith('legacy:')
  g=grid(tx[u]['hw'] if u in tx else [544,960])
  role=r['role']
  layout=('vertical' if r['vertical'] else 'bilingual' if 'bilingual' in role else 'dialogue' if 'subtitle' in role or role=='concert_caption' else 'title')
  h,w=map(int,g.split('x'))
  m=cv2.imread(a['source_label'],-1)
  assert sha(Path(a['source_label']))==a['target']
  ink=int((cv2.resize(m,(w,h),interpolation=cv2.INTER_NEAREST_EXACT)[:,:,0]>=38).sum())
  assert ink>0
  T[u]=dict(g=g,s=s,lang=r['group'],date=int(r['date_or_year']),layout=layout,ink=ink,legacy=int(u.startswith('r')))
 assert (len(B),len(T))==(5802,1036)
 return B,T
def key(r):
 if 'lang'in r:
  return (r['g'],r['lang'],r['layout'],r['date'],r['legacy'],int(r['ink']>=65000))
 return (r['g'],r['topic'],r['tier'])
def allocate(weights,n,lower,maximum):
 target={k:n*v/sum(weights.values())for k,v in weights.items()}
 out={k:max(lower,min(maximum[k],int(x)))for k,x in target.items()}
 assert sum(maximum.values())>=n>=lower*len(out)
 while sum(out.values())!=n:
  sign=1 if sum(out.values())<n else -1
  k=max((k for k in out if lower<=out[k]+sign<=maximum[k]),key=lambda k:sign*(target[k]-out[k]))
  out[k]+=sign
 return out
def sample_plan(data,n,total,kind):
 rng=random.Random(f'{seed}|arm|{kind}')
 by=defaultdict(list)
 for u,r in sorted(data.items()):by[key(r)].append(u)
 sizes=Counter(r['s']for r in data.values())
 weight={u:sizes[r['s']]**(-.25) for u,r in data.items()}
 bucket={k:sum(weight[u]for u in ls) for k,ls in by.items()}
 take=allocate(bucket,n,1,{k:len(ls)for k,ls in by.items()})
 small=[]
 for k,ls in by.items():
  # Without replacement. Weight by source to the same power as the full-pool sampler.
  small.extend(sorted(ls,key=lambda u:-math.log(1-rng.random())/weight[u])[:take[k]])
 assert len(set(small))==n
 def sequence(ids,num):
  q=allocate({u:weight[u] for u in ids},num,1,{u:num for u in ids})
  # Uniform spacing plus random phase retains rare items, limits local bursts.
  a=sorted(((j+phase)/q[u],u)for u in ids for phase in [rng.random()]for j in range(q[u]))
  return [u for _,u in a]
 large=sequence(sorted(data),total)
 used=Counter(key(data[u]) for u in large)
 mini=set(small);queue={k:sequence([u for u in ls if u in mini],used[k])for k,ls in by.items()}
 control=[queue[key(data[u])].pop()for u in large]
 assert set(control)==mini and set(large)==set(data)
 # Keep the exact same slot grid and content stratum, avoid repeated sources inside batches.
 batch=5 if kind=='background' else 2
 for a in range(0,total,batch):
  for i in range(a,a+batch):
   def src(x):return (data[large[x]]['s'],data[control[x]]['s'])
   def ok(j):return all(p!=q for t in range(a,i)for p,q in zip(src(t),src(j)))
   if ok(i):continue
   for j in range(a+batch,min(total,a+batch+500)):
    if ok(j):
     for ls in [large,control]:ls[i],ls[j]=ls[j],ls[i]
     break
 assert all(key(data[u])==key(data[v]) for u,v in zip(large,control))
 def stats(ls):
  c=Counter(ls);sources=Counter(data[u]['s']for u in ls)
  a=dict(unique=len(c),groups=len(sources),draws=len(ls),most=sources.most_common(5),max_repeat=max(c.values()),min_repeat=min(c.values()),repeat_batches=sum(len({data[u]['s'] for u in ls[j:j+batch]})<batch for j in range(0,total,batch)),grids=Counter(data[u]['g']for u in ls))
  if kind=='text':
   ink=Counter({u:v*data[u]['ink']for u,v in c.items()})
   a.update(languages=Counter(data[u]['lang']for u in ls),layout=Counter(data[u]['layout']for u in ls),dates=sum(data[u]['date']for u in ls),top_ink=ink.most_common(1),ink_share=max(ink.values())/sum(ink.values()),ink=sum(ink.values()),legacy=sum(data[u]['legacy']for u in ls))
  return a
 return dict(control=control,expanded=large,stats=dict(control=stats(control),expanded=stats(large)),strata=len(by))
if __name__=='__main__':
 old=prior()
 B,T=pool()
 plan={'background':sample_plan(B,171,steps*5,'background'),'text':sample_plan(T,152,steps*2,'text')}
 for k,v in plan.items():print(k,v['strata'],v['stats'])
 save('plan-ab.json',dict(files={n:sha(W/n)for n in files},prior=old,steps=steps,seed=seed,arms=plan,background=B,text=T,scope='Proposed matched sample schedule, not actual exposures. Training only. Background topic is intake metadata. 01-00 stills only. Original-scale nested contrast. Does not replay old data or recipe.'))

