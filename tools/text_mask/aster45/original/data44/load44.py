"""Read the training candidate manifest into Simple tensors, always retaining mask channel order."""
from env44 import *
os.environ.update(OPENCV_OPENCL_RUNTIME='disabled',TORCH_HOME=str(W/'torch'),XDG_CACHE_HOME=str(W/'cache'),TORCHINDUCTOR_CACHE_DIR=str(W/'torch-cache'))
sys.path.append('E:/ApolloDev/venvs/artistic-policy/Lib/site-packages')
import cv2,torch
cv2.setNumThreads(1)
code=D/'fusion/sequence/code'
sys.path.insert(0,str(code))
import simple
assert simple.TRAINING_KEYS==('stroke','ignore','deco','deco_ignore')
assert simple.CUT==38 and simple.GRAPHIC==128
assert sha(code/'simple.py')==get(W/'checkpoint44a.json')['simple']
def sample(r):
    img=Path(r['source_img']);label=Path(r['source_label'])
    assert sha(img)==r['image'] and sha(label)==r['target']
    rgb=cv2.cvtColor(cv2.imread(str(img)),cv2.COLOR_BGR2RGB)
    planes=cv2.imread(str(label),cv2.IMREAD_UNCHANGED)
    assert planes.dtype==np.uint8 and planes.shape==(544,960,4) and rgb.shape==(544,960,3)
    return rgb,planes
def batch(rows):
    rgbs,maps=zip(*(sample(r) for r in rows))
    x=torch.from_numpy(np.stack(rgbs)).permute(0,3,1,2).contiguous().float()/255.
    planes=torch.from_numpy(np.stack(maps))
    return x,{k:planes[:,:,:,j].contiguous() for j,k in enumerate(simple.TRAINING_KEYS)}
def audit(rows):
    # Record tensors returned to the Python caller of Simple.losses without changing the function.
    obs={}
    def audit_return(frame,event,arg):
        if event=='return' and frame.f_code is simple.losses.__code__:
            local=frame.f_locals
            for k in ('c_yes','c_ok','t_yes','t_ign','d_ign','d_yes','allowed'):
                obs[k]=local[k].numpy()
    rgb,b=batch(rows)
    n=len(rows)
    p=torch.zeros((n,3,544,960),requires_grad=True)
    c=torch.zeros((n,1,136,240),requires_grad=True)
    prev=sys.getprofile()
    try:
        sys.setprofile(audit_return)
        losses=simple.losses(None,p,c,None,b)
    finally:sys.setprofile(prev)
    assert set(losses)=={'kind','block','text_dice','line_dice','text_hit','line_hit'}
    assert all(torch.isfinite(x).all() for x in losses.values())
    sum(losses[k] for k in ('kind','block','text_dice','line_dice')).backward()
    assert torch.isfinite(p.grad).all() and torch.isfinite(c.grad).all()
    for j,r in enumerate(rows):
        img=np.asarray(Image.open(r['source_img']).convert('RGB'))
        assert np.array_equal(img,np.rint(rgb[j].permute(1,2,0).numpy()*255).astype(np.uint8))
        s,i,d,h=cv2.imread(r['source_label'],-1).transpose(2,0,1)
        ty=s>=38;tn=(s<=5)&(i==0);ti=~ty&~tn;dy=(d>=128)&~ty;di=~dy&~ty&~((h==0)&(d==0))
        for key,value in [('t_yes',ty),('t_ign',ti),('d_yes',dy),('d_ign',di)]:
            assert np.array_equal(obs[key][j],value),(r['uid'],key)
        assert np.array_equal(obs['allowed'][j],np.stack([~ty&~dy,ty|(ti&~dy),dy|di]))
        cells=np.stack([obs['c_yes'][j],obs['c_ok'][j]]).astype(np.uint8)
        assert hashlib.sha256(cells.tobytes()).hexdigest()==r['blocks']
        assert np.all(c.grad[j,0].numpy()[~obs['c_ok'][j]]==0)
        assert float(abs(p.grad[j].numpy()[:,ti&di]).max(initial=0))<1e-8
        assert (p.grad[j,1].numpy()[ty]<0).all()
        assert (c.grad[j,0].numpy()[obs['c_yes'][j]]<0).all()
if __name__=='__main__':
    torch.set_num_threads(3)
    stamp=get(W/'checkpoint44c.json')
    assert all(sha(W/n)==h for n,h in stamp['files'].items())
    rows=get(W/'manifest-c.json')
    print(runtime,torch.__version__,cv2.__version__,flush=True)
    for i in range(0,len(rows),4):
        audit(rows[i:i+4])
        if i%48==0:print(i,len(rows),flush=True)
    save('loader-c.json',dict(script=sha(Path(__file__)),runtime=runtime,torch=torch.__version__,cv2=cv2.__version__,
        device='cpu',mode='zero logits, supervised backward only, no model inference or update',samples=len(rows),
        checkpoint=sha(W/'checkpoint44c.json'),code={f:sha(code/f) for f in ('simple.py','elements.py','model2.py','model.py')},
        keys=list(simple.TRAINING_KEYS),passed=True))
    print('PASS',len(rows))
