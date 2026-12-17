"""Pre-inference matched 2x2. No execution of training or scoring."""
from env45 import *
import planAB as ab
def build(tag):
 paths=[V/f'pool-{tag}.json',V/f'screened-{tag}.json',V/'proposal45.py',W/'planAB.py',W/'plan-ab.json',W/'group-x.json',W/'training-background-z.json',W/'gpu-y.json',W/'load44.py',ab.code/'simple.py',W/'cudaY.py']
 data=get(paths[0]);check(data['files'])
 add={r['uid']:r for r in get(paths[1])['rows']};assert not data['collisions']
 p=get(W/'plan-ab.json')
 assert p['steps']==ab.steps==20480 and p['seed']==ab.seed==4127 and p['prior']==ab.prior()
 base=p['prior']['baseline'];assert sha(Y/base['relative'])==base['resume']
 assert all(sha(W/n)==h for n,h in p['files'].items())
 original={r['id']:p['background'][r['uid']]for r in get(W/'training-background-z.json')}
 bg={};text={}
 for u,r in data['rows'].items():
  if r['kind']=='background':
   ref=original[r['id']]if r['new']else p['background'][u]
   assert ref['hw']==r['hw'] and ref['g']==ab.grid(r['hw']) and ref['s']==r['group']
   bg[u]=ref
  elif r['new']:
   q=add[u];assert q['language']=='ja'and q['role']=='explanatory_title'
   text[u]=dict(g=ab.grid(r['hw']),s='commons:'+r['group'],lang=q['language'],date=0,layout='title',ink=q['positive'],legacy=0)
  else:text[u]=p['text'][u]
 assert set(bg).isdisjoint(text) and set(bg)|set(text)==set(data['rows'])
 schedules={'background':ab.sample_plan(bg,171,5*ab.steps,'background'),'text':ab.sample_plan(text,152,2*ab.steps,'text')}
 arms={'control':['control','control'],'background':['expanded','control'],'text':['control','expanded'],'expanded':['expanded','expanded']}
 for key,q in schedules.items():
  for level,d in q['stats'].items():
   print(key,level,d['unique'],d['groups'],d['repeat_batches'],d['max_repeat'],d.get('ink_share'))
   assert d['repeat_batches']==0 and len(q[level])==ab.steps*(5 if key=='background'else 2)
  for n in ['grids']+(['dates','languages','layout','legacy']if key=='text'else []):
   assert q['stats']['control'][n]==q['stats']['expanded'][n]
 assert not ab.torch.cuda.is_initialized()
 save45(f'proposal-{tag}.json',dict(files=refs(paths),prior=p['prior'],seed=4127,steps=ab.steps,background=bg,text=text,arms=schedules,factors=arms,runtime=runtime,scope='Training schedule proposal only. Cross two matched schedules. Control is a nested sample with the old volume. No draws or scores claimed. Verify labels, rendered pairs, isolation, disk and environment before fitting.'))
if __name__=='__main__':build(sys.argv[2])
