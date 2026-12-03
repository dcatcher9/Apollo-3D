"""The mask over time (owner, 2 December 2026: what the previous observation's matte and a pixel's
neighbours can do for torn, missed and false protection). Real frame sequences, each six seconds of a film
at 24 frames a second:
  caption   a film with real subtitle cues (the study's SRT files, shifted into the segment) burned in by
            libass in one of three looks; the same cues rendered alone on grey give each frame's ink
  plain     a film or drawn video with no added text (corner: its own watermark corner left out)

Two steps, so that a new rule costs no model run:
  predict   every frame once at the host's resolution: the protection opacity (0-255, the greater of text
            and corner logo, as the host's matte is made) and the cue ink, cached per segment
  rules     the cached segments in parallel, every rule in one pass over the frames

Metrics, of each rule (the host's cutoff is 38):
  coverage     the share of the cues' ink protected
  flicker      of ink pixels that are ink in this, the previous and the next frame, the share whose
               protection differs from the previous frame's
  torn         glyph-frames protected 10% to 90%: 8-connected parts of 30 px or more of the glyphs' bodies
               (the ink less its outer two pixels, so a glyph's outline fringe alone does not tear it)
  onset        the protection of a cue's ink in its first and second frame
  false px/MP  protected pixels farther than 4 px from any ink; and their share in runs of 1, 2-3, 4-8 and
               more frames (a run: the frames in a row a pixel's 3x3 neighbourhood is falsely protected)
Rules (a dict of these):
  hold L       a pixel protected in the previous frame stays protected down to opacity L (time)
  grow L       from the protected pixels, grow through 8-connected pixels of opacity L or more, `steps`
               pixels at most (space; with hold, from what hold protects); 'grow 16/3' is 3 steps
  confirm A    a newly protected pixel waits a frame unless the new pixels in its 5x5 tiles of 16x16 px
               number A or more (at 1080 rows), or it waited the frame before

Usage: python -I temporal_test.py <checkpoint> <segments.json> <cache-dir> <out.json> [workers]
segments.json: {"caption": [{"film", "start", "srt", "cue_start", "look"[, "overlay"]}...], "plain": [{"film",
"start"[, "corner": true]}...]} (outside the repository; seconds; overlay: a still RGBA picture laid over every frame,
cached as its own pixels; FFmpeg as paths.ffmpeg(), fonts from $TEXT_MASK_FONTS)
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
from multiprocessing import Pool
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import cv2  # noqa: E402
import numpy as np  # noqa: E402

W, H, FPS, SECONDS, CUT = 1920, 1080, 24, 6, 38
LOOKS = [  # Fontname, Fontsize, PrimaryColour, OutlineColour, BorderStyle, Outline, Shadow
    ('Microsoft YaHei', 54, '&H00FFFFFF', '&H00000000', 1, 3, 0),
    ('SimHei', 50, '&H0000FFFF', '&H00000000', 1, 2, 0),
    ('Arial', 50, '&H00FFFFFF', '&H00000000', 1, 0, 3),
]
FONT_FILES = ['msyh.ttc', 'simhei.ttf', 'arial.ttf']
RULES = {
    'raw': {},
    'hold 8': dict(hold=8),
    'hold 8 + grow 24/1': dict(hold=8, grow=24, steps=1),
    'hold 8 + grow 20/1': dict(hold=8, grow=20, steps=1),
    'hold 8 + grow 16/1': dict(hold=8, grow=16, steps=1),
    'hold 12 + grow 24/1': dict(hold=12, grow=24, steps=1),
}
TIMING = re.compile(r'(\d+):(\d+):(\d+)[,.](\d+) --> (\d+):(\d+):(\d+)[,.](\d+)')
K3 = np.ones((3, 3), np.uint8)


# ---- predict ----------------------------------------------------------------------------------

def srt_cues(path):
    cues = []
    for block in re.split(r'\n\s*\n', Path(path).read_text(encoding='utf-8-sig').replace('\r', '')):
        lines = block.strip().split('\n')
        at = next((i for i, ln in enumerate(lines) if '-->' in ln), None)
        m = TIMING.match(lines[at]) if at is not None else None
        if not m:
            continue
        g = [int(x) for x in m.groups()]
        t0, t1 = g[0] * 3600 + g[1] * 60 + g[2] + g[3] / 1000, g[4] * 3600 + g[5] * 60 + g[6] + g[7] / 1000
        cues.append((t0, t1, '\\N'.join(ln for ln in lines[at + 1:] if ln.strip())))
    return cues


def ass_text(cues, look):
    fn, fs, prim, outl, bs, ow, sh = LOOKS[look]

    def ts(t):
        t = max(0., t)
        return f'{int(t // 3600)}:{int(t % 3600 // 60):02d}:{t % 60:05.2f}'
    head = ('[Script Info]\nScriptType: v4.00+\nPlayResX: 1920\nPlayResY: 1080\nWrapStyle: 0\n\n[V4+ Styles]\n'
            'Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, '
            'Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, '
            'MarginL, MarginR, MarginV, Encoding\n'
            f'Style: S,{fn},{fs},{prim},{prim},{outl},&H80000000,0,0,0,0,100,100,0,0,{bs},{ow},{sh},2,60,60,60,1\n\n'
            '[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n')
    return head + ''.join(f'Dialogue: 0,{ts(a)},{ts(b)},S,,0,0,0,,{t}\n' for a, b, t in cues)


def frames(cmd, cwd):
    """The RGB frames an FFmpeg command writes to stdout, one by one."""
    p = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    size = W * H * 3
    while True:
        buf = p.stdout.read(size)
        if len(buf) < size:
            break
        yield np.frombuffer(buf, np.uint8).reshape(H, W, 3)
    p.stdout.close()
    p.wait()


def predict(ckpt, spec, cache):
    import paths
    import torch
    from model import Mask
    ffmpeg = paths.ffmpeg()[0]
    dev = torch.device('cuda' if torch.cuda.device_count() > 0 else 'cpu')
    m = Mask().to(dev).eval()
    m.load_state_dict(torch.load(ckpt, map_location=dev, weights_only=True)['model'])
    work = Path(tempfile.mkdtemp(prefix='temporal_'))
    (work / 'fonts').mkdir()
    for f in FONT_FILES:
        shutil.copy(paths.fonts() / f, work / 'fonts' / f)

    def film(seg, extra=''):
        head = [ffmpeg, '-hide_banner', '-loglevel', 'error', '-ss', f"{seg['start']:.3f}", '-i', seg['film']]
        scale = f'fps={FPS},scale={W}:{H}:flags=area'
        if seg.get('overlay'):  # a still RGBA picture over every frame (a persistent overlay)
            return head + ['-i', seg['overlay'], '-t', str(SECONDS), '-filter_complex',
                           f'[0:v]{scale}[b];[b][1:v]overlay=0:0,format=rgb24{extra}',
                           '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-']
        return head + ['-t', str(SECONDS), '-vf', f'{scale},format=rgb24{extra}',
                       '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-']
    try:
        for kind in ('caption', 'plain'):
            for k, seg in enumerate(spec[kind]):
                out = cache / f'{kind}-{k:02d}.npz'
                if out.exists():
                    continue
                onsets, ink = [], None
                if kind == 'caption':
                    cues = [(a - seg['cue_start'], b - seg['cue_start'], t) for a, b, t in srt_cues(seg['srt'])
                            if b > seg['cue_start'] and a < seg['cue_start'] + SECONDS]
                    (work / 's.ass').write_text(ass_text(cues, seg['look']), encoding='utf-8')
                    onsets = sorted({int(np.ceil(a * FPS)) for a, _, _ in cues if a > 0})
                    seq = frames(film(seg, ',ass=s.ass:fontsdir=fonts'), work)
                    grey = [ffmpeg, '-hide_banner', '-loglevel', 'error', '-f', 'lavfi', '-i',
                            f'color=c=0x808080:s={W}x{H}:r={FPS}:d={SECONDS},format=rgb24',
                            '-vf', 'ass=s.ass:fontsdir=fonts', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-']
                    ink = np.stack([np.abs(g.astype(np.int16) - 128).max(2) > 12 for g in frames(grey, work)])
                else:
                    seq = frames(film(seg), work)
                z = []
                for rgb in seq:
                    with torch.no_grad():
                        z.append(m.predict(torch.from_numpy(rgb.copy()).to(dev))[0])
                z = np.stack(z)
                n = len(z) if ink is None else min(len(z), len(ink))
                over = np.zeros((0,), bool)
                if seg.get('overlay'):
                    from PIL import Image
                    over = np.asarray(Image.open(seg['overlay']).convert('RGBA'))[..., 3] > 25
                np.savez_compressed(out, z=z[:n], ink=np.zeros((0,), bool) if ink is None else ink[:n],
                                    onsets=np.array(onsets, np.int32), corner=bool(seg.get('corner')), overlay=over)
                print(f'{kind} {k}: {n} frames', flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)


# ---- rules --------------------------------------------------------------------------------------

class Rule:
    """One rule's state over a segment's frames."""

    def __init__(self, hold=0, grow=0, steps=8, confirm=0):
        self.hold, self.grow, self.steps, self.confirm = hold, grow, steps, confirm
        self.prev = np.zeros((H, W), np.uint8)
        self.waiting = np.zeros((H, W), np.uint8)

    def step(self, z):
        p = (z >= CUT).astype(np.uint8)
        if self.hold:
            p |= self.prev & (z >= self.hold)
        if self.grow:
            weak = (z >= self.grow).astype(np.uint8)
            for _ in range(self.steps):
                g = cv2.dilate(p, K3) & weak
                if np.array_equal(g | p, p):
                    break
                p |= g
        if self.confirm:
            new = p & (1 - cv2.dilate(self.prev, K3))
            th, tw = H // 16, W // 16
            counts = new[:th * 16, :tw * 16].reshape(th, 16, tw, 16).sum((1, 3)).astype(np.float32)
            around = cv2.boxFilter(counts, -1, (5, 5), normalize=False, borderType=cv2.BORDER_CONSTANT)
            ok = np.zeros((H, W), np.uint8)
            ok[:th * 16, :tw * 16] = np.repeat(np.repeat((around >= self.confirm).astype(np.uint8), 16, 0), 16, 1)
            wait = new & (1 - ok) & (1 - cv2.dilate(self.waiting, K3))
            p &= 1 - wait
            self.waiting = wait
        self.prev = p
        return p.astype(bool)


BINS = [(1, 1), (2, 3), (4, 8), (9, 1 << 30)]


def score_segment(path):
    d = np.load(path)
    z, ink, onsets, corner = d['z'], d['ink'], set(d['onsets'].tolist()), bool(d['corner'])
    caption = ink.size > 0
    T = len(z)
    rules = {name: Rule(**kw) for name, kw in RULES.items()}
    acc = {name: dict(cov=[0, 0], flick=[0, 0], torn=[0, 0], on1=[], on2=[], fp=0, runs=[0] * 4) for name in RULES}
    last = {name: None for name in RULES}
    run_len = {name: np.zeros((H, W), np.int32) for name in RULES}
    run_fp = {name: np.zeros((H, W), np.int32) for name in RULES}
    k9 = np.ones((9, 9), np.uint8)

    def close_runs(name, ending):
        """Count the false pixels of the runs that end where `ending` is set."""
        lengths, counts = run_len[name][ending], run_fp[name][ending]
        for i, (a, b) in enumerate(BINS):
            acc[name]['runs'][i] += int(counts[(lengths >= a) & (lengths <= b)].sum())
        run_len[name][ending] = 0
        run_fp[name][ending] = 0
    for t in range(T):
        if caption:
            allowed = cv2.dilate(ink[t].astype(np.uint8), k9).astype(bool)
            body = cv2.erode(ink[t].astype(np.uint8), K3, iterations=2)
            n, lab, st, _ = cv2.connectedComponentsWithStats(body, connectivity=8)
            big = st[:, cv2.CC_STAT_AREA] >= 30
            big[0] = False
            area = st[:, cv2.CC_STAT_AREA].astype(np.float64)
            stable = ink[t] & (ink[t - 1] if t else ink[t]) & (ink[t + 1] if t + 1 < T else ink[t])
            core = ink[t].sum()
        else:
            allowed = np.zeros((H, W), bool)
            if corner:
                allowed[:int(H * .15), int(W * .7):] = True
        for name, rule in rules.items():
            p = rule.step(z[t])
            a = acc[name]
            if caption:
                a['cov'][0] += int((p & ink[t]).sum())
                a['cov'][1] += int(core)
                if t and 0 < t < T - 1:
                    a['flick'][0] += int(((p != last[name]) & stable).sum())
                    a['flick'][1] += int(stable.sum())
                if n > 1:
                    c = np.bincount(lab.ravel(), weights=p.ravel(), minlength=n) / np.maximum(area, 1)
                    a['torn'][0] += int(((c > .1) & (c < .9) & big).sum())
                    a['torn'][1] += int(big.sum())
                if t in onsets and core:
                    a['on1'].append(float((p & ink[t]).sum() / core))
                if t - 1 in onsets and core:
                    a['on2'].append(float((p & ink[t]).sum() / core))
            fp = p & ~allowed
            a['fp'] += int(fp.sum())
            near = cv2.dilate(fp.astype(np.uint8), K3).astype(bool)
            close_runs(name, (run_len[name] > 0) & ~near)
            run_len[name][near] += 1
            run_fp[name][fp] += 1
            last[name] = p
    for name in RULES:
        close_runs(name, run_len[name] > 0)
    return ('caption' if caption else 'plain'), T, acc


def summarize(results):
    res = {}
    for name in RULES:
        row = {}
        cap = [a[name] for kind, _, a in results if kind == 'caption']
        for key in ('cov', 'flick', 'torn'):
            num, den = sum(a[key][0] for a in cap), sum(a[key][1] for a in cap)
            row[key] = num / max(1, den)
        for key in ('on1', 'on2'):
            vals = [v for a in cap for v in a[key]]
            row[key] = float(np.mean(vals)) if vals else None
        for kind in ('caption', 'plain'):
            seg = [(T, a[name]) for k, T, a in results if k == kind]
            frames_ = sum(T for T, _ in seg)
            fp = sum(a['fp'] for _, a in seg)
            row[f'false {kind}'] = fp / max(1, frames_ * H * W / 1e6)
            runs = [sum(a['runs'][i] for _, a in seg) for i in range(4)]
            row[f'runs {kind}'] = [r / max(1, sum(runs)) for r in runs]
        res[name] = row
    return res


def main():
    if len(sys.argv) not in (5, 6):
        raise SystemExit(__doc__)
    sys.stdout.reconfigure(encoding='utf-8')
    ckpt, spec = sys.argv[1], json.loads(Path(sys.argv[2]).read_text(encoding='utf-8'))
    cache, out = Path(sys.argv[3]), Path(sys.argv[4])
    workers = int(sys.argv[5]) if len(sys.argv) > 5 else 8
    cache.mkdir(parents=True, exist_ok=True)
    predict(ckpt, spec, cache)
    with Pool(workers) as pool:
        results = pool.map(score_segment, sorted(cache.glob('*.npz')))
    res = summarize(results)
    out.write_text(json.dumps(dict(checkpoint=ckpt, rules=res), indent=1))
    print(f"{'rule':20s} {'cover':>6s} {'flick':>6s} {'torn':>6s} {'on1':>6s} {'on2':>6s} {'fp cap':>7s} "
          f"{'fp plain':>8s}  plain runs 1/2-3/4-8/9+")
    for name, v in res.items():
        print(f"{name:20s} {v['cov']:6.3f} {v['flick']:6.4f} {v['torn']:6.4f} {v['on1'] or 0:6.3f} "
              f"{v['on2'] or 0:6.3f} {v['false caption']:7.0f} {v['false plain']:8.0f}  "
              + '/'.join(f'{x:.2f}' for x in v['runs plain']))


if __name__ == '__main__':
    main()
