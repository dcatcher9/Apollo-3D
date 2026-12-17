from env45 import *
paths=[V/(name+'.json')for name in ('pool-abc','overlap-abc','check-abc','pilot-abc','matched-abc','survey-review','loss-abc','targets','prior-replay')]
pool,ov,hit,pilot,plan,review,loss,tar,prior=map(get,paths)
for d in [pool,ov,hit,pilot,plan,review,loss,tar,prior]:check(d['files'])
assert set(pilot['raw'])==set(pool['rows']) and set(loss['checks'])==set(plan['text'])
assert len(pilot['review'])==167 and set(pilot['factorial'])=={'0','185','20244','20479'}
assert sha(V/'pilot-abc.jpg')==pilot['board']
assert not pool['collisions'] and len(hit['lines'])==sum(len(v)for v in ov['flags'].values())==35
assert hit['lines']==[[k,*a]for k,v in ov['flags'].items()for a in v.values()]
findings=['projector vs presenter','festival vs audience','outdoor lights vs studio','architecture vs game landscape','cartoon vs grasses','performer vs subtitled forest','performer vs car','device vs title','sun vs planet','sun vs crowd','map vs dancer','two distinct credits','skyline vs animation','musician vs lab equipment','city and speaker','credits vs graphics','cave vs point of light in Mumbai footage','cave vs piano','different opening text','different production credit','different title words','opera and band vs game rendering','castle vs game landscape','castle vs sports field','castle vs parked aircraft','performer vs credits','musician vs Paris teaser','musicians vs archival dance','two different titles','diagram vs person','animation vs stairs','Tokyo runway vs Taoyuan airport China Cargo','construction vs grasses','night moon vs rink','monument vs performer']
assert len(findings)==len(hit['lines'])
notes=[dict(pair=p,judgment=t)for p,t in zip(hit['lines'],findings)]
for r in prior['report'].values():assert all(v['pixels']for v in r['checked'].values())
rows=list(pool['rows'].values());nonlegacy=[r for r in rows if not r['id'].startswith('legacy:')]
stats=dict(images=len(rows),legacy=len(rows)-len(nonlegacy),videos=len(set(r['id']for r in nonlegacy)),groups=len(set(r['group']for r in nonlegacy)),new=sum(r['new']for r in rows),kinds=pool['counts'],review_hold=[k for k,r in review['notes'].items()if r['hold']])
print(stats)
save45('audit-train-abc.json',dict(files=refs(paths+[V/'auditTrain45.py',V/'pilot-abc.jpg',W/'training-sources-x.json']),notes=notes,stats=stats,review='No identical shots in reviewed pairs. Pilot shows real surface lettering left as background, Japanese vertical on runner and bilingual dialogue by aircraft present only as positive strokes. Negative tiny example remains unprotected.',scope='Provisional pool. No training. Keep every previous reservation excluded. Recheck later source connections and new evaluation clips before lock.'))

