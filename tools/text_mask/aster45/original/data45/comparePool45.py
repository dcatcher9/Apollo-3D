from filter45 import *
from PIL import ImageDraw
name=sys.argv[2];src=V/f'overlap-{name}.json';d=get(src);check(d['files'])
frames=get(V/f'pool-{name}.json')['rows'];s=get(V/'timed-abcd.json')
lines=[]
for k,m in d['flags'].items():
 for u,label,j,mode,v in m.values():
  pa=V/s['windows'][k]['data'] if label=='interval'else V/'eval/audit'/(k+('.gray'if label=='keyframes'else'.bin'))
  a=np.memmap(pa,'uint8','r').reshape(-1,72,128)[j]
  b,h=prepare(Path(frames[u]['path']));assert h==frames[u]['sha256']
  lines.append((k,u,label,j,mode,v,Image.fromarray(a),Image.fromarray(b)))
out=Image.new('RGB',(4*340,((len(lines)+3)//4)*120),'#181d23');draw=ImageDraw.Draw(out)
for n,(k,u,l,j,m,v,a,b)in enumerate(lines):
 x=(n%4)*340;y=(n//4)*120
 out.paste(a.resize((168,94)),(x,y));out.paste(b.resize((168,94)),(x+169,y))
 draw.text((x+2,y+97),f'{n}.  {k} / {u}  {m} {v:.3f}')
f=V/f'check-{name}.png';out.save(f)
save45(f'check-{name}.json',dict(files=refs([src,V/'comparePool45.py',f]),lines=[r[:6]for r in lines]))
print(len(lines))
