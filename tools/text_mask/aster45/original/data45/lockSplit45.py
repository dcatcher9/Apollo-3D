"""Lock training source allocation and intervals, before training or scoring."""
from env45 import *
from concurrent.futures import ThreadPoolExecutor
p=get(V/'progress-e0.json');check(p['files'])
for n in ['pilot-abc','pool-abc','audit-train-abc','native-eval','temporal','timed-abcd','zones-cal','zones-draft']:
 check(get(V/(n+'.json'))['files'])
tm=get(V/'timed-abcd.json')['windows']
q=set(p['quarantine'])
pool=get(V/'pool-abc.json')['rows']
assert len(q)==348 and len(pool)==7178 and set(tm)<=q
assert q.isdisjoint({v[k]for v in pool.values()for k in ('id','group')})
draft=get(V/'zones-draft.json')['records']
survey=get(V/'survey-review.json')['notes']
meta={k:v for x in ('abc','d')for k,v in get(V/f'windows-plan-{x}.json')['plan'].items()}
held={k for k in tm if survey[k]['hold']}
assert len(held)==6
groups=defaultdict(set);files=[V/'lockSplit45.py',V/'progress-e0.json',V/'native-eval.json',V/'windows-plan-abc.json',V/'windows-plan-d.json']
alloc={}
for k,r in tm.items():
 m=meta[k];s=r['split'];rec=get(V/r['receipt']);native=get(V/f'intervals/{k}.json')
 assert s==m['split']==survey[k]['split'] and m['sha256']==native['source']
 assert rec['data']==sha(V/r['data']) and len(rec['pts'])==r['frames']==len(native['pts'])
 assert all(abs(a-b)<.002 for a,b in zip(native['pts'],rec['pts'])),k
 assert all(r[x]==m[x] for x in ['start','end'])
 files.extend([V/r['receipt'],V/f'intervals/{k}.json',V/f'eval/verified/{k}.json'])
 if k in held:assert k not in draft
 else:groups[s].add(m['family'])
 if k in draft:assert draft[k]['split']==s
 alloc[k]=dict(**m,held=k in held,temporal=k in draft,pts=native['pts'])
assert groups['blind'].isdisjoint(groups['cal'])
assert len(groups['blind'])>=100
count=Counter(r['split']for r in alloc.values()if r['temporal'])
assert count==dict(blind=116,cal=12)
def verify(item):
 f,h=item
 assert sha(Path(f))==h,f
jobs=[(V/r['file'],r['sha256'])for r in alloc.values()]+[(v['path'],v['sha256'])for v in pool.values()]+[(v['label'],v['target'])for v in pool.values()if v['kind']=='text']
with ThreadPoolExecutor(3)as w:list(w.map(verify,jobs))
summary=dict(intervals=count,families={k:len(v) for k,v in groups.items()},files_checked=len(jobs),quarantine=len(q),train=len(pool))
save45('split-abc.json',dict(files=refs(files),train=sha(V/'pool-abc.json'),sampler=sha(V/'matched-abc.json'),quarantine=sorted(q),allocation=alloc,runtime=runtime,summary=summary,scope='Fixed train, source assignments and interval panel. No scoring until independent region review, positive annotations and calibration lock. Document exclusions. Additional independent positive panels reported separately. No sample transfers.'))
print(summary,sha(V/'split-abc.json'))
