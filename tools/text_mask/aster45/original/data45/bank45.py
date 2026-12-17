"""Training, evaluation and historical frame index. Persist descriptors only."""
from env45 import *
from extra45 import cv2
def ph(gray):
    gray=cv2.resize(gray,(32,32),interpolation=cv2.INTER_AREA)
    vals=cv2.dct(gray.astype('float32'))[:8,:8].ravel()[1:]
    return int.from_bytes(np.packbits(vals>np.median(vals)).tobytes(),'big')
def prepare(p):
    data=Path(p).read_bytes()
    x=cv2.imdecode(np.frombuffer(data,'uint8'),cv2.IMREAD_GRAYSCALE)
    assert x is not None
    return cv2.resize(x,(128,72),interpolation=cv2.INTER_AREA),hashlib.sha256(data).hexdigest()
def trim(a):
    y,x=np.where(a>20)
    if len(x)<512:return a
    return a[min(14,y.min()):max(58,y.max()+1),min(20,x.min()):max(108,x.max()+1)]
def features(frames,pct=0):
    out=[]
    for frame in frames:
        b=trim(frame)
        if pct:
            u,v=round(pct*b.shape[0]),round(pct*b.shape[1]);b=b[u:-u,v:-v]
        out.append(cv2.resize(b,(32,18),interpolation=cv2.INTER_AREA))
    x=np.stack(out).astype('float32').reshape(len(out),-1)
    x-=x.mean(axis=1,keepdims=True)
    return x/np.maximum(np.linalg.norm(x,axis=1,keepdims=True),1e-6)

def bank():
 check(get(V/'baseline.json')['files'])
 refs0=[V/'baseline.json',V/'bank45.py',W/'holdIndexW.py',V/'extra45.py',W/'hold-index-w.json',W/'select-x.json',W/'training-background-z.json',W/'training-manifest-x.json',W/'schedule-ad.json']
 q=get(W/'hold-index-w.json')
 p=W/'holdoutW/training-gray-w.bin';assert sha(p)==q['data'];refs0.append(p)
 data=np.fromfile(p,dtype='uint8').reshape(-1,72,128)
 keys=list(q['keys']);seen=set(q['hashes']);prior=dict(q['prior']);assert len(data)==len(keys)
 more=[]
 for r in get(W/'select-x.json')['extra']:
  v=W/'natives'/(r['uid']+'.png');a,h=prepare(v);assert h==r['image']
  refs0.append(v);more.append(a);keys.append(r['uid']);seen.add(h)
 assert all(r['image']in seen for r in get(W/'training-manifest-x.json')+get(W/'training-background-z.json'))
 for i in range(1,16):
  doc=W/f'batch{i:02}.json';refs0.append(doc)
  for r in get(doc):
   f=W/f"review{i:02}/{r['id']}.json"
   if not f.exists():continue
   refs0.append(f)
   for e in get(f)['records']:
    if i<15 and e['near']is None:continue
    prior[f"old/{i}/{r['id']}/{e['frame']}"]=int(e['phash'],16)
 assert len(prior)==48691
 totals={'historical+train':len(keys)}
 for d in ['holdoutW/audit','calZ/audit','evalAE/audit','windowsZ','recheckZ']:
  n=len(keys)
  for p in sorted((W/d).glob('*.gray')):
   f=p.with_suffix('.json');refs0.extend([p,f]);m=get(f);assert sha(p)==m.get('sample',m.get('data')),p
   for j,a in enumerate(np.fromfile(p,dtype='uint8').reshape(-1,72,128)):
    keys.append(f'{d}/{p.stem}/{j}');more.append(a)
  totals[d]=len(keys)-n
 n=len(keys)
 for k,r in get(W/'schedule-ad.json')['selected'].items():
  f=W/f"extraAD/{r['index']}.json";refs0.append(f)
  for e in get(f)['frames']:
   if 'rgb'not in e:continue
   p=W/f"extraAD/{r['index']}-{e['j']}.jpg";refs0.append(p);assert sha(p)==e['thumb']
   with Image.open(p)as x:more.append(np.asarray(x.convert('L').resize((128,72),Image.Resampling.BOX)))
   keys.append(f"ad/{k}/{e['j']}")
 totals['extraAD']=len(keys)-n
 frames=np.concatenate([data,np.stack(more)])
 assert len(frames)==len(set(keys))==len(keys)
 print(totals,len(frames),flush=True)
 for k,x in zip(keys,frames):prior['mini/'+k]=ph(x)
 outputs=[]
 for pct in [0,5,10]:
  path=V/f'bank-{pct}.npy';outputs.append(path)
  mat=features(frames,pct/100)
  if path.exists():assert np.array_equal(np.load(path),mat)
  else:
   with path.open('xb')as f:np.save(f,mat,allow_pickle=False)
 save45('bank.json',dict(files=refs(refs0),products=refs(outputs),totals=totals,keys=keys,prior=prior,runtime=runtime,scope='Historical and candidate frames incl. prior evaluation. Multiple representations per frame. Exclusion only.'))
 print(len(prior),len(set(prior.values())),flush=True)
if __name__=='__main__':bank()
