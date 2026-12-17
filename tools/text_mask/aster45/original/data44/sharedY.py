"""Paired overlays. Random choices shared between data-volume arms. Preserve corner marks on both sides."""
from pairY import *
def spec(uid,serial,mode,neg,anchor=None):
    recipe=make_recipe('paired',serial,mode,neg,anchor)
    recipe['uid']=uid
    if neg=='corner':
        # Different small brand/slug independent of actual positive content.
        rng=random.Random(f'4127|slug|{serial}')
        lang=rng.choice(['zh','en','ja'])
        recipe['slug']=(lang,rng.choice(titles[lang]),rng.choice(fonts[lang]))
    return recipe

def render_shared(rgb,recipe):
    if recipe['negative']!='corner':
        return render(rgb,recipe)
    base,boxes,roi,ink,edge=paint(rgb,recipe,False)
    h,w=rgb.shape[:2]
    small_recipe={**recipe,'lines':[recipe['slug']]}
    neg,small,tag,_,_=paint(rgb,small_recipe,True)
    # Avoid shared JPEG blocks so corner appearance is bitwise identical in both pictures.
    if not any((r.stop+15)//16+1<=t.start//16 or (t.stop+15)//16+1<=r.start//16 for r,t in zip(roi,tag)):
        return None
    base[tag]=neg[tag]
    q=recipe['quality']
    p,n=view(base,q),view(neg,q)
    assert np.array_equal(p[tag],n[tag])
    label=project(h,w,roi,ink,edge)
    shape=label.shape[:2]
    pos_heights=[round(b[3]*shape[0]/h,2) for b in boxes]
    tiny_heights=[round(b[3]*shape[0]/h,2) for b in small]
    if recipe['mode']=='vertical':
        pos_heights[0]/=len(recipe['lines'][0][1])
    if min(pos_heights)<16 or max(tiny_heights)>11:return None
    outputs=[(simple.model_input(torch.from_numpy(a))[0],torch.from_numpy(m)) for a,m in ((n,np.zeros_like(label)),(p,label))]
    info=dict(pos=boxes,neg=small,height_positive=pos_heights,height_negative=tiny_heights,grid=shape,
        pixels=int((label[:,:,0]>=simple.CUT).sum()),ignore=int((label[:,:,1]>0).sum()))
    return outputs,info

def make_pair(rgb,uid,serial,mode,neg,anchor=None):
    for attempt in range(32):
        recipe=spec(uid,serial*32+attempt,mode,neg,anchor)
        pair=render_shared(rgb,recipe)
        if pair is not None:
            frames,info=pair
            if neg=='corner':
                gh,gw=info['grid'];h,w=rgb.shape[:2]
                x,y,b,a=info['neg'][0]
                area=np.s_[y*gh//h:math.ceil((y+a)*gh/h),x*gw//w:math.ceil((x+b)*gw/w)]
                (xn,mn),(xp,mp)=frames
                assert not mp[area].any() and torch.equal(xn[:,area[0],area[1]],xp[:,area[0],area[1]])
            return frames,info,recipe
    raise ValueError(('layout failed',uid,serial,mode,neg))

