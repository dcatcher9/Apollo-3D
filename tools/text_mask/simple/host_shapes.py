"""The host's mask of pictures of several shapes against the model's own.  Usage: host_shapes.py <build-dir> <work-dir>

The evaluation suite (tools/sbsbench) holds 16:9 clips only, so nothing there runs the mask engine at another
shape. This cuts one of its caption clips to 16:9, 4:3, 1:1, 3:4, 9:16 and 21:9, runs the built host on each (the harness's
--text-mask-qualification, which records the opacity it drew), and compares that with the packaged checkpoint's
mask of the same frame read at the same shape (elements.net_size). It fails when a shape protects nothing, or when
more than one protected pixel in a hundred falls on the other side of the cutoff (the engine is FP16, the
checkpoint FP32: a few in a thousand differ). Run it after a change to the shapes, the engine's profiles or the
passes around the network; the host's GPU is used, the model runs on the CPU. The host writes about 6 GB to the
work folder while it runs; each shape's output is removed once it is compared, and its log stays."""
import shutil
import tempfile
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE.parents[1] / 'sbsbench'))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from PIL import Image  # noqa: E402
from torch.nn import functional as F  # noqa: E402

import paths  # noqa: E402
from elements import CUT, net_size  # noqa: E402
from export_simple import Answers  # noqa: E402
from simple import Simple  # noqa: E402
from source_observation_timeline import write_observation_timeline  # noqa: E402

CLIP = HERE.parents[1] / 'sbsbench' / 'clips' / 'subtitle_cjk_highres_transitions'
SHAPES = dict(s16x9=(16, 9), s4x3=(4, 3), s1x1=(1, 1), s3x4=(3, 4), s9x16=(9, 16), s21x9=(64, 27))
FRAMES, CHECKED, MOST = 24, (8, 20), .01


def box(width, height, rw, rh):
    """The cut of that ratio: centred in width, the bottom rows in height, where the caption is."""
    if rw * height < width * rh:
        w = round(height * rw / rh) // 2 * 2
        return (width - w) // 2, 0, (width - w) // 2 + w, height
    h = round(width * rh / rw) // 2 * 2
    return 0, height - h, width, height


def main():
    build, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    frames = sorted(CLIP.glob('frame_*.png'))[:FRAMES]
    if len(frames) != FRAMES:
        sys.exit(f'Expected {FRAMES} frames in {CLIP}, found {len(frames)}')
    work.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix='mask-qualification-', dir=work))
    print(f'Run directory: {work}')
    m = Simple().eval()
    m.load_state_dict(torch.load(paths.SIMPLE_CHECKPOINT, map_location='cpu', weights_only=True)['model'])
    net = Answers(m).eval()
    failed = False
    for name, (rw, rh) in SHAPES.items():
        cut, out = work / name / 'frames', work / name / 'out'
        cut.mkdir(parents=True, exist_ok=True)
        out.mkdir(parents=True, exist_ok=True)
        for f in frames:
            im = Image.open(f)
            im.crop(box(*im.size, rw, rh)).save(cut / f.name)
        timeline = work / name / 'observation.timeline'
        write_observation_timeline(timeline, [(i + 1) * 41667 for i in range(len(frames))])
        with open(work / name / 'host.log', 'w') as log:
            command = [str(build / 'sunshine.exe'), str(HERE.parents[1] / 'sbsbench' / 'bench.conf'), '--sbs-bench',
                       '--frames', str(cut), '--out', str(out), '--observation-timeline', str(timeline),
                       '--text-mask-qualification']
            run = subprocess.run(command, cwd=build, stdout=log, stderr=subprocess.STDOUT, timeout=900)
        if run.returncode:
            print(f'{name}: the host exited {run.returncode} (see {work / name / "host.log"})')
            failed = True
            continue
        shape_failed = False
        for index in CHECKED:
            im = np.asarray(Image.open(cut / frames[index - 1].name).convert('RGB'))
            H, W = im.shape[:2]
            gh, gw = net_size(H, W)
            drawn = np.fromfile(out / 'text-mask' / f'frame_{index:05d}' / 'alpha8.u32', '<u4').reshape(H, W)
            rgb = torch.from_numpy(im.copy()).float()[None].permute(0, 3, 1, 2) / 255
            with torch.no_grad():
                maps = net(F.interpolate(rgb, (gh, gw), mode='area'))
                want = F.interpolate(maps, (H, W), mode='bilinear', align_corners=False)[0].max(0).values * 255
            host, model = drawn >= CUT, want.round().numpy() >= CUT
            differ, protected = int((host != model).sum()), int(model.sum())
            bad = protected < 1000 or differ > MOST * protected
            shape_failed |= bad
            print(f'{name} frame {index}: {W}x{H} read at {gw}x{gh}, the model protects {protected} pixels, the host '
                  f'differs at {differ}' + (' FAILED' if bad else ''))
        if shape_failed:
            failed = True
            continue
        shutil.rmtree(out)
        shutil.rmtree(cut)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
