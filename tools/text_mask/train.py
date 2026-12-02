"""Train the bounded subtitle mask model.  Usage: train.py <run-dir> [--steps N] [--batch B] [--init ckpt]"""
import argparse
import json
import math
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch.nn import functional as F  # noqa: E402
from torch.utils.data import DataLoader  # noqa: E402

from model import AXES, BRANCH, GH, GW, LOGO_SEP, Mask, bounds_and_features, head_inputs, radii, to_band  # noqa: E402
from synth import Bands  # noqa: E402


def collate(items):
    if len(items[0]) == 10:  # twins: the first halves of the batch, then their twins in the same order
        items = [i[:5] for i in items] + [i[5:] for i in items]
    # (picture, ink, kind, ink of no line, ...): five parts, or six with MASK_AXES (a column's ink before the logo)
    return tuple(torch.tensor([i[k] for i in items]) if k == 2 else torch.from_numpy(np.stack([i[k] for i in items])) for k in range(len(items[0])))


def load_into(model, state):
    """Copies a checkpoint into a model of other widths: equal shapes whole, others by their leading part."""
    own = model.state_dict()
    for k, v in state.items():
        if k in own:
            t = own[k]
            if t.shape == v.shape:
                t.copy_(v)
            elif t.dim() == v.dim():
                sl = tuple(slice(0, min(a, b)) for a, b in zip(t.shape, v.shape))
                t[sl].copy_(v[sl])


def sample_points(alpha, n, k):
    """alpha: BxHxW in 0..1.  Returns ys, xs (BxN): near edges, in the caption's area, and anywhere."""
    B, H, W = alpha.shape
    a = alpha[:, None]
    grow = F.max_pool2d(a, 2 * k + 1, 1, k)
    shrink = -F.max_pool2d(-a, 2 * k + 1, 1, k)
    near = ((grow - shrink) > .05).float().flatten(1)
    small = F.max_pool2d(F.avg_pool2d(grow, 8, 8), 9, 1, 4)
    area = (F.interpolate(small, (H, W), mode='nearest') > .01).float().flatten(1)
    uni = torch.full_like(near, 1. / (H * W))
    clear = a < .03

    def closed(ky, kx):
        g = F.max_pool2d(a, (2 * ky + 1, 2 * kx + 1), 1, (ky, kx))
        return (-F.max_pool2d(-g, (2 * ky + 1, 2 * kx + 1), 1, (ky, kx)) > .5) & clear
    tiny = closed(2, 2).float().flatten(1)
    gap = (closed(k, k) | closed(0, max(4, W // 90))).float().flatten(1)

    def share(m):
        return m / m.sum(1, keepdim=True).clamp_min(1)
    # The middle of a stroke: ink with ink all around it, farther from any edge than the head can see.
    core = (shrink > .9).float().flatten(1)
    p = .22 * uni + .28 * share(near) + .12 * share(area) + .16 * share(gap) + .10 * share(tiny) + .12 * share(core)
    idx = torch.multinomial(p, n, replacement=True)
    weight = 1 + 1.5 * gap.gather(1, idx) + 2. * tiny.gather(1, idx) + 2. * core.gather(1, idx)
    return idx // W, idx % W, weight


_JOB = []  # the job's handle, held for the life of the process


def end_workers_with_me():
    """On Windows, put this process in a job whose processes all end when its last handle closes, so the data
    loader's workers (started later, and so in the job too) end with the trainer however it ends: a timeout, a
    forced stop or a crash. Windows does not end child processes with their parent, and stopped runs left
    their persistent workers behind holding gigabytes. The job's handle is held until this process exits."""
    if sys.platform != 'win32':
        return
    import ctypes
    from ctypes import wintypes

    class Basic(ctypes.Structure):
        _fields_ = [('PerProcessUserTimeLimit', ctypes.c_int64), ('PerJobUserTimeLimit', ctypes.c_int64),
                    ('LimitFlags', wintypes.DWORD), ('MinimumWorkingSetSize', ctypes.c_size_t),
                    ('MaximumWorkingSetSize', ctypes.c_size_t), ('ActiveProcessLimit', wintypes.DWORD),
                    ('Affinity', ctypes.c_size_t), ('PriorityClass', wintypes.DWORD), ('SchedulingClass', wintypes.DWORD)]

    class Io(ctypes.Structure):
        _fields_ = [(n, ctypes.c_uint64) for n in ('Read', 'Write', 'Other', 'ReadBytes', 'WriteBytes', 'OtherBytes')]

    class Extended(ctypes.Structure):
        _fields_ = [('Basic', Basic), ('Io', Io), ('ProcessMemoryLimit', ctypes.c_size_t), ('JobMemoryLimit', ctypes.c_size_t),
                    ('PeakProcessMemoryUsed', ctypes.c_size_t), ('PeakJobMemoryUsed', ctypes.c_size_t)]
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    k.CreateJobObjectW.restype = wintypes.HANDLE
    k.GetCurrentProcess.restype = wintypes.HANDLE
    job = k.CreateJobObjectW(None, None)
    info = Extended()
    info.Basic.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    ok = job and k.SetInformationJobObject(wintypes.HANDLE(job), 9, ctypes.byref(info), ctypes.sizeof(info))  # extended limits
    ok = ok and k.AssignProcessToJobObject(wintypes.HANDLE(job), wintypes.HANDLE(k.GetCurrentProcess()))
    if not ok:
        print(f'warning: no job object (error {ctypes.get_last_error()}); workers may outlive a stopped run', flush=True)
        return
    _JOB.append(job)


def main():
    end_workers_with_me()
    ap = argparse.ArgumentParser()
    ap.add_argument('run', type=Path)
    ap.add_argument('--steps', type=int, default=6000)
    ap.add_argument('--batch', type=int, default=6)
    ap.add_argument('--points', type=int, default=40000)
    ap.add_argument('--workers', type=int, default=10)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--init', type=Path)
    ap.add_argument('--lr', type=float, default=1.5e-3)
    ap.add_argument('--blr', type=float, default=1.2e-4)
    args = ap.parse_args()
    args.run.mkdir(parents=True, exist_ok=True)
    (args.run / 'args.json').write_text(json.dumps({k: str(v) for k, v in vars(args).items()}, indent=1))
    torch.manual_seed(args.seed)
    dev = torch.device('cuda')
    model = Mask().to(dev)
    pair = os.environ.get('MASK_PAIR') == '1'
    drawn_role = os.environ.get('MASK_DRAWN_ROLE') == 'level'
    if args.init:
        state = torch.load(args.init, map_location=dev, weights_only=True)['model']
        if BRANCH and 'coarse.logo_mid.0.0.weight' not in state:
            # MASK_BRANCH from a start of the shared form: the row region is the start's region, the logo
            # decoder begins as a copy of the text decoder (its ink outputs as the start's logo ones, its
            # features as the text's), and the column region begins from its own first values.
            s = {}
            for k, v in state.items():
                if k.startswith('coarse.level.'):
                    s['coarse.level.row.' + k[len('coarse.level.'):]] = v
                    continue
                s[k] = v
                for part in ('mid', 'fine'):
                    if k.startswith(f'coarse.{part}.'):
                        s[f'coarse.logo_{part}.' + k[len(f'coarse.{part}.'):]] = v.clone()
            s['coarse.logo_out.weight'] = torch.cat((state['coarse.logo_out.weight'], state['coarse.out.weight'][2:]))
            s['coarse.logo_out.bias'] = torch.cat((state['coarse.logo_out.bias'], state['coarse.out.bias'][2:]))
            missing, unexpected = model.load_state_dict(s, strict=False)
            assert all(k.startswith('coarse.level.col.') for k in missing) and not unexpected, (missing, unexpected)
            model.coarse.gate = model.coarse.logo = True
            state = None
    if args.init and state is not None:
        slim_start = model.slim and state['coarse.out.weight'].shape[1] != model.coarse.out.weight.shape[1]
        # MASK_AXES from a start whose region has one part: the rows' part begins as that region.
        axes_start = AXES and not BRANCH and state['coarse.level.1.weight'].shape[0] != model.coarse.level[1].weight.shape[0]
        if slim_start or axes_start:
            with torch.no_grad():
                load_into(model, state)  # a slim model starts from the leading channels of the wide one
            state = None
    if args.init and state is not None:
        model.load_state_dict(state)
        if not model.coarse.logo:  # a start without a logo mask: its edge network begins as the text one
            model.head_logo.load_state_dict(model.head.state_dict())
        model.coarse.gate = model.coarse.logo = True  # parts a start lacks begin from their own first values
    if os.environ.get('MASK_BN') == '1':  # the backbone's batch normalization takes part in the training
        from backbone_bn import put_back
        from model import build_backbone
        print('batch-norm layers put back:', put_back(model.coarse.backbone.cpu(), reference=build_backbone()), flush=True)
        model.to(dev)
    back = list(model.coarse.backbone.parameters())
    rest = [p for n, p in model.named_parameters() if not n.startswith('coarse.backbone.')]
    opt = torch.optim.AdamW([dict(params=back, lr=args.blr), dict(params=rest, lr=args.lr)], weight_decay=.01)
    base = [args.blr, args.lr]
    # MASK_GH=544: whole pictures (full_synth.Pictures) for the one-pass trial; otherwise bottom bands.
    pictures = Bands
    if GH != 160:
        from full_synth import Pictures as pictures
    data = DataLoader(pictures(args.batch, seed=args.seed), batch_size=args.batch, shuffle=False, num_workers=args.workers, collate_fn=collate,
                      persistent_workers=args.workers > 0, prefetch_factor=3 if args.workers else None)
    log = (args.run / 'log.txt').open('a')
    t0, acc = time.perf_counter(), np.zeros(5)
    for step, batch in enumerate(data):
        rgb8, alpha8, kind, tilt8, logo8 = batch[:4] + batch[-1:]
        if step >= args.steps:
            break
        f = min(1., (step + 1) / 200) * (.05 + .95 * .5 * (1 + math.cos(math.pi * step / args.steps)))
        for g, b in zip(opt.param_groups, base):
            g['lr'] = b * f
        rgb = rgb8.to(dev, non_blocking=True).float() / 255
        ink = alpha8.to(dev, non_blocking=True).float() / 255  # ink at every angle
        tilted = tilt8.to(dev, non_blocking=True).float() / 255  # the part of it that is not level
        mark = logo8.to(dev, non_blocking=True).float() / 255  # a logo: icon, its word and its plate
        level_ink = (ink - tilted).clamp_min(0)  # level text, a logo's word included
        alpha = level_ink * (F.max_pool2d(mark[:, None], 3, 1, 1)[:, 0] < .02)  # the text mask: level text outside logos
        if AXES and LOGO_SEP:  # text of a level line or a column; a logo is the logo network's alone
            column = batch[4].to(dev, non_blocking=True).float() / 255
            level_ink = (level_ink - column).clamp_min(0)
        elif AXES:  # protected: ink of a level line or a column, and a logo's whole mark
            column = batch[4].to(dev, non_blocking=True).float() / 255
            ink = torch.maximum(ink, mark)
            alpha = torch.maximum(level_ink, mark)
            level_ink = torch.maximum((level_ink - column).clamp_min(0), mark)  # the rows' part
        B, H, W, _ = rgb.shape
        raw, level, logo_raw, area = model.coarse.parts(to_band(rgb, 'area' if step % 2 else 'bilinear'))
        maps = model.coarse.gated(raw, level, area)
        marks = model.coarse.logo_maps(raw, logo_raw, area)
        lo_t = -F.adaptive_max_pool2d(-ink[:, None], (GH, GW))[:, 0]
        hi_t = F.adaptive_max_pool2d(ink[:, None], (GH, GW))[:, 0]
        # The region of level lines at 40x240: a line's cells and one more around; tilted text and all else are outside.
        on = F.max_pool2d(F.adaptive_max_pool2d(level_ink[:, None], (GH // 4, GW // 4)), (3, 7), 1, (1, 3))
        off = F.max_pool2d(F.adaptive_max_pool2d(tilted[:, None], (GH // 4, GW // 4)), (3, 5), 1, (1, 2))
        lev_t = (on > .3).float()
        if AXES:  # the columns' part: a column's cells and one more around, two along the column
            on_col = F.max_pool2d(F.adaptive_max_pool2d((column if LOGO_SEP else torch.maximum(column, mark))[:, None], (GH // 4, GW // 4)), (7, 3), 1, (3, 1))
            lev_t = torch.cat((lev_t, (on_col > .3).float()), 1)
        # MASK_DRAWN_ROLE=level: the strokes of a drawn background (kind 3) may be ink, but they are in no
        # text line; the ink maps are not asked about them, and the level-line region is asked harder.
        drawn = (kind.to(dev) == 3).float()[:, None, None] if drawn_role else torch.zeros((B, 1, 1), device=dev)
        free = 1 - drawn * (hi_t < .05).float()
        l_lev = (F.binary_cross_entropy_with_logits(level, lev_t, reduction='none') * (1 + 6 * lev_t + 3 * ((off > .3).float() * (1 - lev_t)) + 4 * drawn[:, None] * (1 - lev_t))).mean()
        # Cells that are all ink are few; doubting one is weighed up so that the middle of a stroke comes out solid.
        l_lo = (F.binary_cross_entropy_with_logits(raw[:, 0], lo_t, reduction='none') * (1 + 2 * (lo_t < .1) + 2 * (lo_t > .9)) * free).mean()
        l_hi = (F.binary_cross_entropy_with_logits(raw[:, 1], hi_t, reduction='none') * (1 + 2 * (hi_t > .5)) * free).mean()
        if pair:  # twins are asked at the same places
            ys, xs, weight = (torch.cat((v, v)) for v in sample_points(ink[:B // 2], args.points, radii(W)[-1]))
        else:
            ys, xs, weight = sample_points(ink, args.points, radii(W)[-1])
        lo, hi, s = model.points(rgb, maps, ys, xs)
        pred = lo + (hi - lo) * s.sigmoid()
        target = alpha.flatten(1).gather(1, ys * W + xs)
        l_nat = (weight * F.binary_cross_entropy(pred.clamp(1e-4, 1 - 1e-4), target, reduction='none')).sum() / weight.sum()
        # The logo: its ink per cell, the area where it is (its cells and one more around), and its edges per pixel.
        m_lo = -F.adaptive_max_pool2d(-mark[:, None], (GH, GW))[:, 0]
        m_hi = F.adaptive_max_pool2d(mark[:, None], (GH, GW))[:, 0]
        l_logo = (F.binary_cross_entropy_with_logits(logo_raw[:, 0], m_lo, reduction='none') * (1 + 2 * (m_lo < .1) + 2 * (m_lo > .9))).mean() \
            + (F.binary_cross_entropy_with_logits(logo_raw[:, 1], m_hi, reduction='none') * (1 + 2 * (m_hi > .5))).mean()
        area_t = (F.max_pool2d(F.adaptive_max_pool2d(mark[:, None], (GH // 4, GW // 4)), (3, 5), 1, (1, 2)) > .3).float()
        l_area = (F.binary_cross_entropy_with_logits(area, area_t, reduction='none') * (1 + 6 * area_t)).mean()
        ys2, xs2, w2 = sample_points(mark, args.points // 4, radii(W)[-1])
        lo2, hi2, samp2 = bounds_and_features(marks, ys2, xs2, H, W)
        pred2 = lo2 + (hi2 - lo2) * model.head_logo(head_inputs(rgb, ys2, xs2, samp2)).sigmoid()
        l_nat2 = (w2 * F.binary_cross_entropy(pred2.clamp(1e-4, 1 - 1e-4), mark.flatten(1).gather(1, ys2 * W + xs2), reduction='none')).sum() / w2.sum()
        if AXES and not LOGO_SEP:  # logos are protected through the region; the logo heads are not asked
            l_logo, l_area, l_nat2 = l_logo * 0, l_area * 0, l_nat2 * 0
        loss = l_nat + l_lo + l_hi + 2. * l_lev + l_logo + 2. * l_area + .5 * l_nat2
        if pair:  # the same caption on two pictures gets the same answer, where its two labels agree
            h = B // 2
            p = maps[:, :2].sigmoid()
            same = ((lo_t[:h] - lo_t[h:]).abs() < .1) & ((hi_t[:h] - hi_t[h:]).abs() < .1) & ((lev_t[:h] - lev_t[h:]).abs().amax(1) < .5).repeat_interleave(4, 1).repeat_interleave(4, 2)
            l_same = ((p[:h] - p[h:]).pow(2).sum(1) * same).sum() / same.sum().clamp_min(1)
            agree = (target[:h] - target[h:]).abs() < .1
            l_same = l_same + ((pred[:h] - pred[h:]).pow(2) * agree).sum() / agree.sum().clamp_min(1)
            loss = loss + 4. * l_same
        opt.zero_grad(set_to_none=True)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), 5.)
        opt.step()
        acc += [loss.item(), l_nat.item(), l_lo.item() + l_hi.item(), l_lev.item(), l_logo.item() + l_area.item() + l_nat2.item()]
        if (step + 1) % 100 == 0:
            line = f'{step + 1} loss {acc[0] / 100:.4f} native {acc[1] / 100:.4f} ink {acc[2] / 100:.4f} level {acc[3] / 100:.4f} logo {acc[4] / 100:.4f} {time.perf_counter() - t0:.0f}s'
            print(line, flush=True)
            log.write(line + '\n')
            log.flush()
            acc[:] = 0
        if (step + 1) % 1000 == 0 or step + 1 == args.steps:
            torch.save(dict(model=model.state_dict(), step=step + 1), args.run / f'step-{step + 1}.pt')


if __name__ == '__main__':
    main()
