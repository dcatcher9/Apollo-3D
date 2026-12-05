"""The redesign's text mask model (REDESIGN.md section 3): strokes of text and the cells that group them into units.

  band 3x544x960 (area mean, as the host)
    -> PP-OCRv6 small stem (24 @ 272x480) and neck (96 @ 136x240), trained at the backbone's own rate
    -> the neck to 48 channels, then the context: the pyramid of P0's backbone check (136x240, 68x120 and 34x60,
       two 3x3 convolutions each, joined at 136x240), fed to both outputs
    -> stroke: up to the stem's grid with the stem, up to 544x960 (bilinear) with the picture (SKIP), then
       lo, hi and FEATS features: the host's native pass (model.py's bounds_and_features, head_inputs and Head)
       gives each native pixel lo + (hi - lo) * s
    -> unit: at 136x240, per 4x4 cell, a logit for "in a unit" and four for "linked to its neighbour" in the order
       of elements.LINKS (the host joins linked cells, evaluate2.components)

SKIP: 'full' joins the picture at 544x960 as P0 did; 'none' leaves it out (P1's first arm: the decoder may then
answer less on local edges whatever the context says).
"""
import torch
from torch import nn
from torch.nn import functional as F

from model import FEATS, GH, GW, Head, block, bounds_and_features, build_backbone, head_inputs

SKIPS = ('full', 'none')
UNIT_PLANES = 5  # in a unit; linked right, down, down-right, down-left


def grid_bounds(maps, gy, gx):
    """model.bounds_and_features at places given on the maps' grid (gy, gx BxN floats): lo, hi (BxN) and the
    sampled maps (BxNx(2+FEATS))."""
    B, C, GH_, GW_ = maps.shape
    x0, y0 = gx.floor().long(), gy.floor().long()
    fx_, fy_ = (gx - x0).unsqueeze(1), (gy - y0).unsqueeze(1)
    flat = maps.flatten(2)

    def at(yy, xx):
        idx = (yy.clamp(0, GH_ - 1) * GW_ + xx.clamp(0, GW_ - 1)).unsqueeze(1).expand(B, C, -1)
        return flat.gather(2, idx)
    a, b, c, d = at(y0, x0), at(y0, x0 + 1), at(y0 + 1, x0), at(y0 + 1, x0 + 1)
    lo = torch.minimum(torch.minimum(a[:, 0], b[:, 0]), torch.minimum(c[:, 0], d[:, 0])).sigmoid()
    hi = torch.maximum(torch.maximum(a[:, 1], b[:, 1]), torch.maximum(c[:, 1], d[:, 1])).sigmoid()
    hi = torch.maximum(hi, lo)
    samp = (a * (1 - fx_) + b * fx_) * (1 - fy_) + (c * (1 - fx_) + d * fx_) * fy_
    return lo, hi, samp.transpose(1, 2)


class Net(nn.Module):
    def __init__(self, skip='full'):
        super().__init__()
        if skip not in SKIPS:
            raise ValueError(skip)
        self.skip = skip
        self.backbone = build_backbone()
        self.neck = nn.Sequential(nn.Conv2d(96, 48, 1), nn.ReLU(inplace=True))
        # the picture's squeeze, (GH / H) / (GW / W): its logarithm times a learned vector is added to the neck, so
        # the model reads a squeezed picture's glyphs at their true shape (owner 12-04, audit 3 D0); zero at the
        # start, so a 16:9 picture (log 1 = 0) is untouched
        self.shape = nn.Parameter(torch.zeros(48))
        self.c4 = nn.Sequential(block(48, 48), block(48, 48))
        self.c8 = nn.Sequential(block(48, 48), block(48, 48))
        self.c16 = nn.Sequential(block(48, 48), block(48, 48))
        self.join = nn.Sequential(nn.Conv2d(48 * 4, 48, 1), nn.ReLU(inplace=True))
        self.mid = nn.Sequential(block(48 + 24, 40), block(40, 32))
        self.fine = nn.Sequential(block(32 + (3 if skip == 'full' else 0), 24), block(24, 24))
        self.out = nn.Conv2d(24, 2 + FEATS, 1)
        self.unit = nn.Sequential(block(48, 32), nn.Conv2d(32, UNIT_PLANES, 1))
        self.head = Head()
        with torch.no_grad():
            self.out.bias[0] = -3.
            self.out.bias[1] = -2.
            # the unit planes start at their labels' priors (audit 2 T6, measured on 400 bank items): about 2.5% of
            # the cells are in a unit (2.7% then, 2.46% on the audit-5 bank) and 87-88% of the asked links join one,
            # so neither term swamps the backbone's first updates
            self.unit[1].bias[0] = -3.6
            self.unit[1].bias[1:] = 1.9

    def context(self, n):
        size = n.shape[2:]
        c8 = F.interpolate(self.c8(F.avg_pool2d(n, 2)), size=size, mode='bilinear', align_corners=False)
        c16 = F.interpolate(self.c16(F.avg_pool2d(n, 4)), size=size, mode='bilinear', align_corners=False)
        return self.join(torch.cat((n, self.c4(n), c8, c16), 1))

    def forward(self, band, squeeze=None):
        """band: Bx3xGHxGW RGB in 0..1; squeeze: B (each picture's squeeze(), None for 16:9). Returns (maps
        Bx(2+FEATS)xGHxGW: lo logit, hi logit, features; unit Bx5xGH/4xGW/4 logits)."""
        mean = band.new_tensor([.485, .456, .406])[None, :, None, None]
        std = band.new_tensor([.229, .224, .225])[None, :, None, None]
        stem, neck = self.backbone((band[:, [2, 1, 0]] - mean) / std)
        n = self.neck(neck)
        if squeeze is not None:
            n = n + self.shape[None, :, None, None] * torch.log(squeeze.float())[:, None, None, None]
        n = self.context(n)
        up = F.interpolate(n, scale_factor=2., mode='bilinear', align_corners=False)
        x = F.interpolate(self.mid(torch.cat((up, stem), 1)), scale_factor=2., mode='bilinear', align_corners=False)
        f = self.fine(torch.cat((x, 2 * band - 1), 1) if self.skip == 'full' else x)
        return self.out(f), self.unit(n)

    def points(self, rgb, maps, ys, xs):
        """The native pass at given pixels. rgb: BxHxWx3 float 0..1 (the native picture); ys, xs: BxN.
        Returns lo, hi (probabilities) and the head's logit s, each BxN."""
        lo, hi, samp = bounds_and_features(maps, ys, xs, rgb.shape[1], rgb.shape[2])
        return lo, hi, self.head(head_inputs(rgb, ys, xs, samp))

    def bank_points(self, maps, gy, gx, colour):
        """The native pass at a bank's stored points (bank.py): gy, gx BxN places on the network's grid, colour
        BxNx17x3 uint8 (the pixel, then its neighbours in head_inputs' order). Returns lo, hi, s as points()."""
        lo, hi, samp = grid_bounds(maps, gy, gx)
        c = colour.float() / 255
        parts = torch.cat((c[:, :, 0], (c[:, :, 1:] - c[:, :, :1]).flatten(2)), -1)
        coarse = torch.cat((samp[..., :2].clamp(-8, 8) / 4, samp[..., 2:]), -1)
        return lo, hi, self.head(torch.cat((parts, coarse), -1))

    @torch.no_grad()
    def predict(self, rgb_u8, squeeze=None):
        """rgb_u8: BxGHxGWx3 uint8 on the device, squeeze: B pictures' squeeze() (None: 16:9) -> (stroke opacity
        BxGHxGW uint8 numpy, the native pass run at the network's size; cells BxCHxCW and links Bx4xCHxCW float32
        numpy probabilities)."""
        x = rgb_u8.permute(0, 3, 1, 2).float() / 255
        B, _, H, W = x.shape
        if squeeze is not None:
            squeeze = torch.as_tensor(squeeze, dtype=torch.float32, device=x.device).reshape(B)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            maps, unit = self(x, squeeze)
        maps, unit = maps.float(), torch.sigmoid(unit.float())
        idx = torch.arange(H * W, device=x.device)
        ys, xs = (idx // W)[None].expand(B, -1), (idx % W)[None].expand(B, -1)
        lo, hi, s = self.points(x.permute(0, 2, 3, 1), maps, ys, xs)
        a = (lo + (hi - lo) * torch.sigmoid(s)).reshape(B, H, W)
        return ((a * 255).round().byte().cpu().numpy(), unit[:, 0].cpu().numpy(), unit[:, 1:].cpu().numpy())

    @torch.no_grad()
    def predict_native(self, rgb_u8, chunk=1 << 20, band_u8=None, skip=0.):
        """rgb_u8: HxWx3 uint8 on the device, any size -> (stroke opacity HxW uint8 numpy by the native pass at that
        size, as the host; cells CHxCW and links 4xCHxCW float32 numpy probabilities). band_u8: the network's picture
        (GHxGWx3 uint8 on the device) as the bank and the tier store it (elements.net_picture); None: the area mean
        of rgb_u8 in float. skip: the head runs only where the pixel's upper bound reaches it, the others take 0
        (exact for any cut at or above skip: the native pass never exceeds the bound)."""
        H, W, _ = rgb_u8.shape
        rgb = (rgb_u8.float() / 255)[None]
        if band_u8 is None:
            band = F.interpolate(rgb.permute(0, 3, 1, 2), (GH, GW), mode='area')
        else:
            band = band_u8.permute(2, 0, 1)[None].float() / 255
        squeeze = rgb.new_tensor([(GH / H) / (GW / W)])
        with torch.autocast('cuda', dtype=torch.bfloat16):
            maps, unit = self(band, squeeze)
        maps, unit = maps.float(), torch.sigmoid(unit.float())[0]
        out = torch.zeros(H * W, device=rgb.device)
        for start in range(0, H * W, chunk):
            idx = torch.arange(start, min(H * W, start + chunk), device=rgb.device)
            ys, xs = (idx // W)[None], (idx % W)[None]
            lo, hi, samp = bounds_and_features(maps, ys, xs, H, W)
            need = hi[0] >= skip
            if need.any():
                s = self.head(head_inputs(rgb, ys[:, need], xs[:, need], samp[:, need]))[0]
                out[idx[need]] = lo[0, need] + (hi[0, need] - lo[0, need]) * torch.sigmoid(s)
        return ((out.reshape(H, W) * 255).round().byte().cpu().numpy(), unit[0].cpu().numpy(), unit[1:].cpu().numpy())


def load(state, dev):
    """A Net from train2.py's checkpoint dict."""
    m = Net(skip=state.get('args', {}).get('skip', 'full')).to(dev).eval()
    weights = dict(state['model'])
    weights.setdefault('shape', torch.zeros(48))  # a checkpoint from before the squeeze input (12-04)
    m.load_state_dict(weights)
    return m


if __name__ == '__main__':
    m = Net()
    x = torch.rand(1, 3, GH, GW)
    maps, unit = m(x)
    dec = sum(p.numel() for k, p in m.named_parameters() if not k.startswith(('backbone.', 'head.')))
    print(maps.shape, unit.shape, 'decoder', dec, 'head', sum(p.numel() for p in m.head.parameters()))
