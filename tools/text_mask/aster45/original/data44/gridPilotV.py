"""CPU-only diagnostic on training text. No weights or raw video files written."""
from load44 import *
from collections import defaultdict
def independent(s,i,d,h):
    def tab(x):
        a,b=x.shape
        return x.reshape(a//4,4,b//4,4).max((1,3)).astype('uint8')
    def around(x,k):return cv2.dilate(x,np.ones((k,k),np.uint8))
    ink=tab(s>=38);deco=tab((d>=128)&(s<38))
    core=around((1-around(1-around(ink,5),5))|ink,3)&(1-(deco&(1-ink)))
    ok=core|(1-(tab((s>5)|(i!=0))|around(core,5)))
    return np.stack([core,ok])
def native_grid(r,x):
    assert list(x.shape[:2])==r['hw'] and hashlib.sha256(x.tobytes()).hexdigest()==r['bgr_sha256']
    rgb=cv2.cvtColor(x,cv2.COLOR_BGR2RGB)
    signal=simple.model_input(torch.from_numpy(rgb))[0].contiguous()
    h,w=simple.net_size(*r['hw'])
    assert signal.shape==(3,h,w) and 0<=signal.min()<=signal.max()<=1
    assert sha(W/r['mask'])==r['target']
    label=cv2.imread(str(W/r['mask']),-1)
    assert label.shape==(544,960,4) and label.dtype==np.uint8
    planes=cv2.resize(label,(w,h),interpolation=cv2.INTER_NEAREST_EXACT)
    return dict(uid=r['uid'],label=planes,tensor=signal,blocks=r['blocks'])
def audit_native(rows):
    # Record tensors returned to the Python caller of Simple.losses without changing the function.
    obs={}
    def audit_return(frame,event,arg):
        if event=='return' and frame.f_code is simple.losses.__code__:
            local=frame.f_locals
            for k in ('c_yes','c_ok','t_yes','t_ign','d_ign','d_yes','allowed'):
                obs[k]=local[k].numpy()
    rgb=torch.stack([r['tensor'] for r in rows]);H,X=rgb.shape[-2:]
    planes=torch.from_numpy(np.stack([r['label'] for r in rows]))
    b={k:planes[:,:,:,j].contiguous() for j,k in enumerate(simple.TRAINING_KEYS)}
    n=len(rows)
    p=torch.zeros((n,3,H,X),requires_grad=True)
    c=torch.zeros((n,1,H//4,X//4),requires_grad=True)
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
        s,i,d,h=r['label'].transpose(2,0,1)
        ty=s>=38;tn=(s<=5)&(i==0);ti=~ty&~tn;dy=(d>=128)&~ty;di=~dy&~ty&~((h==0)&(d==0))
        for key,value in [('t_yes',ty),('t_ign',ti),('d_yes',dy),('d_ign',di)]:
            assert np.array_equal(obs[key][j],value),(r['uid'],key)
        assert np.array_equal(obs['allowed'][j],np.stack([~ty&~dy,ty|(ti&~dy),dy|di]))
        cells=np.stack([obs['c_yes'][j],obs['c_ok'][j]]).astype(np.uint8)
        assert np.array_equal(cells,independent(s,i,d,h))
        assert ty.sum()>0
        r['measured']=dict(uid=r['uid'],positive=int(ty.sum()),blocks=int(cells[0].sum()),ignored=int(ti.sum()),shape=[H,X],cells=hashlib.sha256(cells.tobytes()).hexdigest(),rgb=hashlib.sha256(rgb[j].numpy().tobytes()).hexdigest())
        if (H,X)==(544,960):assert r['measured']['cells']==r['blocks']
        assert np.all(c.grad[j,0].numpy()[~obs['c_ok'][j]]==0)
        assert float(abs(p.grad[j].numpy()[:,ti&di]).max(initial=0))<1e-8
        assert (p.grad[j,1].numpy()[ty]<0).all()
        assert (c.grad[j,0].numpy()[obs['c_yes'][j]]<0).all()

if __name__=='__main__':
    torch.set_num_threads(2)
    files=['gridPilotV.py','repair-v.json','shape-v.json','training-text-v2.json','load44.py']
    for f in files[1:3]:assert all(sha(W/n)==v for n,v in get(W/f)['files'].items())
    checks={x['uid']:x for x in get(W/'shape-v.json')['checks'] if 'roundtrip_iou' in x}
    sources=defaultdict(dict);buckets=defaultdict(list)
    for r in get(W/'training-text-v2.json'):
        if r['uid'] in checks:sources[r['source']][r['frame']]=r
    for path,queue in sources.items():
        r=next(iter(queue.values()));assert sha(W/path)==get(W/f"verified-{r['id']}.json")['sha256']
        cap=cv2.VideoCapture(str(W/path),cv2.CAP_FFMPEG,[cv2.CAP_PROP_N_THREADS,2])
        try:
            for idx in range(max(queue)+1):
                assert cap.grab()
                if idx not in queue:continue
                ok,x=cap.retrieve();assert ok
                item=native_grid(queue[idx],x);buckets[item['label'].shape[:2]].append(item)
        finally:cap.release()
    results=[]
    for key,group in buckets.items():
        for j in range(0,len(group),4):audit_native(group[j:j+4])
        results.extend(q['measured'] for q in group)
        print(key,len(group),flush=True)
    assert len(results)==len(checks)==29 and {r['uid'] for r in results}==set(checks)
    for r in results:
        p=checks[r['uid']]
        assert r['shape']==p['net_hw'] and (r['positive']==p['pixels'] or r['uid']=='11-31-49')
    assert not torch.cuda.is_initialized()
    save('grid-pilot-v.json',dict(files={f:sha(W/f) for f in files},code=sha(code/'simple.py'),runtime=runtime,results=results,status='29 text frames on CPU from verified native video including V2 correction. Four raw mask channels projected together by nearest-exact. Recomputed block and ignore targets, compared against Simple and checked backward using zero logits. No predictions or training. Projected labels require further visual QC, sampler not locked.'))
    print('PASS',len(results))
