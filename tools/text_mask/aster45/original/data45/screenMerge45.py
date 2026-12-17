"""Review-ledger merge. Screen across all reviewed training batches and enforce independent group reservations."""
from filter45 import *
def merge(tag):
 spec=get(V/'reserved-abc.json');check(spec['files']);files=[V/'reserved-abc.json',V/'screenMerge45.py',V/'filter45.py',V/'triage-a.json',W/'training-background-z.json',old/'frames-train.csv']
 ids=set(t for r in spec['selected'].values()for t in r['members'])
 for n in ['checkpoint-d.json','packets.json','queue-d.json','timed-abcd.json']:
  path=V/n;files.append(path);check(get(path)['files'])
 base=get(V/'checkpoint-d.json')
 allowed=set(base['reviewed']);bad=set(get(V/'packets.json')['bad'])
 ids2=set(get(V/'queue-d.json')['quarantine'])
 assert ids<=ids2==set(get(V/'timed-abcd.json')['quarantine'])
 ids=ids2
 labels=[];held={};imgs=[];reserved=set()
 for c in tag:
  p=V/f'pass-{c}.json';d=get(p);check(d['files']);files.append(p)
  f=V/f'review-{c}.json';q=get(f);check(q['files']);files.append(f)
  for row in q['rows']:
   if row['uid']not in d['kept']:continue
   if c in 'ab' and row['uid']not in allowed:
    assert row['uid']in base['train_held'];held[row['uid']]='packet';continue
   assert row['id']not in bad
   assert row['id']not in ids and row['split']=='train'
   assert row['uid']not in reserved;reserved.add(row['uid'])
   path=V/row['path'];g,h=prepare(path);assert h==row['image']
   assert row['label']in ('background','native')
   imgs.append(g);labels.append(row)
 former=get(V/'triage-a.json')['legacy_review']
 with (old/'frames-train.csv').open(encoding='utf-8-sig',newline='')as h:oldframes=list(csv.DictReader(h))
 assert set(former)<=set(r['uid']for r in oldframes)
 assert set(r['id']for r in oldframes).isdisjoint(ids)
 assert not set(r['bgr_sha256']for r in get(W/'training-background-z.json'))&set(v['bgr_sha256']for v in labels)
 arr=matrix(imgs);indices=[];hashes=[];approved=[]
 for j,v in enumerate(labels):
  if v['label']=='native':assert sha(V/v['mask'])==v['target']
  h=int(v['phash'],16);g=ph(imgs[j])
  if indices:
   gap=np.array([min((x^y).bit_count() for x in (h,g)for y in z)for z in hashes])
   corr=(arr[indices]@arr[j].T).max((1,2))
   bad=np.flatnonzero((gap<=8)|(corr>=.925))
   if len(bad):
    k=int(bad[0]);held[v['uid']]=dict(other=approved[k]['uid'],corr=float(corr[k]),dist=int(gap[k]));continue
  approved.append(v);indices.append(j);hashes.append((h,g))
 assert {v['uid']for v in approved if v['index']<422}==allowed
 totals=Counter(t['label']for t in approved);print(totals,len(held),len(set(t['family']for t in approved)))
 save45(f'screened-{tag}.json',dict(files=refs(files),rows=approved,totals=totals,held=held,previous_hold=former,scope='Training candidates only, before new evaluation pixel comparison and final freeze. Existing sources.'))
if __name__=='__main__':merge(sys.argv[2])
