"""Convert the earlier logical RGBA draft to the OpenCV storage contract. Verify in actual loss."""
from env45 import *
from markA45 import derived,cv2
import cudaY,load44
def write_mask(p,planes):
 assert planes.dtype==np.uint8 and planes.shape==(544,960,4)
 ok,data=cv2.imencode('.png',planes);assert ok
 if not p.exists():
  with p.open('xb')as f:f.write(data.tobytes())
 assert np.array_equal(cv2.imread(str(p),-1),planes)
 return sha(p)
def main():
 load44.torch.set_num_threads(2)
 rev=get(V/'review-a.json');check(rev['files'])
 q,=[r for r in rev['rows']if r['label']=='native']
 u=q['uid'];p=V/q['mask'];assert sha(p)==q['target']
 logical=np.asarray(Image.open(p))
 prior=cv2.imread(str(p),-1);assert not prior[:,:,0].any()
 assert np.array_equal(logical,prior[:,:,[2,1,0,3]])
 actual=V/'labels'/f'{u}.png';actual.parent.mkdir(exist_ok=True);assert actual.parent.resolve()==actual.parent
 digest=write_mask(actual,logical)
 a=cv2.imread(str(actual),-1)
 assert int((a[:,:,0]>=38).sum())==q['positive']==11134 and int((a[:,:,1]!=0).sum())==q['ignored']
 assert hashlib.sha256(derived(*a.transpose(2,0,1)).tobytes()).hexdigest()==q['blocks']
 rgb=V/q['path'];assert sha(rgb)==q['image']
 inp=cv2.resize(cv2.imread(str(rgb)),(960,544),interpolation=cv2.INTER_AREA)
 scaled=V/'labels'/f'{u}-input.png'
 if not scaled.exists():assert cv2.imwrite(str(scaled),inp)
 assert np.array_equal(cv2.imread(str(scaled)),inp)
 rec=dict(uid=u,source_img=str(scaled),source_label=str(actual),image=sha(scaled),target=digest,blocks=q['blocks'])
 load44.audit([rec])
 assert not load44.torch.cuda.is_initialized()
 proof=[V/'targets45.py',V/'review-a.json',V/'markA45.py',p,rgb,actual,scaled,W/'load44.py',load44.code/'simple.py']
 save45('targets.json',dict(files=refs(proof),rows={u:rec},runtime=runtime,cv=cv2.__version__,scope='Only use the OpenCV-compatible corrected labels. Draft PNG remains solely as a human annotation reference. CPU gradients verified with Simple.losses.'))
 print(u,int((prior[:,:,0]>=38).sum()),int((a[:,:,0]>=38).sum()),digest)
if __name__=='__main__':main()
