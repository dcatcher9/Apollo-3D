"""Serial training with hashed logs. All four arms start from full C4096, no evaluation."""
from pilot45 import *
import mixedY as mix
import subprocess,shutil
from collections import deque
out=V/'fit45'
os.environ.update({k:str(V/f) for k,f in dict(CUDA_CACHE_PATH='cuda',TRITON_CACHE_DIR='triton',TORCH_EXTENSIONS_DIR='extensions',TORCH_HOME='torch',XDG_CACHE_HOME='cache',TORCHINDUCTOR_CACHE_DIR='torch-cache').items()})
def verify_split():
 assert sha(V/'split-abc.json')=='ab26d25ce2c6c67a910a4ded91699df2b9b6330438b4e1ccbe2939b08b2cf3e8'
 split=get(V/'split-abc.json')
 assert split['runtime']==runtime
 assert split['train']==sha(V/'pool-abc.json') and split['sampler']==sha(V/'matched-abc.json')
 assert plan['seed']==4127 and plan['steps']==20480
 assert len(pool)==7178 and not set(split['quarantine'])&{v['id'] for v in pool.values()}
base=plan['prior']['baseline']
interval=512
def preflight():
 verify_split()
 pilot=get(V/'pilot-abc.json')
 for k,v in meta().items():assert v==pilot[k],k
 assert len(pilot['raw'])==7178 and sha(V/'pilot-abc.jpg')==pilot['board']
 assert sha(Y/base['relative'])==base['resume'] and sha(Y/'dose40/L/net4096.pt')==base['model']
 assert not torch.cuda.is_initialized()
 def status(k):return subprocess.check_output(['nvidia-smi',k,'--format=csv,noheader,nounits']).strip().decode()
 jobs=status('--query-compute-apps=pid')
 free=int(status('--query-gpu=memory.free'))
 assert not jobs and free>8300,(jobs,free)
 assert shutil.disk_usage(V).free>10*2**30
 print('preflight',runtime,cudaY.identity(),free,'MiB',flush=True)
 return pilot
def manifest():
 return dict(files=env.refs([V/n for n in ('fit45.py','actual45.py','serial45.py','pilot-abc.json','matched-abc.json','split-abc.json')]),factors=plan['factors'],seed=4127,steps=plan['steps'],checkpoint=interval,parts=list(mix.parts),base=base,lr_policy='constant at C4096 terminal values',batch='5 pairs and 2 real',runtime=runtime,packages=cudaY.identity(),exposure='SHA256 of actual negative and positive network inputs in order, jointly unique within each arm, at least 100000',scope='Matched 2x2. Background and original text diversity. Four Simple losses. No calibration or scoring.')
def atomic(path,obj,save_pt=False):
 tmp=path.with_suffix('.'+str(os.getpid())+'.tmp')
 assert not path.exists(),path
 with tmp.open('xb')as f:
  if save_pt:torch.save(obj,f)
  else:f.write((json.dumps(obj,sort_keys=True,separators=(',',':'),allow_nan=False)+'\n').encode())
  f.flush();os.fsync(f.fileno())
 tmp.rename(path)
def stream(arm,start,end):
 with ThreadPoolExecutor(5)as workers:
  q=deque()
  nxt=start
  for i in range(start,end):
   while nxt<min(i+10,end):
    q.append(workers.submit(batch_at,arm,nxt));nxt+=1
   yield q.popleft().result()
def bind(state):
 torch.manual_seed(4127)
 net=simple.Simple().to('cuda',memory_format=torch.channels_last)
 net.load_state_dict(state['model'])
 net.train();net.checkpoint_backbone=True;net.backbone.requires_grad_(True)
 opt=torch.optim.AdamW([dict(params=[p for n,p in net.named_parameters() if not n.startswith('backbone.')]),dict(params=list(net.backbone.parameters()))],weight_decay=1.e-4)
 opt.load_state_dict(state['optimizer'])
 assert [len(g['params'])for g in opt.param_groups]==base['groups']
 assert [g['lr']for g in opt.param_groups]==base['lr']
 assert len(opt.state)==base['states'] and all(int(v['step'])==state['step']for v in opt.state.values())
 torch.set_rng_state(state['cpu']);torch.cuda.set_rng_state(state['gpu'])
 return net,opt
def update(net,opt,rows):
 opt.zero_grad(set_to_none=True)
 terms=mix.reduce_batch(mix.forward(net,rows,'cuda'))
 assert sorted(k for k,v in terms.items()if v.requires_grad)==list(mix.parts)
 loss=sum(terms[k] for k in mix.parts)
 loss.backward()
 grads=[p.grad for p in net.parameters()]
 assert len(grads)==base['states'] and all(t is not None for t in grads)
 norm=torch.nn.utils.get_total_norm(grads)
 stats=torch.stack([loss.detach(),norm]+[terms[k].detach()for k in mix.parts]).tolist()
 assert all(math.isfinite(x)for x in stats),stats
 opt.step()
 return stats
def load(p):return torch.load(p,map_location='cpu',weights_only=True)
def freeze(net,opt,i,arm,lock,previous):
 return dict(model=net.state_dict(),optimizer=opt.state_dict(),step=base['initial_step']+i,position=i,arm=arm,cpu=torch.get_rng_state(),gpu=torch.cuda.get_rng_state(),lock=lock,previous=previous)
def restore(path,arm,lock):
 prev=None;start=0;src=Y/base['relative']
 for i in range(interval,plan['steps']+1,interval):
  folder=path/f'{i:05}'
  if not folder.exists():break
  done=get(folder/'done.json')
  assert done['lock']==lock and done['previous']==prev and done['arm']==arm and done['position']==i
  assert all(sha(folder/k)==v for k,v in done['files'].items())
  src=folder/'state.pt';prev=sha(folder/'done.json');start=i
 state=load(src)
 if start:
  assert state['arm']==arm and state['position']==start and state['lock']==lock
 assert state['step']==base['initial_step']+start
 return state,start,prev
def commit(path,arm,net,opt,i,log,lock,prev):
 folder=path/f'{i:05}';tmp=path/f'{i:05}.pending-{os.getpid()}'
 assert len(log)==interval and not folder.exists()
 tmp.mkdir()
 atomic(tmp/'log.json',log)
 atomic(tmp/'state.pt',freeze(net,opt,i,arm,lock,prev),True)
 files={f:sha(tmp/f)for f in ['state.pt','log.json']}
 if i==plan['steps']:
  meta=dict(arm=arm,lock=lock,checkpoint=base['model'],fine_tune_steps=i,lr=base['lr'],terms=list(mix.parts))
  args=dict(out=str(path),seed=4127,data_seed=4127,batch=12,steps=base['initial_step']+i,stage=meta)
  atomic(tmp/'net.pt',dict(model=net.state_dict(),kind='net',args=args),True)
  files['net.pt']=sha(tmp/'net.pt')
 atomic(tmp/'done.json',dict(position=i,arm=arm,previous=prev,files=files,lock=lock))
 tmp.rename(folder)
 return sha(folder/'done.json')
def train(arm,test):
 assert arm in arms
 if not test and (out/arm/'complete.json').exists():return
 pilot=preflight()
 out.mkdir(exist_ok=True)
 if test:
  lock=sha(V/'fit45.py');path=out/('test-'+arm);path.mkdir(exist_ok=True)
  state=load(Y/base['relative']);start=0;prev=None;end=24
 else:
  for a in arms:
   proof=get(out/('test-'+a)/'proof.json')
   assert proof['manifest']==manifest() and proof['arm']==a and proof['steps']==24
  env.save45('fit45/lock.json',manifest())
  lock=sha(out/'lock.json');path=out/arm;path.mkdir(exist_ok=True)
  state,start,prev=restore(path,arm,lock);end=plan['steps']
  for earlier in arms[:arms.index(arm)]:
   ref=get(out/earlier/'complete.json')
   assert ref['lock']==lock and ref['steps']==end
 assert state['step']==base['initial_step']+start
 run=path/f'run-{os.getpid()}-{time.time_ns()}'
 atomic(run.with_suffix('.json'),dict(arm=arm,lock=lock,manifest=manifest(),from_position=start,until=end,runtime=runtime,packages=cudaY.identity(),disk=shutil.disk_usage(V).free))
 print('start',arm,start,end,lock,flush=True)
 net,opt=bind(state)
 print(torch.cuda.get_device_name(),flush=True)
 st=time.monotonic();log=[];last=st
 with run.with_suffix('.jsonl').open('x',encoding='utf8',buffering=1)as progress:
  for rows,item in stream(arm,start,end):
   i=item['j']+1
   for p in item['pairs']:
    if str(p['i']) in pilot['review']:
     assert pilot['review'][str(p['i'])][levels.index(plan['factors'][arm][0])]['dig']==p['dig']
   if str(i-1) in pilot['factorial']:
    ref=pilot['factorial'][str(i-1)][arm]
    assert all(item[k]==ref[k]for k in ('pairs','real','order'))
    assert signature(rows)==[x for ix in item['order']for x in ref['dig'][ix]]
   if i<=8 or i%128==0:
    for u in item['real']:assert signature([native(u)])==pilot['raw'][u]
   stats=update(net,opt,rows)
   item['stats']=stats;log.append(item)
   if test and i==12:
    atomic(run.with_suffix('.pt'),freeze(net,opt,i,arm,lock,None),True)
    state=load(run.with_suffix('.pt'))
    assert all(torch.equal(x.cpu(),state['model'][k])for k,x in net.state_dict().items())
    del net,opt
    net,opt=bind(state)
   if i%interval==0:
    prev=commit(path,arm,net,opt,i,log,lock,prev);log=[]
   if i<=3 or i%32==0 or i==end or i==start+1:
    now=time.monotonic();free=shutil.disk_usage(V).free/2**30
    report=dict(arm=arm,step=i,loss=stats[0],grad=stats[1],seconds=round(now-st,2),since=round(now-last,3),peak_mib=round(torch.cuda.max_memory_allocated()/2**20),free_gib=round(free,2),previous=prev)
    print(json.dumps(report),file=progress)
    if test or i<=3 or i%interval==0 or i==start+1:print(report,flush=True)
    assert free>8
    if (out/'pause').exists():raise RuntimeError('pause requested; resume at last complete checkpoint')
    last=now
 assert all(int(v['step'])==base['initial_step']+end for v in opt.state.values())
 if test:
  assert all(torch.isfinite(p).all()for p in net.parameters())
  env.save45(str(path.relative_to(V)/'proof.json'),dict(arm=arm,steps=end,manifest=manifest(),logs=log,restored=12))
 else:
  env.save45(str(path.relative_to(V)/'complete.json'),dict(arm=arm,steps=end,lock=lock,last=prev))
if __name__=='__main__':
 assert sys.argv[3] in ('test','run')
 train(sys.argv[2],sys.argv[3]=='test')
