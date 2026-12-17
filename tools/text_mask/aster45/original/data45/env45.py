"""Round 45. Read-only reference to 44; all new evidence is separate."""
from pathlib import Path
import sys,os,hashlib,json,shutil,csv,time
V=Path(__file__).resolve().parent
assert V.name=='data45' and V.drive.upper()=='E:' and Path(os.environ['TEMP']).resolve()==V
sys.path.insert(1,str(V.parent/'data44'))
from env44 import W,Y,D,sha,get,runtime,Counter,defaultdict,re,Image,np
assert V.parent==D
old=W/'delivery44'
assert sha(old/'seal.json')=='256f81fe59abc37eed5f45efcd87acb4d601fbf5c382c2d744eef32497ca725b'
prior45=get(old/'ledger-ar.json')
assert sha(old/'ledger-ar.json')==get(old/'seal.json')['files']['delivery44/ledger-ar.json']
def save45(name,data):
 p=V/name
 assert p.resolve().is_relative_to(V)and p.resolve()==p
 raw=(json.dumps(data,ensure_ascii=False,allow_nan=False,sort_keys=True,indent=1)+'\n').encode()
 if p.exists():assert p.read_bytes()==raw,p
 else:
  with p.open('xb')as h:h.write(raw)
def refs(files):
 return {Path(f).relative_to(D).as_posix():sha(Path(f))for f in files}
def check(files):
 for k,v in files.items():
  target=(D/k).resolve()
  assert (target.is_relative_to(D) or target.parent==D.parents[1]/'tools/text_mask') and sha(target)==v,k
if __name__=='__main__':
 check({'data44/'+n:h for n,h in get(old/'seal.json')['files'].items()})
 for name,h in prior45['registry'].items():assert sha(W/(name+'.json'))==h
 assert not any(sha(old/f)!=r['sha256']for f,r in prior45['outputs'].items())
 print(runtime,len(get(old/'seal.json')['files']),round(shutil.disk_usage(V).free/2**30,2))
 save45('baseline.json',dict(runtime=runtime,files=refs([V/'env45.py',old/'seal.json',old/'ledger-ar.json',old/'evaluation-quarantine.csv',old/'unreviewed-metadata.csv',W/'guard-x.json',W/'holds-x.json',W/'identity-x.json',W/'credits-x.json',W/'history-g.json']),verified=643,scope='No scores used to choose data. Past splits and exclusions are permanent.'))

