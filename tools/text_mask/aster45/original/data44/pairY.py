"""Deterministic same-frame counterfactuals. Labels follow glyph coverage on the Simple input grid."""
from load44 import *
from PIL import ImageDraw,ImageFont
from functools import lru_cache
import random,math
fonts={'zh':['msyh.ttc','msyhbd.ttc','simhei.ttf','simsun.ttc'],
       'ja':['msgothic.ttc','YuGothB.ttc','YuGothM.ttc'],
       'en':['arial.ttf','arialbd.ttf','calibri.ttf','calibrib.ttf','segoeui.ttf','segoeuib.ttf']}
fontroot=Path('C:/Windows/Fonts')
def font_hashes():return {f:sha(fontroot/f) for files in fonts.values() for f in files}
@lru_cache(maxsize=256)
def font(f,size):return ImageFont.truetype(str(fontroot/f),size,layout_engine=ImageFont.Layout.BASIC)
dialog=[
('再等我一会儿','Give me a moment.','少し待ってね'),
('你听见了吗','Did you hear that?','今の聞こえた？'),
('我们一起走吧','Let’s go together.','一緒に行こう'),
('就是这里','This is the place.','ここだよ'),
('他已经回去了','He already went home.','彼はもう帰ったよ'),
('让我试试看','Let me try.','やってみるよ'),
('天快亮了','It’s almost dawn.','もうすぐ夜明けだ'),
('你还记得吗','Do you remember?','覚えている？'),
('我们还有时间','We still have time.','まだ時間はある'),
('先回家吧','Let’s go home first.','まず家に帰ろう'),
('车马上就到','The bus is almost here.','もうすぐバスが来る'),
('明天再说吧','Let’s talk tomorrow.','明日また話そう'),
('今天辛苦了','Thanks for your hard work.','お疲れさまでした'),
('外面还在下雨','It’s still raining.','まだ雨が降っている'),
('你说得对','You’re right.','その通りだ'),
('这边风景真好','What a view!','いい景色だね')]
titles={'zh':['夜色','山海之间','最后一站','出发','时光','夏日来信','回家路上','新的开始','听见风声','旧城记忆','逆光','午后'],
        'ja':['朝の光','夏休み','海辺の町','帰り道','春の記憶','小さな旅','星の夜','雨上がり','第一話','明日へ','風の音','出発'],
        'en':['Daybreak','The Last Stop','Home','Quiet Streets','After Dark','A New Start','The Long Way','Final Round','New Horizons','By the Sea','Late Summer','Coming Home']}
modes=('zh','en','ja','zh+en','ja+en','title','vertical','date','alnum')
negative=('clean','tiny','corner')
def make_recipe(uid,serial,mode,neg,anchor=None):
    assert mode in modes and neg in negative
    rng=random.Random(f'4127|{uid}|{serial}|{mode}|{neg}')
    lang=mode.split('+')[0] if mode in modes[:5] else rng.choice(['zh','en','ja'])
    if mode=='vertical':lang=rng.choice(['zh','ja'])
    if mode=='alnum':lang='en'
    phrase=rng.choice(dialog)
    lines=[(lang,phrase[['zh','en','ja'].index(lang)])]
    if '+' in mode:lines.append(('en',phrase[1]))
    if mode in ('title','vertical'):lines=[(lang,rng.choice(titles[lang]))]
    if mode=='date':
        y,m,d=rng.randint(1975,2026),rng.randint(1,12),rng.randint(1,28)
        lines=[(lang,f'{y}年{m}月{d}日' if lang!='en' else f'{y} / {m:02} / {d:02}')]
    if mode=='alnum':lines=[(lang,rng.choice(['ROUND','Part','Day','EPISODE','Stage','Chapter','Season'])+' '+str(rng.randint(1,99)))]
    if anchor is None:
        if mode=='vertical':anchor=[rng.choice([.14,.24,.73,.88]),rng.uniform(.35,.65)]
        elif mode in modes[:5]:anchor=[rng.uniform(.42,.58),rng.uniform(.74,.90)]
        else:anchor=[rng.uniform(.22,.78),rng.uniform(.15,.84)]
    return dict(uid=uid,serial=serial,mode=mode,negative=neg,anchor=anchor,
        lines=[(l,v,rng.choice(fonts[l])) for l,v in lines],
        size=rng.randint(34,54) if mode in ('vertical','title') else rng.randint(27,37),
        foreground=rng.choice([(255,255,255),(248,246,238),(255,235,125),(255,255,255),(245,249,255),(24,24,26)]),
        stroke=rng.choice([.05,.068,.095]),opacity=rng.uniform(.90,1.0),
        quality=rng.choice([0,0,76,84,92,96]),tiny=rng.randint(6,9),
        corner=[rng.choice([.06,.94]),rng.choice([.04,.96])],alpha=rng.uniform(.28,.62))

def glyphs(line,height,vertical):
    lang,word,file=line
    ft=font(file,height)
    chars=list(word) if vertical else [word]
    runs=[]
    for glyph in chars:
        box=ft.getbbox(glyph)
        w,h=box[2]-box[0],box[3]-box[1]
        assert w>0 and h>0
        part=Image.new('L',(w,h))
        ImageDraw.Draw(part).text((-box[0],-box[1]),glyph,font=ft,fill=255)
        assert part.getbbox(),(glyph,file,height)
        runs.append(part.crop(part.getbbox()))
    gap=max(1,round(height*.15))
    out=Image.new('L',(max(r.width for r in runs),sum(r.height for r in runs)+(len(runs)-1)*gap))
    y=0
    for r in runs:
        out.paste(r,((out.width-r.width)//2,y));y+=r.height+gap
    return out
def paint(rgb,recipe,small):
    h,w=rgb.shape[:2];gh,gw=simple.net_size(h,w)
    vertical=recipe['mode']=='vertical'
    corner=small and recipe['negative']=='corner'
    anchor=recipe['corner'] if corner else recipe['anchor']
    if corner:vertical=False
    lines=recipe['lines'][:1] if corner else recipe['lines']
    unit=recipe['tiny'] if small else recipe['size']
    # Fonts refer to glyph height on the actual network grid, including each bilingual row.
    for attempt in range(12):
        masks=[]
        for j,line in enumerate(lines):
            height=round((.9 if j else 1.)*unit*h/gh)
            if line[0]=='en':height=round(height*1.17)
            part=glyphs(line,height,vertical)
            masks.append(part)
        gap=max(1,round(unit*h/gh*.25))
        mw=max(q.width for q in masks)
        mh=sum(q.height for q in masks)+gap*(len(masks)-1)
        if mw<w*.90 and mh<h*.88:break
        unit-=2
    else:raise ValueError(('fit',recipe))
    radius=max(1,round(unit*recipe['stroke']*min(h/gh,w/gw)))
    pad=radius+2
    left=min(max(pad,round(anchor[0]*w-mw/2)),w-mw-pad)
    top=min(max(pad,round(anchor[1]*h-mh/2)),h-mh-pad)
    assert left>=pad and top>=pad
    ink=np.zeros((mh+2*pad,mw+2*pad),dtype=np.uint8)
    boxes=[];y=pad
    for q in masks:
        x=pad+(mw-q.width)//2
        ink[y:y+q.height,x:x+q.width]=np.asarray(q)
        boxes.append([left+x-pad,top+y-pad,q.width,q.height])
        y+=q.height+gap
    edge=cv2.dilate(ink,cv2.getStructuringElement(cv2.MORPH_ELLIPSE,(2*radius+1,)*2))
    region=np.s_[top-pad:top+mh+pad,left-pad:left+mw+pad]
    out=rgb.copy()
    fg=np.array(recipe['foreground'],np.float32)
    stroke=8 if fg.mean()>128 else 253
    alpha=recipe['alpha'] if corner else recipe['opacity']
    a=ink[...,None].astype(np.float32)/255
    b=edge[...,None].astype(np.float32)/255
    patch=rgb[region].astype(np.float32)
    out[region]=np.rint(patch*(1-alpha*b)+alpha*(stroke*(b-a)+a*fg)).clip(0,255).astype('uint8')
    return out,boxes,region,ink,edge
def view(rgb,q):
    if not q:return rgb
    ok,encoded=cv2.imencode('.jpg',cv2.cvtColor(rgb,cv2.COLOR_RGB2BGR),[cv2.IMWRITE_JPEG_QUALITY,q])
    assert ok
    return cv2.cvtColor(cv2.imdecode(encoded,cv2.IMREAD_COLOR),cv2.COLOR_BGR2RGB)
def project(h,w,region,ink,edge):
    z=np.zeros((h,w,2),np.uint8)
    z[region]=np.stack((ink,edge),axis=-1)
    p=torch.from_numpy(z).permute(2,0,1)[None].float()
    proj=torch.nn.functional.interpolate(p,simple.net_size(h,w),mode='area')[0].round().byte().numpy()
    t,e=proj
    fringe=((t<simple.CUT)&(e>0)).astype('uint8')*255
    return np.stack((t,fringe,np.zeros_like(t),fringe),axis=-1)
def render(rgb,recipe):
    h,w=rgb.shape[:2]
    pos,boxes,roi,ink,edge=paint(rgb,recipe,False)
    neg=rgb;small=[]
    if recipe['negative']!='clean':neg,small,*_=paint(rgb,recipe,True)
    label=project(h,w,roi,ink,edge)
    shape=label.shape[:2]
    pos_heights=[round(b[3]*shape[0]/h,2) for b in boxes]
    tiny_heights=[round(b[3]*shape[0]/h,2) for b in small]
    if recipe['mode']=='vertical':
        n=len(recipe['lines'][0][1])
        pos_heights[0]/=n
        if small and recipe['negative']=='tiny':tiny_heights[0]/=n
    if min(pos_heights)<16 or max(tiny_heights,default=0)>11:return None
    p,n=[view(a,recipe['quality']) for a in (pos,neg)]
    outputs=[(simple.model_input(torch.from_numpy(a))[0],torch.from_numpy(m)) for a,m in ((n,np.zeros_like(label)),(p,label))]
    info=dict(pos=boxes,neg=small,height_positive=pos_heights,height_negative=tiny_heights,grid=shape,
        pixels=int((label[:,:,0]>=simple.CUT).sum()),ignore=int((label[:,:,1]>0).sum()))
    return outputs,info
def read_frame(r):
    p=W/'rawY'/(r['uid']+'.png')
    bgr=cv2.imread(str(p))
    assert bgr is not None and list(bgr.shape[:2])==r['hw'] and hashlib.sha256(memoryview(bgr)).hexdigest()==r['bgr_sha256']
    return cv2.cvtColor(bgr,cv2.COLOR_BGR2RGB)
def signature(pair):
    return [hashlib.sha256(memoryview(t.contiguous().numpy())).hexdigest() for row in pair for t in row]

