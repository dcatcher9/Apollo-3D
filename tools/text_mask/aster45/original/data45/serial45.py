"""One process per arm. Verify runtime before every test, training and audit."""
from env45 import *
import msvcrt,subprocess
root=V/'fit45'
arms=('control','background','text','expanded')
def launch(*name):
 probe="import sys, numpy, PIL, onnx; print(sys.executable); print(sys.version); print('numpy', numpy.__version__); print('Pillow', PIL.__version__); print('onnx', onnx.__version__)"
 result=subprocess.check_output([sys.executable,'-B','-c',probe]).decode().splitlines()
 assert result==runtime==get(V/'split-abc.json')['runtime']
 print(time.ctime(),name,result,flush=True)
 if (root/'pause').exists():raise RuntimeError('paused')
 subprocess.run([sys.executable,'-B','-u',str(V/(name[0]+'.py')),str(Y),*name[1:]],check=True)
def ready():
 samples=[]
 for i in range(4):
  result=subprocess.check_output(['nvidia-smi','--query-gpu=memory.free,utilization.gpu','--format=csv,noheader,nounits']).decode()
  samples.append(list(map(int,result.strip().split(','))))
  time.sleep(.75)
 jobs=subprocess.check_output(['nvidia-smi','--query-compute-apps=pid','--format=csv,noheader,nounits']).strip()
 print('Readiness',samples,jobs,flush=True)
 return not jobs and min(x for x,y in samples)>9200 and max(y for x,y in samples)<45
if __name__=='__main__':
 mode=sys.argv[2];assert mode in ('test','run')
 root.mkdir(exist_ok=True)
 with (root/'serial.lock').open('a+b')as f:
  f.seek(0);msvcrt.locking(f.fileno(),msvcrt.LK_NBLCK,1)
  if mode=='run':launch('actual45','test')
  for arm in arms:
   proof=root/('test-'+arm)/'proof.json' if mode=='test' else root/arm/'complete.json'
   if proof.exists():continue
   assert shutil.disk_usage(V).free>10*2**30
   while not ready():
    assert not (root/'pause').exists()
    time.sleep(60)
   launch('fit45',arm,mode)
   if mode=='run':launch('actual45')
  if mode=='test':launch('actual45','test')
  else:assert (V/'actual-abc.json').exists()
