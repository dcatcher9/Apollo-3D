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

from model import GH, GW, Mask, bounds_and_features, head_inputs, radii, to_band  # noqa: E402


def collate(items):
    # (picture, ink, kind, ink of no line, ink of a column, unit boxes, free ink, a logo's whole mark)
    return tuple(torch.tensor([i[k] for i in items]) if k == 2 else torch.from_numpy(np.stack([i[k] for i in items])) for k in range(len(items[0])))


# MASK_REAL=<frames dir> (round "real", owner 12-02 "用真实的"): every step also takes REAL_BATCH labelled real
# frames (real_data.py, training sources only). Only the region and the units are asked about them: their ink is not
# labelled. Ignored cells (255) are left out; positives weigh per box (real_data.REF), scaled to a mean of 1, and the
# real loss weighs REAL_W times the synthetic region's.
# The item's free map (full_synth.py, the three-label rule: flat tilted text laid on the picture and the like) is
# ignored: no protection target and no native or region loss there (its ink is still ink).
REAL = os.environ.get('MASK_REAL')
REAL_BATCH = 3
REAL_W = 1.
GATE_MARGIN = 2.  # the gate's "no" is asked down to a logit of -2, clear of the cut (owner 12-03)


def unit_masks(boxes, gh, gw):
    """boxes: B x UNIT_LIMIT x (x0, y0, x1, y1) as shares, -1 for none. Each unit's box (grown by a cell) and core
    (shrunk by a cell, a quarter of the box at most) at the region's grid: two B x UNIT_LIMIT x gh x gw bool tensors."""
    dev = boxes.device
    cy = ((torch.arange(gh, device=dev) + .5) / gh)[None, None, :, None]
    cx = ((torch.arange(gw, device=dev) + .5) / gw)[None, None, None, :]
    x0, y0, x1, y1 = (boxes[..., k][..., None, None] for k in range(4))
    valid = (boxes[..., 2] > boxes[..., 0])[..., None, None]
    ex, ey = 1. / gw, 1. / gh
    sx, sy = ((x1 - x0) * .25).clamp(max=ex), ((y1 - y0) * .25).clamp(max=ey)
    box = valid & (cx >= x0 - ex) & (cx <= x1 + ex) & (cy >= y0 - ey) & (cy <= y1 + ey)
    core = valid & (cx >= x0 + sx) & (cx <= x1 - sx) & (cy >= y0 + sy) & (cy <= y1 - sy)
    return box, core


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


class Shifted(torch.utils.data.Dataset):
    """The picture stream from item k on (train.py --offset)."""

    def __init__(self, data, k):
        self.data, self.k = data, k

    def __len__(self):
        return len(self.data) - self.k

    def __getitem__(self, i):
        return self.data[i + self.k]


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
    # --offset N: begin at the stream's item N (a multiple of --batch) and at another stream of real frames, so that a
    # run from a checkpoint does not replay the pictures its start already trained on: every run began at item 0, and
    # the whole lineage (h4, rcF27, lzc27, lu27) was seed 27 (12-03)
    ap.add_argument('--offset', type=int, default=0)
    args = ap.parse_args()
    assert args.offset % args.batch == 0, '--offset must be a multiple of --batch (a batch shares its picture size)'
    args.run.mkdir(parents=True, exist_ok=True)
    (args.run / 'args.json').write_text(json.dumps({k: str(v) for k, v in vars(args).items()}, indent=1))
    torch.manual_seed(args.seed)
    dev = torch.device('cuda')
    if os.environ.get('MASK_VRAM_GB'):  # keep the cache below the free memory, so nothing spills into shared memory
        torch.cuda.set_per_process_memory_fraction(
            min(1., float(os.environ['MASK_VRAM_GB']) * 2**30 / torch.cuda.get_device_properties(0).total_memory), 0)
    model = Mask().to(dev)
    if args.init:  # a checkpoint of this network (weights/ holds the packaged one); one without the unit head starts it
        model.load_state_dict(torch.load(args.init, map_location=dev, weights_only=True)['model'])
    back = list(model.coarse.backbone.parameters())
    rest = [p for n, p in model.named_parameters() if not n.startswith('coarse.backbone.')]
    opt = torch.optim.AdamW([dict(params=back, lr=args.blr), dict(params=rest, lr=args.lr)], weight_decay=.01)
    base = [args.blr, args.lr]
    from full_synth import Pictures  # the whole pictures' generator (it reads its sources when imported)
    data = DataLoader(Shifted(Pictures(args.batch, seed=args.seed), args.offset), batch_size=args.batch, shuffle=False, num_workers=args.workers, collate_fn=collate,
                      persistent_workers=args.workers > 0, prefetch_factor=3 if args.workers else None)
    real = None
    if REAL:
        from real_data import load as load_real
        real = load_real(REAL, 'train', dev)
        assert real['band'] is not None, f'no labelled training frames in {REAL}'
        print(f'real frames for training: {len(real["files"])}', flush=True)
        real_rng = torch.Generator().manual_seed(args.seed + 1000003 * args.offset)
    log = (args.run / 'log.txt').open('a')
    t0, acc = time.perf_counter(), np.zeros(5)
    unit_acc = real_acc = 0.
    for step, batch in enumerate(data):
        rgb8, alpha8, kind, tilt8, column8, boxes8, free8, logo8 = batch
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
        tfree = free8.to(dev, non_blocking=True).float() / 255  # the free map: no protection loss asks about it
        level_ink = (level_ink - tfree).clamp_min(0)
        alpha = level_ink * (F.max_pool2d(mark[:, None], 3, 1, 1)[:, 0] < .02)  # the text mask: level text outside logos
        # text of a level line or a column; a logo is the logo network's alone
        column = column8.to(dev, non_blocking=True).float() / 255
        level_ink = (level_ink - column).clamp_min(0)
        B, H, W, _ = rgb.shape
        raw, level, logo_raw, area = model.coarse.parts(to_band(rgb, 'area' if step % 2 else 'bilinear'))
        maps = model.coarse.gated(raw, level, area)
        marks = model.coarse.logo_maps(logo_raw, area)
        lo_t = -F.adaptive_max_pool2d(-ink[:, None], (GH, GW))[:, 0]
        hi_t = F.adaptive_max_pool2d(ink[:, None], (GH, GW))[:, 0]
        # The region of level lines at GH/4 x GW/4: a line's cells and one more around; tilted text and all else are
        # outside.
        on = F.max_pool2d(F.adaptive_max_pool2d(level_ink[:, None], (GH // 4, GW // 4)), (3, 7), 1, (1, 3))
        off = F.max_pool2d(F.adaptive_max_pool2d(tilted[:, None], (GH // 4, GW // 4)), (3, 5), 1, (1, 2))
        lev_t = (on > .3).float()
        # the region is not asked about free text's cells (and one more around), unless they are a line's
        lev_ok = 1 - (F.max_pool2d(F.adaptive_max_pool2d(tfree[:, None], (GH // 4, GW // 4)), (3, 5), 1, (1, 2))
                      > .3).float()
        # (apply_labels' LOGO, owner 12-03) a corner logo's mark is the logo branch's; the region is asked nothing
        # about its cells, letters of the mark included (the bank's marks were taught as region positive, the drawn
        # logos' icons as negative)
        mark_ok = (F.adaptive_max_pool2d(mark[:, None], (GH // 4, GW // 4)) <= .3).float()
        # the columns' part: a column's cells and one more around, two along the column
        on_col = F.max_pool2d(F.adaptive_max_pool2d(column[:, None], (GH // 4, GW // 4)), (7, 3), 1, (3, 1))
        lev_t = torch.cat((lev_t, (on_col > .3).float()), 1)
        # The strokes of a drawn background (kind 3) may be ink, but they are in no text line; the ink maps are not
        # asked about them, and the level-line region is asked harder.
        drawn = (kind.to(dev) == 3).float()[:, None, None]
        ink_w = 1 - drawn * (hi_t < .05).float()  # the ink maps' weight (not the free map)
        l_lev = (F.binary_cross_entropy_with_logits(level, lev_t, reduction='none')
                 * (1 + 6 * lev_t + 3 * ((off > .3).float() * (1 - lev_t)) + 4 * drawn[:, None] * (1 - lev_t))
                 * torch.maximum(lev_ok, lev_t) * mark_ok).mean()
        # Cells that are all ink are few; doubting one is weighed up so that the middle of a stroke comes out solid.
        l_lo = (F.binary_cross_entropy_with_logits(raw[:, 0], lo_t, reduction='none') * (1 + 2 * (lo_t < .1) + 2 * (lo_t > .9)) * ink_w).mean()
        l_hi = (F.binary_cross_entropy_with_logits(raw[:, 1], hi_t, reduction='none') * (1 + 2 * (hi_t > .5)) * ink_w).mean()
        ys, xs, weight = sample_points(ink, args.points, radii(W)[-1])
        lo, hi, s = model.points(rgb, maps, ys, xs)
        pred = lo + (hi - lo) * s.sigmoid()
        target = alpha.flatten(1).gather(1, ys * W + xs)
        # no native target on free text and its edge
        near = F.max_pool2d(tfree[:, None], 5, 1, 2)[:, 0] > .1
        weight = weight * (1 - near.float().flatten(1).gather(1, ys * W + xs))
        l_nat = (weight * F.binary_cross_entropy(pred.clamp(1e-4, 1 - 1e-4), target, reduction='none')).sum() / weight.sum()
        # The logo: its ink per cell, the area where it is (its cells and one more around), and its edges per pixel.
        m_lo = -F.adaptive_max_pool2d(-mark[:, None], (GH, GW))[:, 0]
        m_hi = F.adaptive_max_pool2d(mark[:, None], (GH, GW))[:, 0]
        # the corner logo is not asked about free text either (the host protects the greater of both)
        lw = ((F.adaptive_max_pool2d(tfree[:, None], (GH, GW))[:, 0] <= .1) | (m_hi > .1)).float()
        l_logo = (F.binary_cross_entropy_with_logits(logo_raw[:, 0], m_lo, reduction='none')
                  * (1 + 2 * (m_lo < .1) + 2 * (m_lo > .9)) * lw).mean() \
            + (F.binary_cross_entropy_with_logits(logo_raw[:, 1], m_hi, reduction='none')
               * (1 + 2 * (m_hi > .5)) * lw).mean()
        area_t = (F.max_pool2d(F.adaptive_max_pool2d(mark[:, None], (GH // 4, GW // 4)), (3, 5), 1, (1, 2)) > .3).float()
        area_ok = torch.maximum(lev_ok[:, :1], area_t)
        l_area = (F.binary_cross_entropy_with_logits(area, area_t, reduction='none') * (1 + 6 * area_t)
                  * area_ok).mean()
        ys2, xs2, w2 = sample_points(mark, args.points // 4, radii(W)[-1])
        lo2, hi2, samp2 = bounds_and_features(marks, ys2, xs2, H, W)
        pred2 = lo2 + (hi2 - lo2) * model.head_logo(head_inputs(rgb, ys2, xs2, samp2)).sigmoid()
        l_nat2 = (w2 * F.binary_cross_entropy(pred2.clamp(1e-4, 1 - 1e-4), mark.flatten(1).gather(1, ys2 * W + xs2), reduction='none')).sum() / w2.sum()
        loss = l_nat + l_lo + l_hi + 2. * l_lev + l_logo + 2. * l_area + .5 * l_nat2
        # The gate's "no" (owner 12-03): the text mask is gated by the greatest region logit of a 3x5 window
        # (Coarse.region), so a window of cells that are each a calm "no" cell by cell still opened the gate through
        # its one highest cell; drawings sat on the fence and two runs of the same seed disagreed there. Where no
        # cell of the widened target is a line or a column, the widened gate itself is asked "no" down to
        # -GATE_MARGIN (drawings five times), except where a cell of the window is free text or a corner mark.
        wd = model.coarse.widen
        pos_g = torch.maximum(F.max_pool2d(lev_t[:, :1], wd, 1, (wd[0] // 2, wd[1] // 2)),
                              F.max_pool2d(lev_t[:, 1:2], wd[::-1], 1, (wd[1] // 2, wd[0] // 2)))
        ok_g = -F.max_pool2d(-(torch.maximum(lev_ok, lev_t[:, :1]) * mark_ok), 5, 1, 2)
        l_gate = (F.softplus(model.coarse.region(level) + GATE_MARGIN) * (1 - pos_g) * ok_g * (1 + 4 * drawn[:, None])).mean()
        loss = loss + 2. * l_gate
        # the overlay units: each box filled (grown by a cell) and its core (shrunk by a cell, a quarter at most)
        boxes = boxes8.to(dev, non_blocking=True).float()  # B x UNIT_LIMIT x (x0, y0, x1, y1), shares; -1 none
        u = model.coarse.last_units
        box, core = unit_masks(boxes, *u.shape[-2:])
        unit_t = torch.stack((box.any(1), core.any(1)), 1).float()
        l_unit = F.binary_cross_entropy_with_logits(u, unit_t, reduction='none') * (1 + 4 * unit_t)
        # free text's cells (and one more around) are not asked, unless they are in a unit
        uf = F.max_pool2d(F.adaptive_max_pool2d(tfree[:, None], u.shape[-2:]), 3, 1, 1) > .3
        l_unit = l_unit * torch.maximum((~uf).float(), unit_t[:, :1])
        l_unit = l_unit.mean()
        loss = loss + 2. * l_unit
        l_real = loss.new_zeros(())
        if real is not None:  # after the synthetic unit loss: parts() replaces last_units
            pick = torch.randint(len(real['files']), (REAL_BATCH,), generator=real_rng)
            r_band = real['band'][pick].to(dev, non_blocking=True).float() / 255
            r_lab = real['lab'][pick].to(dev, non_blocking=True)
            r_w = real['w'][pick].to(dev, non_blocking=True).float()[:, None]
            r_units = real['units'][pick].to(dev, non_blocking=True)
            _, r_level, _, _ = model.coarse.parts(r_band)
            r_row, r_col = (r_lab == 1).float()[:, None], (r_lab == 2).float()[:, None]
            t_row, w_row = F.max_pool2d(r_row, (3, 7), 1, (1, 3)), F.max_pool2d(r_w * r_row, (3, 7), 1, (1, 3))
            t_col, w_col = F.max_pool2d(r_col, (7, 3), 1, (3, 1)), F.max_pool2d(r_w * r_col, (7, 3), 1, (3, 1))
            r_t, r_pw = torch.cat((t_row, t_col), 1), torch.cat((w_row, w_col), 1)
            r_pw = r_pw * (r_t.sum() / (r_t * r_pw).sum().clamp_min(1e-6))
            # the region is not asked about ignored cells (255) nor corner logos (3: the logo branch's, apply_labels)
            r_valid = ((r_lab < 3)[:, None] | (r_t > 0)).float()
            per = F.binary_cross_entropy_with_logits(r_level, r_t, reduction='none') * (1 + 6 * r_t * r_pw) * r_valid
            l_real = per.sum() / r_valid.sum().clamp_min(1)
            u = model.coarse.last_units
            box, core = unit_masks(r_units, *u.shape[-2:])
            ut = torch.stack((box.any(1), core.any(1)), 1).float()
            # a positive cell in no unit box (a box past real_data.UNIT_LIMIT) is not asked either
            lone = ((r_lab == 1) | (r_lab == 2))[:, None] & (ut[:, :1] == 0)
            u_valid = (((r_lab != 255)[:, None] & ~lone) | (ut > 0)).float()
            l_u = F.binary_cross_entropy_with_logits(u, ut, reduction='none') * (1 + 4 * ut) * u_valid
            l_real = l_real + l_u.sum() / u_valid.sum().clamp_min(1)
            loss = loss + REAL_W * 2. * l_real
        opt.zero_grad(set_to_none=True)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), 5.)
        opt.step()
        acc += [loss.item(), l_nat.item(), l_lo.item() + l_hi.item(), l_lev.item(), l_logo.item() + l_area.item() + l_nat2.item()]
        unit_acc += l_unit.item()
        real_acc += l_real.item()
        if (step + 1) % 100 == 0:
            line = f'{step + 1} loss {acc[0] / 100:.4f} native {acc[1] / 100:.4f} ink {acc[2] / 100:.4f} level {acc[3] / 100:.4f} logo {acc[4] / 100:.4f} {time.perf_counter() - t0:.0f}s'
            line += f' unit {unit_acc / 100:.4f}'
            unit_acc = 0.
            if real is not None:
                line += f' real {real_acc / 100:.4f}'
                real_acc = 0.
            line += f' peak {torch.cuda.max_memory_allocated() / 2**30:.1f}G'
            print(line, flush=True)
            log.write(line + '\n')
            log.flush()
            acc[:] = 0
        if (step + 1) % 500 == 0 or step + 1 == args.steps:
            torch.save(dict(model=model.state_dict(), step=step + 1), args.run / f'step-{step + 1}.pt')
            if os.environ.get('MASK_TRACK'):
                # tracking (MASK_TRACK = a script taking <checkpoint>): scored now, training paused, one GPU job
                import subprocess
                torch.cuda.empty_cache()
                subprocess.run([sys.executable, '-I', os.environ['MASK_TRACK'], str(args.run / f'step-{step + 1}.pt')])


if __name__ == '__main__':
    main()
