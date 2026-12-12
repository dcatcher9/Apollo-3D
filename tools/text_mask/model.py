"""One text mask model: coarse ink maps from the whole picture, and a bounded per-pixel head.

Coarse part: PP-OCRv6 small (stem and fused neck) on the picture area-scaled to 960x544, enlarged back
to 960x544 with the early features and the picture.  It gives, per cell, "all of this cell is ink"
(lo), "some of this cell is ink" (hi) and a few features.

Native part: for a native pixel p, L = the least lo and Hh = the greatest hi of the four cells
around p.  The opacity is L + (Hh - L) * s, where s comes from a small network that reads the
pixel, its neighbours at four distances and the coarse features at p.  So the middle of a wide
stroke (L = 1) and open background (Hh = 0) are decided by the part that sees whole strokes,
and the small network decides only next to an edge, where it can see the edge.

The tasks share the backbone and the neck only. The text ink is confined to a region of two parts, level
lines (rows) and vertical columns, each from its own layers. A logo is not text ink: the text mask is taken
out of logo areas, and a logo is protected by the logo network (its own decoder, ink, area and edge head) in
the picture's corners (LOGO_ZONE); the protection is the greater of the two masks. A head on the neck marks
the overlay units' boxes (owner 12-02: the model gives the boxes).
"""
import operator

import numpy as np
import onnx
import torch
from onnx import helper, numpy_helper
from torch import fx, nn
from torch.nn import functional as F

from paths import BACKBONE

STEM, NECK = 'p2o.pd_op.relu.0.0', 'Concat.3'
# The network's input: the whole picture at 960x544, the horizontal scale of the bottom band it began as (a
# multiple of 32).
GW, GH = 960, 544
# Where a logo may be protected: the picture's corners, the outer share of its width and of its height on each
# side. A compact shape elsewhere is a drawing or a graphic of the scene.
LOGO_ZONE = .28
# The least size of a logo's area, in cells of the area map (owner 12-02: a logo has a least size): at inference
# (Mask.predict, export.py) the logo area is opened by a square of this many cells, so a region narrower than that
# (a quarter of the network's input a cell) is not a logo. Odd: an even square would grow the area map by a cell.
# Training asks about the area unopened.
LOGO_OPEN = 7
FEATS = 6


# Every training and scoring run caps PyTorch at the card's memory free when it starts, less GPU_SPARE bytes (owner
# 12-04: needed for all runs), so a run's own use stays bounded. On Windows the free memory read is this process's
# budget: other programs' memory does not lower it, so the cap does not detect a crowded card (12-04: a process
# holding 2 GB cost 15%; p1-audit5's 15x slowdown came with the desktop's GPU programs running and went when they
# were closed). TEXT_MASK_GPU_SHARE, a share of the whole card, overrides it.
GPU_SPARE = 300 * 2 ** 20


def cap_gpu(device=0):
    """Caps this process's PyTorch memory on the device (see GPU_SPARE) and returns the cap in bytes."""
    import os
    # The allocator requires an explicit ordinal even when mem_get_info accepts "cuda".
    if isinstance(device, torch.device) and device.type == 'cuda' and device.index is None:
        device = torch.cuda.current_device()
    free, total = torch.cuda.mem_get_info(device)
    share = os.environ.get('TEXT_MASK_GPU_SHARE')
    share = float(share) if share else max(.05, (free - GPU_SPARE) / total)
    torch.cuda.set_per_process_memory_fraction(min(1., share), device)
    print(f'GPU cap {share * total / 2 ** 30:.2f} GiB of {total / 2 ** 30:.2f} '
          f'({free / 2 ** 30:.2f} free at start)', flush=True)
    return share * total


def build_backbone(path=BACKBONE):
    """The detector's convolutions as a trainable module; returns (stem 24 @ GH/2 x GW/2, neck 96 @ GH/4 x GW/4)."""
    g = onnx.load(path)
    ws = {q.name: numpy_helper.to_array(q).copy() for q in g.graph.initializer}
    graph, module, vals, consts = fx.Graph(), nn.Module(), {}, {}
    vals['x'] = graph.placeholder('x')

    def call(op, inputs, **kw):
        return graph.call_function(op, tuple(inputs), kw)

    def tensor(name):
        if name not in vals:
            key = 'c' + str(len(consts))
            consts[name] = key
            module.register_buffer(key, torch.from_numpy(ws[name]).float())
            vals[name] = graph.get_attr(key)
        return vals[name]

    nodes, i = list(g.graph.node), 0
    while i < len(nodes):
        n = nodes[i]
        typ = n.op_type
        at = {q.name: helper.get_attribute_value(q) for q in n.attribute}
        v = tensor(n.input[0])
        if typ == 'Cast':
            z = v
        elif typ == 'Conv':
            a = ws[n.input[1]]
            stride, groups, pad, dil = tuple(at['strides']), at.get('group', 1), at.get('pads', [0] * 4), tuple(at['dilations'])
            if at.get('auto_pad') == b'SAME_UPPER':
                assert stride == (1, 1) and a.shape[2:] == (2, 2)
                v = call(F.pad, [v, (0, 1, 0, 1)])
            else:
                assert pad[:2] == pad[2:]
            c = nn.Conv2d(a.shape[1] * groups, a.shape[0], a.shape[2:], stride, pad[:2], dil, groups, len(n.input) > 2)
            c.weight.data.copy_(torch.from_numpy(a))
            if c.bias is not None:
                c.bias.data.copy_(torch.from_numpy(ws[n.input[2]]))
            module.add_module('conv' + str(i), c)
            z = graph.call_module('conv' + str(i), (v,))
        elif typ == 'Div' and [t.op_type for t in nodes[i:i + 5]] == ['Div', 'Erf', 'Add', 'Mul', 'Mul']:
            z = call(F.gelu, [v])
            i += 4
            n = nodes[i]
        elif typ == 'MaxPool':
            assert at['auto_pad'] == b'SAME_UPPER'
            z = call(F.max_pool2d, [call(F.pad, [v, (0, 1, 0, 1)], value=float('-inf')), tuple(at['kernel_shape']), tuple(at['strides'])])
        elif typ == 'Relu':
            z = call(F.relu, [v])
        elif typ == 'HardSigmoid':
            z = call(torch.clamp, [call(operator.add, [call(operator.mul, [v, float(at['alpha'])]), float(at['beta'])]), 0., 1.])
        elif typ in ('Add', 'Mul'):
            z = call({'Add': operator.add, 'Mul': operator.mul}[typ], [v, tensor(n.input[1])])
        elif typ in ('GlobalAveragePool', 'ReduceMean'):
            z = call(torch.mean, [v], dim=(2, 3), keepdim=True)
        elif typ == 'Resize':
            z = call(F.interpolate, [v], scale_factor=float(ws[n.input[2]][2]), mode='nearest')
        elif typ == 'Concat':
            z = call(torch.cat, [[tensor(k) for k in n.input], at['axis']])
        else:
            raise ValueError((typ, n.name))
        vals[n.output[0]] = z
        i += 1
    graph.output((vals[STEM], vals[NECK]))
    graph.lint()
    return fx.GraphModule(module, graph)


def log_sig(x):
    """log(sigmoid(x)) in the form that stays finite when exported and run in half precision."""
    return -F.softplus(-x)


def block(cin, cout):
    return nn.Sequential(nn.Conv2d(cin, cout, 3, padding=1), nn.ReLU(inplace=True))


class RowCol(nn.Module):
    """The row region and the column region, each from its own layers."""

    def __init__(self, ch):
        super().__init__()
        self.row = nn.Sequential(block(48, ch), nn.Conv2d(ch, 1, 1))
        self.col = nn.Sequential(block(48, ch), block(ch, ch), nn.Conv2d(ch, 1, 1))
        with torch.no_grad():
            self.row[1].bias[0] = 2.
            self.col[2].bias[0] = -4.  # columns begin absent

    def forward(self, n):
        return torch.cat((self.row(n), self.col(n)), 1)


class Coarse(nn.Module):
    def __init__(self):
        super().__init__()
        self.backbone = build_backbone()
        self.neck = nn.Sequential(nn.Conv2d(96, 48, 1), nn.ReLU(inplace=True))
        self.mid = nn.Sequential(block(48 + 24, 40), block(40, 32))
        self.fine = nn.Sequential(block(32 + 3, 24), block(24, 24))
        self.out = nn.Conv2d(24, 2 + FEATS, 1)
        # The region of level lines and vertical columns of text, at the neck's grid (GH/4 x GW/4): one smooth
        # patch per line or column.
        self.level = RowCol(32)
        # A logo, from its own decoder: its ink (icon, word and plate) and its own features at GHxGW, whose edge head
        # reads them, and the area where a logo is at the neck's grid.
        self.logo_mid = nn.Sequential(block(48 + 24, 40), block(40, 32))
        self.logo_fine = nn.Sequential(block(32 + 3, 24), block(24, 24))
        self.logo_out = nn.Conv2d(24, 2 + FEATS, 1)
        self.logo_area = nn.Sequential(block(48, 32), nn.Conv2d(32, 1, 1))
        # The overlay units (owner 12-02: the model gives the boxes): at the region's grid, each overlay unit's box (a
        # subtitle line or two, a title, a character card, a corner mark, a channel name, a notice, a column), filled,
        # and the box's core (the box less one cell around), so that units that touch stay apart. The host groups the
        # protected pixels by these boxes, one plane a unit.
        self.unit = nn.Sequential(block(48, 32), nn.Conv2d(32, 2, 1))
        self.last_units = None
        with torch.no_grad():
            self.out.bias[0] = -3.
            self.out.bias[1] = -2.
            self.logo_out.bias[0] = -3.
            self.logo_out.bias[1] = -2.
            self.logo_area[1].bias[0] = -3.
            self.unit[1].bias.fill_(-3.)

    def forward(self, band):
        """band: Bx3xGHxGW RGB in 0..1.  Returns Bx(2+FEATS)xGHxGW: gated lo logit, hi logit, features."""
        raw, level, _, area = self.parts(band)
        return self.gated(raw, level, area)

    def parts(self, band):
        """Text ink at every angle (lo, hi, features at GHxGW), the row and column region logits at GH/4 x GW/4,
        a logo's ink (lo, hi and its features at GHxGW) and the logo area logit at GH/4 x GW/4. Keeps the units'
        box and core logits in last_units."""
        mean = band.new_tensor([.485, .456, .406])[None, :, None, None]
        std = band.new_tensor([.229, .224, .225])[None, :, None, None]
        stem, neck = self.backbone(((band[:, [2, 1, 0]] - mean) / std))
        n = self.neck(neck)
        up = F.interpolate(n, scale_factor=2., mode='bilinear', align_corners=False)
        x = self.mid(torch.cat((up, stem), 1))
        x = F.interpolate(x, scale_factor=2., mode='bilinear', align_corners=False)
        f = self.fine(torch.cat((x, 2 * band - 1), 1))
        raw = self.out(f)
        self.last_units = self.unit(n)  # box and core logits, read by units()
        # the logo's own decoder from the shared neck and stem
        y = self.logo_mid(torch.cat((up, stem), 1))
        y = F.interpolate(y, scale_factor=2., mode='bilinear', align_corners=False)
        g = self.logo_fine(torch.cat((y, 2 * band - 1), 1))
        return raw, self.level(n), self.logo_out(g), self.logo_area(n)

    widen = (3, 5)  # the region reaches one cell further up and down and two along the line, so a line's first letters stay in

    @staticmethod
    def _product(log_p):
        """The logit of a probability given by its logarithm, kept finite."""
        return (log_p - torch.log1p(-log_p.exp().clamp(max=1 - 1e-6))).clamp(-30., 30.)

    def region(self, level):
        """The region logit at GH/4 x GW/4: the greater of the row part (widened along the row) and the column
        part (widened along the column)."""
        row = F.max_pool2d(level[:, :1], self.widen, 1, (self.widen[0] // 2, self.widen[1] // 2))
        col = F.max_pool2d(level[:, 1:2], self.widen[::-1], 1, (self.widen[1] // 2, self.widen[0] // 2))
        return torch.maximum(row, col)

    @staticmethod
    def corners(logit):
        """A logo logit kept only in the picture's corners (LOGO_ZONE), elsewhere -20."""
        h, w = logit.shape[-2:]
        y = (torch.arange(h, device=logit.device, dtype=logit.dtype) + .5) / h
        x = (torch.arange(w, device=logit.device, dtype=logit.dtype) + .5) / w
        ny = (y < LOGO_ZONE) | (y > 1 - LOGO_ZONE)
        nx = (x < LOGO_ZONE) | (x > 1 - LOGO_ZONE)
        return torch.where((ny[:, None] & nx[None, :])[None, None], logit, logit.new_tensor(-20.))

    def gated(self, raw, level, area):
        """Text: lo and hi become 'ink, in a level line or a vertical column, and not inside a logo' (the product
        of the probabilities). The logo area here is the unopened, whole-picture one, at inference too: gating by the
        corner area alone (12-03 review) did not mend live6's torn channel name and let 230 px more false text
        through (lu27, r6a27), as the area away from the corners also takes text out."""
        g = F.interpolate(self.region(level), scale_factor=4., mode='bilinear', align_corners=False)
        log_p = log_sig(raw[:, :2]) + log_sig(g)
        log_p = log_p + log_sig(-F.interpolate(area, scale_factor=4., mode='bilinear', align_corners=False))
        return torch.cat((self._product(log_p), raw[:, 2:]), 1)

    def logo_zone(self, area):
        """The logo area logit as inference protects it: opened by a LOGO_OPEN-cell square (a logo's least size)
        and kept only in the picture's corners (LOGO_ZONE)."""
        p = LOGO_OPEN // 2
        return self.corners(F.max_pool2d(-F.max_pool2d(-area, LOGO_OPEN, 1, p), LOGO_OPEN, 1, p))

    def line_region(self, level):
        """The probability, at GHxGW, that a cell lies in a level line or a vertical column of text: the region
        the text mask is confined to, as one plane. The host's line finding reads it."""
        g = F.interpolate(self.region(level), scale_factor=4., mode='bilinear', align_corners=False)
        return log_sig(g).exp()

    def logo_maps(self, logo_raw, area, inference=False):
        """Logo: lo and hi become 'a logo's ink, where a logo is', with the logo decoder's own features. With
        inference, the logo area is first opened by a LOGO_OPEN-cell square (a logo's least size) and kept only in
        the picture's corners (LOGO_ZONE); training asks about the whole picture, unopened."""
        r = F.interpolate(self.logo_zone(area) if inference else area, scale_factor=4., mode='bilinear', align_corners=False)
        return torch.cat((self._product(log_sig(logo_raw[:, :2]) + log_sig(r)), logo_raw[:, 2:]), 1)


def radii(width, gw=GW):
    u = width / gw  # native pixels to a cell of the coarse map
    return [1, 2, max(3, round(u) + 1), max(4, round(1.5 * u) + 1)]


NIN = 3 + 16 * 3 + 2 + FEATS


class Head(nn.Module):
    def __init__(self):
        super().__init__()
        self.net = nn.Sequential(nn.Linear(NIN, 48), nn.ReLU(inplace=True), nn.Linear(48, 24), nn.ReLU(inplace=True), nn.Linear(24, 1))

    def forward(self, x):
        return self.net(x).squeeze(-1)


def bounds_and_features(maps, ys, xs, H, W):
    """maps: Bx(2+F)xGHxGW; ys, xs: BxN native pixel coordinates.  Returns L, Hh (BxN) and sampled maps (BxNx(2+F))."""
    GH, GW = maps.shape[-2:]  # GHxGW as trained; a larger input gives a larger map
    gx = (xs.float() + .5) * (GW / W) - .5
    gy = (ys.float() + .5) * (GH / H) - .5
    return grid_bounds(maps, gy, gx)


def grid_bounds(maps, gy, gx):
    """Sample the four clamped grid neighbours for both native and precomputed coordinates."""
    B, C, GH, GW = maps.shape
    x0, y0 = gx.floor().long(), gy.floor().long()
    fx_, fy_ = (gx - x0).unsqueeze(1), (gy - y0).unsqueeze(1)
    flat = maps.flatten(2)

    def at(yy, xx):
        idx = (yy.clamp(0, GH - 1) * GW + xx.clamp(0, GW - 1)).unsqueeze(1).expand(B, C, -1)
        return flat.gather(2, idx)
    a, b, c, d = at(y0, x0), at(y0, x0 + 1), at(y0 + 1, x0), at(y0 + 1, x0 + 1)
    lo = torch.minimum(torch.minimum(a[:, 0], b[:, 0]), torch.minimum(c[:, 0], d[:, 0])).sigmoid()
    hi = torch.maximum(torch.maximum(a[:, 1], b[:, 1]), torch.maximum(c[:, 1], d[:, 1])).sigmoid()
    hi = torch.maximum(hi, lo)
    samp = (a * (1 - fx_) + b * fx_) * (1 - fy_) + (c * (1 - fx_) + d * fx_) * fy_
    return lo, hi, samp.transpose(1, 2)


def head_inputs(rgb, ys, xs, samp, gw=GW):
    """rgb: BxHxWx3 float 0..1; returns BxNxNIN."""
    B, H, W, _ = rgb.shape
    flat = rgb.reshape(B, H * W, 3)

    def px(yy, xx):
        idx = (yy.clamp(0, H - 1) * W + xx.clamp(0, W - 1)).unsqueeze(-1).expand(-1, -1, 3)
        return flat.gather(1, idx)
    c = px(ys, xs)
    parts = [c]
    for r in radii(W, gw):
        for dy, dx in ((0, -r), (0, r), (-r, 0), (r, 0)):
            parts.append(px(ys + dy, xs + dx) - c)
    coarse = torch.cat((samp[..., :2].clamp(-8, 8) / 4, samp[..., 2:]), -1)
    return torch.cat(parts + [coarse], -1)


def to_band(rgb, mode='area', size=(GH, GW)):
    """rgb: BxHxWx3 float 0..1 -> Bx3xGHxGW (or another size)."""
    x = rgb.permute(0, 3, 1, 2)
    if mode == 'area':
        return F.interpolate(x, size, mode='area')
    return F.interpolate(x, size, mode='bilinear', align_corners=False, antialias=True)


class Mask(nn.Module):
    def __init__(self):
        super().__init__()
        self.coarse = Coarse()
        self.head = Head()
        self.head_logo = Head()

    def load_state_dict(self, state, strict=True):
        """A checkpoint from before the unit head (rcF27, h4) loads too: the head keeps its first values."""
        if not strict or any(k.startswith('coarse.unit.') for k in state):
            return super().load_state_dict(state, strict=strict)
        res = super().load_state_dict(state, strict=False)
        bad = [k for k in res.missing_keys if not k.startswith('coarse.unit.')] + list(res.unexpected_keys)
        if bad:
            raise RuntimeError(f'checkpoint does not fit this model: {bad[:8]}')
        return res

    @torch.no_grad()
    def units(self, rgb_u8, mode='area'):
        """rgb_u8 HxWx3 uint8 tensor on the device -> the overlay units' box and core probabilities at the region's
        grid (2 x GH/4 x GW/4, numpy float32)."""
        rgb = (rgb_u8.float() / 255)[None]
        self.coarse.parts(to_band(rgb, mode, (GH, GW)))
        return torch.sigmoid(self.coarse.last_units)[0].float().cpu().numpy()

    def points(self, rgb, maps, ys, xs):
        B, H, W, _ = rgb.shape
        lo, hi, samp = bounds_and_features(maps, ys, xs, H, W)
        s = self.head(head_inputs(rgb, ys, xs, samp))
        return lo, hi, s

    @torch.no_grad()
    def predict(self, rgb_u8, mode='area', chunk=1 << 20, skip=.1, logo=False, scale=1):
        """rgb_u8: HxWx3 uint8 tensor on the device -> opacity HxW uint8 (numpy), and the share of pixels the head ran on.
        The protection: the greater of the text mask and the logo mask of the corners. logo='text': the text mask
        alone; logo=True or 'corners': the logo mask alone."""
        if not logo:
            text, ran = self.predict(rgb_u8, mode, chunk, skip, scale=scale, logo='text')
            return np.maximum(text, self.predict(rgb_u8, mode, chunk, skip, scale=scale, logo='corners')[0]), ran
        H, W, _ = rgb_u8.shape
        rgb = (rgb_u8.float() / 255)[None]
        size = (GH * scale, GW * scale)  # scale 2 is a trial with the input at twice the size
        logo = logo in (True, 'corners')  # 'text': the text mask alone
        if logo:
            raw, _, logo_raw, area = self.coarse.parts(to_band(rgb, mode, size))
            maps = self.coarse.logo_maps(logo_raw, area, inference=True).float()
        else:
            maps = self.coarse(to_band(rgb, mode, size)).float()
        head = self.head_logo if logo else self.head
        out = torch.empty(H * W, device=rgb.device)
        ran = 0
        for start in range(0, H * W, chunk):
            idx = torch.arange(start, min(H * W, start + chunk), device=rgb.device)
            ys, xs = (idx // W)[None], (idx % W)[None]
            lo, hi, samp = bounds_and_features(maps, ys, xs, H, W)
            need = ((hi[0] - lo[0]) > (.5 / 255)) & (hi[0] >= skip)
            a = torch.where(hi[0] >= skip, lo[0], torch.zeros_like(lo[0]))
            if need.any():
                s = head(head_inputs(rgb, ys[:, need], xs[:, need], samp[:, need], size[1])).sigmoid()[0]
                a[need] = lo[0, need] + (hi[0, need] - lo[0, need]) * s
                ran += int(need.sum())
            out[idx] = a
        return (out.reshape(H, W) * 255).round().clamp(0, 255).byte().cpu().numpy(), ran / (H * W)


if __name__ == '__main__':
    m = Mask()
    print('backbone', sum(p.numel() for p in m.coarse.backbone.parameters()), 'decoder', sum(p.numel() for n, p in m.coarse.named_parameters() if not n.startswith('backbone')), 'head', sum(p.numel() for p in m.head.parameters()), 'head inputs', NIN)
    x = torch.rand(1, 3, GH, GW)
    print(m.coarse(x).shape, radii(1280), radii(1920), radii(3840))
