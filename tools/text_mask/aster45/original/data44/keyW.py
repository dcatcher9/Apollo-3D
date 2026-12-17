from env44 import *
import subprocess,time
root=W/'holdoutW'
ff=D.parent/'tools/ffmpeg.exe'
fp=D.parent/'tools/ffprobe.exe'
def info(p):
    a=subprocess.run([str(fp),'-v','warning','-select_streams','v:0','-show_entries','stream=codec_name,width,height,avg_frame_rate,r_frame_rate:packet=pts_time,flags','-of','json',str(p)],capture_output=True,timeout=60)
    if a.returncode:return None
    d=json.loads(a.stdout);pts=np.array([float(t.get('pts_time','nan')) for t in d['packets']])
    times=[float(t['pts_time']) for t in d['packets'] if 'K' in t['flags'] and 'pts_time' in t]
    if not len(pts) or not np.isfinite(pts).all():return None
    return dict(warn=a.stderr.decode('utf8','replace')[:1024],stream=d['streams'][0],packets=len(pts),keys=times,nonincreasing=int((np.diff(pts)<=0).sum()),first=float(pts.min()),last=float(pts.max()))
def sample(p):
    stream=subprocess.run([str(ff),'-nostdin','-hide_banner','-v','error','-i',str(p),'-map','0:v:0','-c:v','copy','-bsf:v',"noise=drop='not(key)'",'-f','matroska','-'],capture_output=True,timeout=30)
    if stream.returncode or stream.stderr:raise ValueError(stream.stderr[:120])
    return subprocess.run([str(ff),'-nostdin','-hide_banner','-v','error','-threads','2','-i','pipe:0','-map','0:v:0','-threads','1','-filter_threads','1','-vf','scale=128:72:flags=area,format=gray','-fps_mode','passthrough','-f','rawvideo','-'],input=stream.stdout,capture_output=True,timeout=60)
if __name__=='__main__':
    for r in get(W/'reserve-w.json')['cases'][:7]:
        p=W/r['path']; assert r['split']=='blind' and sha(p)==get(root/f"verified/{r['id']}.json")['sha256']
        s=time.time();u=info(p);a=sample(p);print(r['id'],u['stream']['codec_name'],u['packets'],len(u['keys']),a.returncode,len(a.stdout)//9216,round(time.time()-s,2),a.stderr[:200],flush=True)
