"""Round 44. Separate true-size forwards, one reduction in original sample order."""
from load44 import simple,torch
from torch.nn import functional as F
from collections import defaultdict

parts=('block','kind','line_dice','text_dice')

def forward(net,rows,device,amp=True):
    """Each row is (CHW RGB float 0..1, HWC uint8 supervision). No padding."""
    sizes=defaultdict(list)
    for i,(img,mask) in enumerate(rows):
        h,w=img.shape[-2:]
        assert img.shape==(3,h,w) and mask.shape==(h,w,4) and mask.dtype==torch.uint8
        assert (h,w)==simple.net_size(h,w)
        sizes[h,w].append(i)
    result=[]
    for idx in sizes.values():
        x=torch.stack([rows[i][0] for i in idx]).to(device=device,memory_format=torch.channels_last)
        t=torch.stack([rows[i][1] for i in idx]).to(device=device)
        b={k:t[...,j].contiguous() for j,k in enumerate(simple.TRAINING_KEYS)}
        with torch.autocast('cuda',dtype=torch.bfloat16,enabled=amp and x.is_cuda):
            z,c,_=net(x,with_lines=True)
        result.append((idx,z.float(),c.float(),b))
    return result

def local(kind,blocks,b):
    """Simple.losses up to the global reduction. Keep block morphology inside each image."""
    t=b['stroke']>=simple.CUT
    no=(b['ignore']==0)&(b['stroke']<=5)
    d=(b['deco']>=simple.GRAPHIC)&~t
    d_no=(b['deco_ignore']==0)&(b['deco']==0)
    allowed=torch.stack((~t&~d,t|(~no&~d),d|(~d_no&~t)),1)
    logp=F.log_softmax(kind,1)
    cost=-torch.logsumexp(logp.masked_fill(~allowed,float('-inf')),1)
    p=logp.exp()
    def near(v,k):return F.max_pool2d(v[:,None].float(),k,1,k//2)[:,0]>0
    def cell(v):return F.max_pool2d(v[:,None].float(),4)[:,0]>0
    ct,cl=cell(t),cell(d)
    yes=near(~near(~near(ct,5),5)|ct,3)&~(cl&~ct)
    ok=yes|~(cell(~no)|near(yes,5))
    x=F.binary_cross_entropy_with_logits(blocks[:,0],yes.float(),reduction='none')
    return (cost,~allowed[:,0],allowed[:,0]&~(allowed[:,1]&allowed[:,2]),
            x,yes,ok&~yes,blocks[:,0].sigmoid(),ok,p[:,1],t,t|no,p[:,2],d,d|d_no|t)

def reduce_batch(groups):
    """Use original reducers and top-k tie order. Return just the four differentiated terms."""
    order=[j for ix,*_ in groups for j in ix]
    assert sorted(order)==list(range(len(order))) and order
    if len(groups)==1 and order==sorted(order):
        _,z,c,b=groups[0]
        terms=simple.losses(None,z,c,None,b)
        return {k:terms[k] for k in parts}
    rows=[None]*len(order)
    for ids,z,c,b in groups:
        assert len(ids)==len(z)==len(c)
        terms=local(z,c,b)
        for i,slot in enumerate(ids):
            rows[slot]=tuple(v[i].flatten() for v in terms)
    (cost,label,ground,x,yes,bg,bp,ok,p1,t,ask_t,p2,d,ask_d)=[torch.cat(a) for a in zip(*rows,strict=True)]
    counts=torch.stack((label.sum(),ground.sum(),yes.sum(),bg.sum())).tolist()
    return dict(kind=simple.balanced(cost,label,ground,counts[:2]),
                block=simple.balanced(x,yes,bg,counts[2:])+simple.dice(bp,yes,ok),
                text_dice=simple.dice(p1,t,ask_t),line_dice=simple.dice(p2,d,ask_d))

