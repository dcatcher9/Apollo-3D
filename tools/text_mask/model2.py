"""The redesign's text mask model (REDESIGN.md section 3): strokes of text and the cells that group them into units.

  band 3x544x960 (area mean, as the host)
    -> PP-OCRv6 small stem (24 @ 272x480) and neck (96 @ 136x240), trained at the backbone's own rate
    -> the neck to 48 channels, then the context: a pyramid at 136x240, 68x120 and 34x60, two 3x3 convolutions
       each, each level made from the one above by a 3x3 convolution of stride 2 (Gemini's review of 12-07: an
       average over 4x4 cells first made a grid of windows and a block of credits look alike), joined at 136x240
       and fed to all outputs
    -> alike (round c21, Gemini's seventh and eighth answers): at the coarsest level (34x60), two planes that
       say whether the picture holds this cell's content again somewhere else, joined with the pyramid: a tiled
       ground repeats its drawings over the picture, a subtitle does not, and no convolution of the pyramid can
       compare two places 500 pixels apart. The level's features go through a 1x1 convolution to SIM_DIM channels
       of unit length; a cell's likeness to another is their inner product, never under 0, and the cells within
       SIM_NEAR of it each way are left out (itself, its own stroke and its blur). The planes: the greatest
       likeness, and the logarithm of 1 + 4 times the sum of the likenesses over SIM_LIKE. Their weights into the
       join start at 0, so the network starts as the one without them
    -> stroke: up to the stem's grid with the stem, up to 544x960 (bilinear) with the picture, then
       lo, hi and FEATS features: the host's native pass (model.py's bounds_and_features, head_inputs and Head)
       gives each native pixel lo + (hi - lo) * s
    -> unit: at 136x240, per 4x4 cell, a logit for "in a unit" and four for "linked to its neighbour" in the order
       of elements.LINKS (the host joins linked cells, evaluate2.components)

    -> wordless: one more plane on the unit head, "this cell's unit holds no letters" (a logo or an icon that
       stands alone is the stroke output's as letters are, synth2; the host keeps a wordless unit only in the
       corners of the picture inside its black bars, corner_zone)
    -> lines: the second output at 544x960, the lines, frames and decorations beside text (synth2's deco maps),
       made at 272x480 from the features the stroke output's fine blocks start from and enlarged

No input tells the network where in the picture a pixel is: a sign has the same label wherever it stands (Gemini's
review of 12-07, measured at two seeds; REDESIGN.md section 4).
"""
import torch
from torch import nn
from torch.nn import functional as F
from torch.utils.checkpoint import checkpoint

from elements import net_size
from model import FEATS, LOGO_ZONE, Head, block, bounds_and_features, build_backbone, head_inputs

UNIT_PLANES = 6  # in a unit; linked right, down, down-right, down-left; the unit holds no letters
SIM_DIM, SIM_NEAR, SIM_LIKE = 24, 2, .75  # the alike planes (the module's text above)
# pictures whose likeness is in memory at once while training (1 GiB less at batch 24)
SIM_CHUNK = 4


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


def corner_zone(h, w):
    """Where the host keeps a unit without letters: the corners of the picture inside its black bars
    (model.LOGO_ZONE), an h x w bool array for a picture of that size."""
    import numpy as np
    y, x = (np.arange(h) + .5) / h, (np.arange(w) + .5) / w
    ny, nx = (y < LOGO_ZONE) | (y > 1 - LOGO_ZONE), (x < LOGO_ZONE) | (x > 1 - LOGO_ZONE)
    return ny[:, None] & nx[None, :]


def down():
    """A level of the context from the one above: 3x3, stride 2."""
    return nn.Sequential(nn.Conv2d(48, 48, 3, stride=2, padding=1), nn.ReLU(inplace=True))


def _alike(q, far):
    """q: BxDxN unit vectors, far: 1xNxN. Bx2xN: each cell's best likeness far off, and how much is alike."""
    with torch.autocast(q.device.type, enabled=False):  # float32 also in mixed precision: bmm would take bfloat16,
        like = F.relu(torch.bmm(q.transpose(1, 2), q)) * far  # a step of .004 beside SIM_LIKE (audit c21)
        count = torch.log1p(F.relu(like - SIM_LIKE).sum(-1) * 4.)
        return torch.stack((like.amax(-1), count), 1)


class Net(nn.Module):
    def __init__(self, sim=True):
        """sim: with the alike planes (False: the network of the rounds before c21, to read their checkpoints)."""
        super().__init__()
        self.sim = sim
        self._far = {}  # the cells far enough to compare, per grid and device (alike)
        # predict_native's other planes of the picture just read (numpy probabilities): the lines' plane GHxGW and
        # the wordless plane CHxCW
        self.last_lines = None
        self.last_wordless = None
        self.backbone = build_backbone()
        self.neck = nn.Sequential(nn.Conv2d(96, 48, 1), nn.ReLU(inplace=True))
        # the picture's squeeze, (GH / H) / (GW / W): its logarithm times a learned vector is added to the neck, so
        # the model reads a squeezed picture's glyphs at their true shape (owner 12-04, audit 3 D0); zero at the
        # start, so a 16:9 picture (log 1 = 0) is untouched
        self.shape = nn.Parameter(torch.zeros(48))
        self.c4 = nn.Sequential(block(48, 48), block(48, 48))
        self.down8, self.down16 = down(), down()
        self.c8 = nn.Sequential(block(48, 48), block(48, 48))
        self.c16 = nn.Sequential(block(48, 48), block(48, 48))
        if sim:
            self.sim_proj = nn.Conv2d(48, SIM_DIM, 1, bias=False)
        self.join = nn.Sequential(nn.Conv2d(48 * 4 + (2 if sim else 0), 48, 1), nn.ReLU(inplace=True))
        self.mid = nn.Sequential(block(48 + 24, 40), block(40, 32))
        self.fine = nn.Sequential(block(35, 24), block(24, 24))
        self.out = nn.Conv2d(24, 2 + FEATS, 1)
        self.unit = nn.Sequential(block(48, 32), nn.Conv2d(32, UNIT_PLANES, 1))
        self.head = Head()
        # a line is told by its surroundings: the head sees a 5x5 neighbourhood of the half-size features
        self.lines = nn.Sequential(nn.Conv2d(32, 24, 3, padding=1), nn.ReLU(), nn.Conv2d(24, 16, 3, padding=1),
                                   nn.ReLU(), nn.Conv2d(16, 1, 1))
        with torch.no_grad():
            if sim:
                self.join[0].weight[:, 48 * 4:].zero_()
            self.lines[-1].bias.fill_(-4.)  # a start near 'no': few of a picture's pixels are a line's
            self.out.bias[0] = -3.
            self.out.bias[1] = -2.
            # the unit planes start at their labels' priors (audit 2 T6, measured on 400 bank items): about 2.5% of
            # the cells are in a unit (2.7% then, 2.46% on the audit-5 bank) and 87-88% of the asked links join one,
            # so neither term swamps the backbone's first updates; the wordless plane starts at even odds
            self.unit[1].bias[0] = -3.6
            self.unit[1].bias[1:5] = 1.9
            self.unit[1].bias[5] = 0.

    def alike(self, c16):
        """The two alike planes of the coarsest level's features (Bx48xhxw): Bx2xhxw, float32."""
        B, _, h, w = c16.shape
        far = self._far.get((h, w, c16.device))
        if far is None:
            y, x = torch.meshgrid(torch.arange(h, device=c16.device), torch.arange(w, device=c16.device), indexing='ij')
            y, x = y.reshape(-1), x.reshape(-1)
            far = ((y[:, None] - y[None]).abs() > SIM_NEAR) | ((x[:, None] - x[None]).abs() > SIM_NEAR)
            far = self._far[(h, w, c16.device)] = far.float()[None]
        q = F.normalize(self.sim_proj(c16).flatten(2).float(), dim=1, eps=1e-6)
        if not (self.training and q.requires_grad):
            return _alike(q, far).reshape(B, 2, h, w)
        parts = [checkpoint(_alike, q[i:i + SIM_CHUNK], far, use_reentrant=False) for i in range(0, B, SIM_CHUNK)]
        return torch.cat(parts).reshape(B, 2, h, w)

    def context(self, n):
        size = n.shape[2:]
        c8 = self.c8(self.down8(n))
        c16 = self.c16(self.down16(c8))
        parts = [n, self.c4(n), F.interpolate(c8, size=size, mode='bilinear', align_corners=False),
                 F.interpolate(c16, size=size, mode='bilinear', align_corners=False)]
        if self.sim:
            parts.append(F.interpolate(self.alike(c16), size=size, mode='bilinear', align_corners=False).to(n.dtype))
        return self.join(torch.cat(parts, 1))

    def forward(self, band, squeeze=None, with_lines=False):
        """band: Bx3xGHxGW RGB in 0..1; squeeze: B (each picture's squeeze(), None for 16:9). Returns (maps
        Bx(2+FEATS)xGHxGW: lo logit, hi logit, features; unit Bx6xGH/4xGW/4 logits: in a unit, the four links, the
        unit holds no letters) and, with_lines, the lines' logits BxGHxGW."""
        mean = band.new_tensor([.485, .456, .406])[None, :, None, None]
        std = band.new_tensor([.229, .224, .225])[None, :, None, None]
        stem, neck = self.backbone((band[:, [2, 1, 0]] - mean) / std)
        n = self.neck(neck)
        if squeeze is not None:
            n = n + self.shape[None, :, None, None] * torch.log(squeeze.float())[:, None, None, None]
        n = self.context(n)
        up = F.interpolate(n, scale_factor=2., mode='bilinear', align_corners=False)
        half = self.mid(torch.cat((up, stem), 1))
        x = F.interpolate(half, scale_factor=2., mode='bilinear', align_corners=False)
        x = torch.cat((x, 2 * band - 1), 1)
        f = self.fine(x)
        if with_lines:
            lines = F.interpolate(self.lines(half), scale_factor=2., mode='bilinear', align_corners=False)[:, 0]
            return self.out(f), self.unit(n), lines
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
        self.last_lines = self.last_wordless = None  # predict_native's alone: never another picture's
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
        return ((a * 255).round().byte().cpu().numpy(), unit[:, 0].cpu().numpy(), unit[:, 1:5].cpu().numpy())

    @torch.no_grad()
    def predict_native(self, rgb_u8, chunk=1 << 20, band_u8=None, skip=0.):
        """rgb_u8: HxWx3 uint8 on the device, any size -> (stroke opacity HxW uint8 numpy by the native pass at that
        size, as the host; cells CHxCW and links 4xCHxCW float32 numpy probabilities; the lines' plane and the
        wordless plane are left in last_lines and last_wordless). band_u8: the network's picture
        (uint8 on the device, of the picture's network shape) as the bank and the tier store it
        (elements.net_picture); None: the area mean of rgb_u8 in float.
        skip: the head runs only where the pixel's upper bound reaches it, the others take 0
        (exact for any cut at or above skip: the native pass never exceeds the bound)."""
        H, W, _ = rgb_u8.shape
        rgb = (rgb_u8.float() / 255)[None]
        if band_u8 is None:  # at the network shape nearest the picture's (elements.net_size)
            band = F.interpolate(rgb.permute(0, 3, 1, 2), net_size(H, W), mode='area')
        else:
            band = band_u8.permute(2, 0, 1)[None].float() / 255
        squeeze = rgb.new_tensor([(band.shape[2] / H) / (band.shape[3] / W)])
        with torch.autocast('cuda', dtype=torch.bfloat16):
            maps, unit, lines = self(band, squeeze, with_lines=True)
        maps, unit = maps.float(), torch.sigmoid(unit.float())[0]
        self.last_lines = torch.sigmoid(lines.float())[0].cpu().numpy()
        self.last_wordless = unit[5].cpu().numpy()
        out = torch.zeros(H * W, device=rgb.device)
        for start in range(0, H * W, chunk):
            idx = torch.arange(start, min(H * W, start + chunk), device=rgb.device)
            ys, xs = (idx // W)[None], (idx % W)[None]
            lo, hi, samp = bounds_and_features(maps, ys, xs, H, W)
            need = hi[0] >= skip
            if need.any():
                s = self.head(head_inputs(rgb, ys[:, need], xs[:, need], samp[:, need]))[0]
                out[idx[need]] = lo[0, need] + (hi[0, need] - lo[0, need]) * torch.sigmoid(s)
        return ((out.reshape(H, W) * 255).round().byte().cpu().numpy(), unit[0].cpu().numpy(), unit[1:5].cpu().numpy())


def load(state, dev):
    """A Net from train2.py's checkpoint dict (one of before round c21 has no alike planes)."""
    m = Net(sim=state['model']['join.0.weight'].shape[1] > 48 * 4).to(dev).eval()
    m.load_state_dict(state['model'])
    return m


if __name__ == '__main__':
    from elements import SHAPES
    m = Net()
    for rows, cols in SHAPES:
        maps, unit = m(torch.rand(1, 3, rows, cols))
        print(rows, cols, tuple(maps.shape), tuple(unit.shape))
    dec = sum(p.numel() for k, p in m.named_parameters() if not k.startswith(('backbone.', 'head.')))
    print('decoder', dec, 'head', sum(p.numel() for p in m.head.parameters()))
