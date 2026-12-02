"""One subtitle mask model: a coarse ink map from the whole band, and a bounded per-pixel head.

Coarse part: PP-OCRv6 small (stem and fused neck) on the band at 960x160, enlarged back to
960x160 with the early features and the picture.  It gives, per cell, "all of this cell is ink"
(lo), "some of this cell is ink" (hi) and a few features.

Native part: for a native pixel p, L = the least lo and Hh = the greatest hi of the four cells
around p.  The opacity is L + (Hh - L) * s, where s comes from a small network that reads the
pixel, its neighbours at four distances and the coarse features at p.  So the middle of a wide
stroke (L = 1) and open background (Hh = 0) are decided by the part that sees whole strokes,
and the small network decides only next to an edge, where it can see the edge.
"""
import operator
import os

import numpy as np
import onnx
import torch
from onnx import helper, numpy_helper
from torch import fx, nn
from torch.nn import functional as F

from paths import BACKBONE

STEM, NECK = 'p2o.pd_op.relu.0.0', 'Concat.3'
# The network's input: 960x160 for the bottom band; MASK_GH=544 reads the whole picture at the same
# horizontal scale (a trial). A multiple of 32 either way.
GW, GH = 960, int(os.environ.get('MASK_GH', '160'))
assert GH % 32 == 0, GH
# MASK_AXES=1 (a trial): the region the protected pixels are confined to has two parts, level lines
# (rows) and vertical columns, and logos are protected too, so no logo area is taken out of it.
AXES = os.environ.get('MASK_AXES') == '1'
# Where a logo may be protected (MASK_LOGO_SEP): the picture's corners, the outer share of its width
# and of its height on each side. A compact shape elsewhere is a drawing or a graphic of the scene.
LOGO_ZONE = float(os.environ.get('MASK_LOGO_ZONE', '1'))
# MASK_LOGO_SEP=1 (a trial, with MASK_AXES=1 or without MASK_AXES): logos are not text ink. The text
# mask is taken out of logo areas as before the axes, and a logo is protected by the logo network
# (its own ink, area and edge head), in the corners MASK_LOGO_ZONE gives; the protection is the
# greater of the two masks.
LOGO_SEP = os.environ.get('MASK_LOGO_SEP') == '1'
FEATS = 6


def build_backbone(path=BACKBONE):
    """The detector's convolutions as a trainable module; returns (stem 24@80x480, neck 96@40x240)."""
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


# MASK_BRANCH=1 (a trial, with MASK_AXES=1 and MASK_LOGO_SEP=1): the tasks share the backbone and the
# neck only. The column region has its own layers apart from the row region's, and the logo has its
# own decoder (mid and fine layers) whose features its edge head reads, apart from the text decoder.
BRANCH = os.environ.get('MASK_BRANCH') == '1'


class RowCol(nn.Module):
    """MASK_BRANCH: the row region (as before) and the column region, each from its own layers."""

    def __init__(self, ch):
        super().__init__()
        self.row = nn.Sequential(block(48, ch), nn.Conv2d(ch, 1, 1))
        self.col = nn.Sequential(block(48, ch), block(ch, ch), nn.Conv2d(ch, 1, 1))
        with torch.no_grad():
            self.row[1].bias[0] = 2.
            self.col[2].bias[0] = -4.  # columns begin absent

    def forward(self, n):
        return torch.cat((self.row(n), self.col(n)), 1)


def widths(slim):
    """Channel counts of the parts added to the detector: as first built, or slimmed."""
    return dict(mid=(28, 24), fine=(12, 12), region=16, head=(32, 16)) if slim else dict(mid=(40, 32), fine=(24, 24), region=32, head=(48, 24))


class Coarse(nn.Module):
    def __init__(self, slim=False):
        super().__init__()
        w = widths(slim)
        self.backbone = build_backbone()
        self.neck = nn.Sequential(nn.Conv2d(96, 48, 1), nn.ReLU(inplace=True))
        self.mid = nn.Sequential(block(48 + 24, w['mid'][0]), block(w['mid'][0], w['mid'][1]))
        self.fine = nn.Sequential(block(w['mid'][1] + 3, w['fine'][0]), block(w['fine'][0], w['fine'][1]))
        self.out = nn.Conv2d(w['fine'][1], 2 + FEATS, 1)
        # The region of level lines of text, at the neck's size (40x240): one smooth patch per line.
        assert not BRANCH or (AXES and LOGO_SEP), 'MASK_BRANCH needs MASK_AXES=1 MASK_LOGO_SEP=1'
        if BRANCH:
            self.level = RowCol(w['region'])
        else:
            self.level = nn.Sequential(block(48, w['region']), nn.Conv2d(w['region'], 2 if AXES else 1, 1))
        last = None if BRANCH else self.level[1]
        self.gate = True  # False for checkpoints from before the region existed
        # A logo: its ink (icon, word and plate) at 160x960 and the area where a logo is at 40x240.
        # With MASK_BRANCH from its own decoder, with its own features for its edge head.
        if BRANCH:
            self.logo_mid = nn.Sequential(block(48 + 24, w['mid'][0]), block(w['mid'][0], w['mid'][1]))
            self.logo_fine = nn.Sequential(block(w['mid'][1] + 3, w['fine'][0]), block(w['fine'][0], w['fine'][1]))
        self.logo_out = nn.Conv2d(w['fine'][1], 2 + FEATS if BRANCH else 2, 1)
        self.logo_area = nn.Sequential(block(48, w['region']), nn.Conv2d(w['region'], 1, 1))
        self.logo = True  # False for checkpoints from before logos
        with torch.no_grad():
            self.out.bias[0] = -3.
            self.out.bias[1] = -2.
            if last is not None:
                last.bias[0] = 2.
                if AXES:
                    last.bias[1:] = -4.  # columns begin absent
            self.logo_out.bias[0] = -3.
            self.logo_out.bias[1] = -2.
            self.logo_area[1].bias[0] = -3.

    def forward(self, band):
        """band: Bx3x160x960 RGB in 0..1.  Returns Bx(2+FEATS)x160x960: lo logit, hi logit, features."""
        raw, level, _, area = self.parts(band)
        return self.gated(raw, level, area if self.logo else None) if self.gate else raw

    def parts(self, band):
        """Text ink at every angle (lo, hi, features at 160x960), the level-line region logit at 40x240,
        a logo's ink (lo, hi at 160x960) and the logo area logit at 40x240."""
        mean = band.new_tensor([.485, .456, .406])[None, :, None, None]
        std = band.new_tensor([.229, .224, .225])[None, :, None, None]
        stem, neck = self.backbone(((band[:, [2, 1, 0]] - mean) / std))
        n = self.neck(neck)
        up = F.interpolate(n, scale_factor=2., mode='bilinear', align_corners=False)
        x = self.mid(torch.cat((up, stem), 1))
        x = F.interpolate(x, scale_factor=2., mode='bilinear', align_corners=False)
        f = self.fine(torch.cat((x, 2 * band - 1), 1))
        if BRANCH:  # the logo's own decoder from the shared neck and stem
            y = self.logo_mid(torch.cat((up, stem), 1))
            y = F.interpolate(y, scale_factor=2., mode='bilinear', align_corners=False)
            g = self.logo_fine(torch.cat((y, 2 * band - 1), 1))
            return self.out(f), self.level(n), self.logo_out(g), self.logo_area(n)
        return self.out(f), self.level(n), self.logo_out(f), self.logo_area(n)

    widen = (3, 5)  # the region reaches one cell further up and down and two along the line, so a line's first letters stay in

    @staticmethod
    def _product(log_p):
        """The logit of a probability given by its logarithm, kept finite."""
        return (log_p - torch.log1p(-log_p.exp().clamp(max=1 - 1e-6))).clamp(-30., 30.)

    def region(self, level):
        """The region logit at 40x240, widened along its lines: with AXES, the greater of the row part
        (widened along the row) and the column part (widened along the column)."""
        if AXES:
            row = F.max_pool2d(level[:, :1], self.widen, 1, (self.widen[0] // 2, self.widen[1] // 2))
            col = F.max_pool2d(level[:, 1:2], self.widen[::-1], 1, (self.widen[1] // 2, self.widen[0] // 2))
            return torch.maximum(row, col)
        if self.widen:
            return F.max_pool2d(level, self.widen, 1, (self.widen[0] // 2, self.widen[1] // 2))
        return level

    @staticmethod
    def corners(logit):
        """A logo logit kept only in the picture's corners (MASK_LOGO_ZONE), elsewhere -20."""
        if LOGO_ZONE >= 1:
            return logit
        h, w = logit.shape[-2:]
        y = (torch.arange(h, device=logit.device, dtype=logit.dtype) + .5) / h
        x = (torch.arange(w, device=logit.device, dtype=logit.dtype) + .5) / w
        ny = (y < LOGO_ZONE) | (y > 1 - LOGO_ZONE)
        nx = (x < LOGO_ZONE) | (x > 1 - LOGO_ZONE)
        return torch.where((ny[:, None] & nx[None, :])[None, None], logit, logit.new_tensor(-20.))

    def gated(self, raw, level, area=None):
        """Text: lo and hi become 'ink, in a level line, and not inside a logo' (the product of the probabilities).
        With AXES: 'ink, in a level line or a vertical column'; logos are protected and not taken out."""
        g = F.interpolate(self.region(level), scale_factor=4., mode='bilinear', align_corners=False)
        log_p = log_sig(raw[:, :2]) + log_sig(g)
        if area is not None and (not AXES or LOGO_SEP):
            log_p = log_p + log_sig(-F.interpolate(area, scale_factor=4., mode='bilinear', align_corners=False))
        return torch.cat((self._product(log_p), raw[:, 2:]), 1)

    def line_region(self, level, area):
        """The probability, at 160x960, that a cell lies in a level line of text and outside a logo:
        the region the text mask is confined to, as one plane. The host's line finding reads it."""
        g = F.interpolate(self.region(level), scale_factor=4., mode='bilinear', align_corners=False)
        if AXES:
            return log_sig(g).exp()
        r = F.interpolate(area, scale_factor=4., mode='bilinear', align_corners=False)
        return (log_sig(g) + log_sig(-r)).exp()

    def logo_maps(self, raw, logo_raw, area, zone=False):
        """Logo: lo and hi become 'a logo's ink, where a logo is'; the features are shared with the text.
        With zone, only in the picture's corners (MASK_LOGO_ZONE)."""
        r = F.interpolate(self.corners(area) if zone else area, scale_factor=4., mode='bilinear', align_corners=False)
        if BRANCH:  # the logo decoder's own features
            return torch.cat((self._product(log_sig(logo_raw[:, :2]) + log_sig(r)), logo_raw[:, 2:]), 1)
        return torch.cat((self._product(log_sig(logo_raw) + log_sig(r)), raw[:, 2:]), 1)


def radii(width, gw=GW):
    u = width / gw  # native pixels to a cell of the coarse map
    return [1, 2, max(3, round(u) + 1), max(4, round(1.5 * u) + 1)]


NIN = 3 + 16 * 3 + 2 + FEATS


class Head(nn.Module):
    def __init__(self, slim=False):
        super().__init__()
        a, b = widths(slim)['head']
        self.net = nn.Sequential(nn.Linear(NIN, a), nn.ReLU(inplace=True), nn.Linear(a, b), nn.ReLU(inplace=True), nn.Linear(b, 1))

    def forward(self, x):
        return self.net(x).squeeze(-1)


def bounds_and_features(maps, ys, xs, H, W):
    """maps: Bx(2+F)x160x960; ys, xs: BxN native pixel coordinates.  Returns L, Hh (BxN) and sampled maps (BxNx(2+F))."""
    B, C = maps.shape[:2]
    GH, GW = maps.shape[-2:]  # 160x960 as trained; a larger band gives a larger map
    gx = (xs.float() + .5) * (GW / W) - .5
    gy = (ys.float() + .5) * (GH / H) - .5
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
    """rgb: BxHxWx3 float 0..1 -> Bx3x160x960 (or another size, for trials with a larger band)."""
    x = rgb.permute(0, 3, 1, 2)
    if mode == 'area':
        return F.interpolate(x, size, mode='area')
    return F.interpolate(x, size, mode='bilinear', align_corners=False, antialias=True)


class Mask(nn.Module):
    def __init__(self, slim=None):
        super().__init__()
        self.slim = os.environ.get('MASK_SLIM') == '1' if slim is None else bool(slim)
        self.coarse = Coarse(self.slim)
        self.head = Head(self.slim)
        self.head_logo = Head(self.slim)

    def load_state_dict(self, state, strict=True):
        slim = state['coarse.out.weight'].shape[1] != widths(False)['fine'][1]
        if slim != self.slim:  # the checkpoint is of the other build: become that build
            dev, training = next(self.parameters()).device, self.training
            self.__init__(slim)
            self.to(dev).train(training)
        if any(k.startswith('coarse.backbone.') and k.endswith('.1.running_var') for k in state) and not any(isinstance(c, nn.Sequential) for c in self.coarse.backbone.children()):
            from backbone_bn import put_back  # the checkpoint keeps the backbone's batch normalization apart: take that form
            dev = next(self.parameters()).device
            put_back(self.coarse.backbone.cpu())
            self.to(dev)
        self.coarse.gate = any(k.startswith('coarse.level.') for k in state)  # older checkpoints have no level-line region
        self.coarse.logo = any(k.startswith('coarse.logo_out.') for k in state)  # nor a logo mask
        return super().load_state_dict(state, strict=strict and self.coarse.gate and self.coarse.logo)

    def points(self, rgb, maps, ys, xs):
        B, H, W, _ = rgb.shape
        lo, hi, samp = bounds_and_features(maps, ys, xs, H, W)
        s = self.head(head_inputs(rgb, ys, xs, samp))
        return lo, hi, s

    @torch.no_grad()
    def predict(self, rgb_u8, mode='area', chunk=1 << 20, skip=.1, logo=False, scale=1):
        """rgb_u8: HxWx3 uint8 tensor on the device -> opacity HxW uint8 (numpy), and the share of pixels the head ran on.
        With logo=True the logo mask is returned in place of the text mask. With MASK_LOGO_SEP the text
        mask returned is the protection: the greater of it and the logo mask of the corners."""
        if LOGO_SEP and not logo:
            text, ran = self.predict(rgb_u8, mode, chunk, skip, scale=scale, logo='text')
            return np.maximum(text, self.predict(rgb_u8, mode, chunk, skip, scale=scale, logo='corners')[0]), ran
        H, W, _ = rgb_u8.shape
        rgb = (rgb_u8.float() / 255)[None]
        size = (GH * scale, GW * scale)  # scale 2 is a trial with the band at 1920x320
        logo = logo in (True, 'corners')  # 'text': the text mask alone
        if logo:
            raw, _, logo_raw, area = self.coarse.parts(to_band(rgb, mode, size))
            maps = self.coarse.logo_maps(raw, logo_raw, area, zone=LOGO_SEP).float()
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
