from pathlib import Path
import hashlib, json, sys, re, os
from collections import Counter,defaultdict
import PIL, numpy as np, onnx
from PIL import Image
W=Path(__file__).resolve().parent
Y=Path(sys.argv[1])
Z=Y/'edge43'
G=Y/'align37'
D=W.parent
B=Path('E:/ApolloDev/research/p1/real_bank5_all/s27')
F=D/'held/s27'
def get(p):return json.loads(p.read_bytes())
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def save(name,data):
    p=W/name
    text=json.dumps(data,ensure_ascii=False,indent=1,allow_nan=False,sort_keys=True)+'\n'
    if p.exists():
        assert p.read_text('utf8')==text,p
    else:
        with p.open('x',encoding='utf8',newline='\n') as f:f.write(text)
runtime=[sys.executable,sys.version,'numpy '+np.__version__,'Pillow '+PIL.__version__,'onnx '+onnx.__version__]
for p in [W,Z,Y/'size28']:
    assert runtime==(p/'python.txt').read_text('utf-8-sig').splitlines()
assert sys.flags.optimize==0 and Y.resolve().is_relative_to(D.resolve())
sys.path.insert(0,str(Z))
