"""One representative for the Japanese upper caption. The bus livery is physical text."""
from extra45 import *
def derived(t,i,d,h):
    # Mirrors the four masks consumed by the frozen Simple loss.
    yes=t>=38;no=(t<=5)&(i==0);line=(d>=128)&~yes
    def cells(y):return y.reshape(136,4,240,4).max((1,3)).astype('uint8')
    def near(x,k):return cv2.dilate(x,np.ones((k,k),np.uint8))
    ct=cells(yes);cl=cells(line)
    target=near((1-near(1-near(ct,5),5))|ct,3)&(1-(cl&(1-ct)))
    valid=target|(1-(cells(~no)|near(target,5)))
    assert not (yes&(i>0)).any() and not (line&(h>0)).any()
    assert (target>=ct).all() and not ((valid>target)&(cells(~no)>0)).any()
    return np.stack([target,valid])

def main():
 audit=V/'boxes-a.json';v=get(audit);check(v['files'])
 file=V/'replay-a.json';doc=get(file);check(doc['files'])
 src=get(W/'training-sources-x.json')
 papers=[audit,file,V/'markA45.py',W/'training-sources-x.json',W/'labels44.py']
 rows=[];held={};pics=[]
 for r in doc['rows']:
  k=r['index'];p=V/r['path'];assert sha(p)==r['image'] and r['uid']in v['boxes']
  a=src[r['family']];assert a['id']==r['id']and a['sha256']==r['video']
  info=dict(r,source=a,split='train',new_source=False)
  if k==29:held[r['uid']]='Overlaid graphic with embedded logo. Pending separate stroke review.';continue
  if k==32:held[r['uid']]='Same caption and placement as 31.';continue
  if k==31:
   assert r['uid']=='t164826747_845'
   rgb=cv2.resize(cv2.imread(str(p)),(960,544),interpolation=cv2.INTER_AREA)[:,:,::-1]
   t=np.zeros((544,960),np.uint8)
   sl=np.s_[35:89,72:903]
   t[sl]=(rgb[sl][:,:,1]<129)*np.uint8(255)
   assert not t[:38].any()and not t[87:].any()and not t[:,:78].any()and not t[:,899:].any()
   i=((t==0)&(cv2.dilate(t,None,iterations=2)>0)).astype('uint8');d=np.zeros_like(t);h=np.ones_like(t)
   target=derived(t,i,d,h)
   mask=V/'caption-a.png';Image.fromarray(np.stack((t,i,d,h),2)).save(mask)
   assert np.array_equal(np.asarray(Image.open(mask)),np.stack((t,i,d,h),2))
   board=V/'check-caption-a.png'
   Image.fromarray(np.concatenate([rgb[:105],np.stack([t,i*160,i*160],2)[:105],rgb[285:385]])).save(board)
   papers.extend([mask,board])
   info.update(label='native',language='ja',role='explanatory_title',text='バスコレクションならではの印刷技術で細部まで再現',mask=mask.name,target=sha(mask),blocks=hashlib.sha256(target.tobytes()).hexdigest(),positive=int((t>0).sum()),ignored=int(i.sum()),preprocess='cv2.INTER_AREA 960x544 BGR to RGB',review='One Japanese main line on the upper banner. Vehicle printing, windows, accessibility decal and artwork are background.')
  else:
   assert r['label']=='background'
   info.update(review='Previews and independent text proposals reviewed. No readable primary overlay.')
  rows.append(info)
 assert len(rows)==48 and len(held)==2
 print(Counter(r['label']for r in rows),len({r['family']for r in rows}))
 save45('review-a.json',dict(files=refs(papers),rows=rows,held=held,scope='Verified training-side labels only. Not sampled, pending final source cross-checks. One prior ambiguous frame held in triage-a. No changes to data44.'))
if __name__=='__main__':main()
