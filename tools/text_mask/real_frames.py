"""Real frames for region training: sample frames from downloaded clips, one folder per source.

Clips: <clips>/<source>/*.(mp4|mkv|webm|mov|flv|ts|m4v). A source is one show, channel, film or game: the
train/test split is made by whole sources, so clips of one show belong in one folder. A clip lying loose in
<clips> is a source of its own.
Out: <out>/<source>/<clip stem>_<seconds>.png and <out>/index.json (one entry per frame).

Selection: a 64x36 grey look every --every seconds; a look is kept when it differs from the last kept one by more
than --diff (mean |delta|, 0..255) and is not near black; the kept looks of a clip are thinned evenly so that a
source gives at most --per-source frames. HDR clips (PQ, HLG) are tone mapped to SDR BT.709 (hable), as the
training plates are SDR. Frames wider than 3840 are scaled down. A second run skips frames already written, so
new clips can be added and the script run again.

Usage: python -I real_frames.py <clips dir> <out dir> [--every 3] [--diff 8] [--per-source 60] [--jobs 4]
"""
import argparse
import json
import math
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

FFMPEG_DIR = Path(os.environ.get('TEXT_MASK_FFMPEG', 'E:/ApolloDev/tools/ffmpeg/ffmpeg-8.1.2-essentials_build/bin'))
FFMPEG, FFPROBE = str(FFMPEG_DIR / 'ffmpeg.exe'), str(FFMPEG_DIR / 'ffprobe.exe')
EXTS = {'.mp4', '.mkv', '.webm', '.mov', '.flv', '.ts', '.m4v'}
TW, TH = 64, 36
TONEMAP = ('zscale=t=linear:npl=100,format=gbrpf32le,zscale=p=bt709,tonemap=hable:desat=0,'
           'zscale=t=bt709:m=bt709:r=tv,format=rgb24')


def probe(clip):
    out = subprocess.run([FFPROBE, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                          'stream=width,height,color_transfer:format=duration', '-of', 'json', str(clip)],
                         capture_output=True, text=True, check=True).stdout
    d = json.loads(out)
    s = d['streams'][0]
    return dict(w=int(s['width']), h=int(s['height']), dur=float(d['format'].get('duration', 0) or 0),
                hdr=s.get('color_transfer') in ('smpte2084', 'arib-std-b67'))


def looks(clip, every):
    """The clip's grey looks, one every `every` seconds: N x TH x TW uint8 (look k at k * every seconds)."""
    raw = subprocess.run([FFMPEG, '-v', 'error', '-i', str(clip), '-an', '-sn', '-vf',
                          f'fps=1/{every},scale={TW}:{TH},format=gray', '-f', 'rawvideo', '-'],
                         capture_output=True, check=True).stdout
    return np.frombuffer(raw, np.uint8).reshape(-1, TH, TW)


def choose(lk, diff, cap):
    kept, last = [], None
    for k, im in enumerate(lk):
        if im.mean() < 8:
            continue
        if last is None or np.abs(im.astype(np.int16) - last).mean() > diff:
            kept.append(k)
            last = im.astype(np.int16)
    if len(kept) > cap:
        kept = [kept[round(i * (len(kept) - 1) / (cap - 1))] for i in range(cap)] if cap > 1 else kept[:1]
    return kept


def extract(clip, t, info, out):
    vf = []
    if info['hdr']:
        vf.append(TONEMAP)
    if info['w'] > 3840:
        vf.append('scale=3840:-2:flags=area')
    cmd = [FFMPEG, '-v', 'error', '-y', '-ss', f'{t:.3f}', '-i', str(clip), '-frames:v', '1', '-an', '-sn']
    if vf:
        cmd += ['-vf', ','.join(vf)]
    subprocess.run(cmd + ['-pix_fmt', 'rgb24', str(out)], capture_output=True, check=True)
    return out.exists()


def main():
    sys.stdout.reconfigure(encoding='utf-8')  # source names are often Chinese
    ap = argparse.ArgumentParser()
    ap.add_argument('clips', type=Path)
    ap.add_argument('out', type=Path)
    ap.add_argument('--every', type=float, default=3.)
    ap.add_argument('--diff', type=float, default=8.)
    ap.add_argument('--per-source', type=int, default=60)
    ap.add_argument('--jobs', type=int, default=4)
    args = ap.parse_args()
    vid = lambda p: p.is_file() and p.suffix.lower() in EXTS  # noqa: E731
    # A folder is a source; a clip lying loose in the clips folder is a source of its own (named by the file).
    sources = [(d.name, sorted(p for p in d.rglob('*') if vid(p))) for d in sorted(args.clips.iterdir()) if d.is_dir()]
    sources += [(p.stem, [p]) for p in sorted(args.clips.iterdir()) if vid(p)]
    index_path = args.out / 'index.json'
    index = {e['file']: e for e in json.loads(index_path.read_text(encoding='utf-8'))} if index_path.exists() else {}
    for name, clips in sources:
        if not clips:
            continue
        cap = max(1, math.ceil(args.per_source / len(clips)))
        jobs = []
        for clip in clips:
            try:
                info = probe(clip)
                ks = choose(looks(clip, args.every), args.diff, cap)
            except (subprocess.CalledProcessError, KeyError, IndexError, ValueError) as e:
                print(f'  {name}/{clip.name}: unreadable ({type(e).__name__}), skipped')
                continue
            for k in ks:
                t = k * args.every
                rel = f'{name}/{clip.stem}_{t:07.1f}.png'
                jobs.append((clip, t, info, rel))
        jobs = jobs[:args.per_source] if len(jobs) <= args.per_source else \
            [jobs[round(i * (len(jobs) - 1) / (args.per_source - 1))] for i in range(args.per_source)]
        (args.out / name).mkdir(parents=True, exist_ok=True)
        todo = [j for j in jobs if not (args.out / j[3]).exists()]
        with ThreadPoolExecutor(args.jobs) as pool:
            done = list(pool.map(lambda j: extract(j[0], j[1], j[2], args.out / j[3]), todo))
        index = {f: e for f, e in index.items() if e['source'] != name}  # this run's choice replaces the old
        for clip, t, info, rel in jobs:
            if (args.out / rel).exists():
                index[rel] = dict(file=rel, source=name, clip=str(clip.relative_to(args.clips)), t=t,
                                  w=min(info['w'], 3840), hdr=info['hdr'])
        print(f'{name}: {len(clips)} clips, {len(jobs)} frames ({sum(done)} new)')
        index_path.parent.mkdir(parents=True, exist_ok=True)
        index_path.write_text(json.dumps(sorted(index.values(), key=lambda e: e['file']), ensure_ascii=False, indent=1),
                              encoding='utf-8')
    n_src = len({e['source'] for e in index.values()})
    print(f'total {len(index)} frames from {n_src} sources -> {index_path}')


if __name__ == '__main__':
    sys.exit(main())
