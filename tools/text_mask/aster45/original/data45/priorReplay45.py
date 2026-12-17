"""Explicit verification of every earlier training still on the 12 flagged sources."""
from extra45 import *
from keyW import fp,subprocess
pk=get(V/'packets.json');check(pk['files'])
p=get(V/'train-extra-plan.json');check(p['files'])
with (old/'frames-train.csv').open(encoding='utf-8-sig',newline='')as f: frm={r['uid']:r for r in csv.DictReader(f)}
prior=get(W/'training-background-z.json')
files=[V/'priorReplay45.py',V/'extra45.py',V/'packets.json',V/'train-extra-plan.json',old/'frames-train.csv',W/'training-background-z.json']
report={};holds={};counts=Counter()
for r in p['entries']:
 k=r['id']
 if k not in pk['bad']:continue
 path=W/r['path'];assert sha(path)==r['sha256']
 selected={a['frame']:a for a in prior if a['id']==k}
 proc=subprocess.run([str(fp),'-v','error','-select_streams','v:0','-show_frames','-show_entries','frame=pts_time','-of','json','-threads','2',str(path)],capture_output=True,timeout=240)
 pts=[float(t['pts_time']) if 'pts_time'in t else None for t in json.loads(proc.stdout)['frames']]
 cap=cv2.VideoCapture(str(path),cv2.CAP_FFMPEG,[cv2.CAP_PROP_N_THREADS,2]);assert cap.isOpened()
 seen={};n=0;errors=[]
 try:
  while cap.grab():
   i=n;n+=1
   if i not in selected:continue
   a=selected[i];uid=a['uid'];png=W/frm[uid]['file'];files.append(png)
   assert sha(png)==frm[uid]['sha256'] and a['bgr_sha256']==hashlib.sha256(cv2.imread(str(png)).tobytes()).hexdigest()
   ok,img=cap.retrieve();sec=cap.get(cv2.CAP_PROP_POS_MSEC)/1000
   pixels=ok and hashlib.sha256(img.tobytes()).hexdigest()==a['bgr_sha256']
   ts=i<len(pts)and pts[i]!=None and abs(pts[i]-a['sec'])<=.0011 and abs(sec-a['sec'])<=.0011
   seen[uid]=dict(pixels=pixels,ts=ts,sec=sec,reference=a['sec'],ffprobe=pts[i]if i<len(pts)else None)
   if not pixels or not ts:errors.append(uid)
 finally:cap.release()
 if len(seen)!=len(selected)or n!=len(pts)or n!=pk['rows'][k]['frames']:errors.append('length')
 if proc.stderr or proc.returncode:errors.append('decoder')
 if 'container'in pk['bad'][k] or 'sampling'in pk['bad'][k]:errors.append('source')
 if errors:holds[k]=errors
 report[k]=dict(frames=n,decoded=len(pts),checked=seen,errors=errors)
 counts['hold'if errors else 'verified']+=len(selected)
 print(k,len(seen),n,len(pts),errors,flush=True)
assert set(report)==set(pk['bad'])and sum(counts.values())==149
save45('prior-replay.json',dict(files=refs(files),fp=sha(fp),runtime=runtime,cv=cv2.__version__,holds=holds,counts=counts,report=report,scope='Prior stills only. Keep all additional samples from packet holds excluded. Any warning beyond packet count, any failed PTS, RGB or frame count excludes the whole group pending investigation.'))
print(counts)
