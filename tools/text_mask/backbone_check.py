"""P0's backbone check (REDESIGN.md section 10): can a stroke head on the PP-OCRv6 backbone (stem and neck) tell
glyphs from line art, and how much line context does it need? Trained STEPS steps on synth2's labels with the
stroke losses of section 5, then scored by evaluate2.py (element recall; blob share on the text-free groups).

The head: the neck to 48 channels at its grid (136x240), a context stage (--context), up to the stem's grid with
the stem, up to the network's size with the picture, one stroke logit.
  none      no context stage (the first probe)
  plain     section 3's base: three 3x3 convolutions at 136x240, added to the neck's features
  pyramid   the neck's features at 136x240, 68x120 and 34x60, two 3x3 convolutions each, joined at 136x240
            (a receptive field of a text line or a whole drawing, not of a glyph)
The backbone is frozen unless --blr gives it a learning rate.

Losses (section 5; the stroke rows), each a mean over the batch, weighted 1:
  plain     binary cross-entropy against the stroke opacity (soft), on every asked (not ignored) pixel
  element   per 'yes' element: its stroke pixels (target >= CUT) pushed above the cut, interiors (opacity >= .5)
            by a margin of MARGIN in logits, antialiased edges just above it; the element's sum divided by
            max(its pixels, A_MIN), so a small title counts as much as a big one and a speck not thousands of times
            more; the mean over the batch's elements
  margin    background at least 2 px from any ink held under the cut by MARGIN; per picture, the mean over it
  blob      the predicted opacity on that background averaged over WINDOW x WINDOW windows (a false blob of BLOB
            pixels fills one, a stray pixel does not), a soft maximum over the windows, -log(1 - it)

Usage: backbone_check.py <out dir> [--steps 500] [--batch 6] [--workers 10] [--seed 27] [--data-seed SEED]
                         [--lr 1.5e-3] [--context none|plain|pyramid] [--blr 0]
--seed sets the head's first weights and, unless --data-seed is given, the stream of training pictures too.
"""
import argparse
import json
import math
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import cv2  # noqa: E402
import torch  # noqa: E402
from torch import nn  # noqa: E402
from torch.nn import functional as F  # noqa: E402

from evaluate2 import CUT  # noqa: E402
from model import GH, GW, block, build_backbone  # noqa: E402

MARGIN = 1.       # logits beyond the cut
A_MIN = 64        # the element loss's size floor, network pixels
WINDOW = 11       # 121 pixels: evaluate2's blob (125) fills one window
TAU = .02         # the soft maximum's temperature over the windows' mean opacity


class Probe(nn.Module):
    def __init__(self, context='none', tune=False):
        """context: 'none', 'plain' or 'pyramid'; tune: the backbone is trained too (--blr), else frozen."""
        super().__init__()
        self.context, self.tune = context, tune
        self.backbone = build_backbone()
        for p in self.backbone.parameters():
            p.requires_grad_(tune)
        self.neck = nn.Sequential(nn.Conv2d(96, 48, 1), nn.ReLU(inplace=True))
        if context == 'plain':
            self.ctx = nn.Sequential(block(48, 48), block(48, 48), block(48, 48))
        elif context == 'pyramid':
            self.c4 = nn.Sequential(block(48, 48), block(48, 48))
            self.c8 = nn.Sequential(block(48, 48), block(48, 48))
            self.c16 = nn.Sequential(block(48, 48), block(48, 48))
            self.join = nn.Sequential(nn.Conv2d(48 * 4, 48, 1), nn.ReLU(inplace=True))
        elif context != 'none':
            raise ValueError(context)
        self.mid = nn.Sequential(block(48 + 24, 40), block(40, 32))
        self.fine = nn.Sequential(block(32 + 3, 24), block(24, 24))
        self.out = nn.Conv2d(24, 1, 1)
        with torch.no_grad():
            self.out.bias.fill_(-3.)

    def _context(self, n):
        if self.context == 'plain':
            return n + self.ctx(n)
        if self.context == 'pyramid':
            size = n.shape[2:]
            c8 = F.interpolate(self.c8(F.avg_pool2d(n, 2)), size=size, mode='bilinear', align_corners=False)
            c16 = F.interpolate(self.c16(F.avg_pool2d(n, 4)), size=size, mode='bilinear', align_corners=False)
            return self.join(torch.cat((n, self.c4(n), c8, c16), 1))
        return n

    def forward(self, band):
        """band: Bx3xGHxGW RGB in 0..1 -> Bx1xGHxGW stroke logit."""
        mean = band.new_tensor([.485, .456, .406])[None, :, None, None]
        std = band.new_tensor([.229, .224, .225])[None, :, None, None]
        with torch.set_grad_enabled(self.tune and torch.is_grad_enabled()):
            stem, neck = self.backbone((band[:, [2, 1, 0]] - mean) / std)
        n = self._context(self.neck(neck))
        up = F.interpolate(n, scale_factor=2., mode='bilinear', align_corners=False)
        x = F.interpolate(self.mid(torch.cat((up, stem), 1)), scale_factor=2., mode='bilinear', align_corners=False)
        return self.out(self.fine(torch.cat((x, 2 * band - 1), 1)))

    @torch.no_grad()
    def predict(self, rgb_u8):
        """rgb_u8: BxGHxGWx3 uint8 tensor on the device -> stroke opacity BxGHxGW uint8 numpy."""
        x = rgb_u8.permute(0, 3, 1, 2).float() / 255
        if x.shape[2:] != (GH, GW):
            x = F.interpolate(x, (GH, GW), mode='area')
        with torch.autocast('cuda', dtype=torch.bfloat16):
            p = torch.sigmoid(self(x).float())[:, 0]
        return (p * 255).round().byte().cpu().numpy()


def load(state, dev):
    """A Probe from backbone_check's checkpoint dict."""
    m = Probe(context=state.get('args', {}).get('context', 'none')).to(dev).eval()
    m.load_state_dict(state['model'])
    return m


def losses(logit, stroke, ignore, element):
    """The section 5 stroke losses of a batch: dict of scalar tensors. logit Bx1xHxW (float); stroke uint8,
    ignore uint8 and element int16, each BxHxW, on the device."""
    y = stroke.float()[:, None] / 255
    asked = (ignore == 0)[:, None]
    target = (stroke >= CUT)[:, None] & asked
    ink = (stroke > 5).float()[:, None]
    near = F.max_pool2d(ink, 5, 1, 2) > 0  # within 2 px of any ink
    far = asked & ~near
    cut = math.log(CUT / (255 - CUT))  # the cut as a logit
    B = logit.shape[0]

    bce = F.binary_cross_entropy_with_logits(logit, y, reduction='none')
    plain = ((bce * asked).sum((1, 2, 3)) / asked.sum((1, 2, 3)).clamp(min=1)).mean()

    edge_margin = torch.where(y >= .5, MARGIN, 0.)
    hinge = F.softplus(cut + edge_margin - logit) * target
    ids = element.long()[:, None]
    k = int(ids.max()) + 1
    key = (ids + k * torch.arange(B, device=logit.device)[:, None, None, None]) * target
    sums = torch.zeros(B * k, device=logit.device).scatter_add_(0, key.flatten(), hinge.flatten())
    sizes = torch.zeros(B * k, device=logit.device).scatter_add_(0, key.flatten(), target.flatten().float())
    real = sizes > 0
    real[torch.arange(B, device=logit.device) * k] = False  # id 0: stroke pixels of no element
    elem = (sums[real] / sizes[real].clamp(min=A_MIN)).mean() if real.any() else logit.sum() * 0

    under = F.softplus(logit - (cut - MARGIN)) * far
    margin = (under.sum((1, 2, 3)) / far.sum((1, 2, 3)).clamp(min=1)).mean()

    q = torch.sigmoid(logit) * far
    win = F.avg_pool2d(q, WINDOW, 4).flatten(1)
    smax = TAU * (torch.logsumexp(win / TAU, 1) - math.log(win.shape[1]))
    blob = -torch.log1p(-smax.clamp(0, .999)).mean()
    return dict(plain=plain, element=elem, margin=margin, blob=blob)


class Items(torch.utils.data.Dataset):
    def __init__(self, seed, n):
        import synth2
        self.ds = synth2.Pictures2(1, seed=seed)
        self.n = n

    def __len__(self):
        return self.n

    def __getitem__(self, i):
        it = self.ds[i]
        rgb = cv2.resize(it['rgb'], (GW, GH), interpolation=cv2.INTER_AREA)
        return tuple(torch.from_numpy(a) for a in (rgb, it['stroke_net'], it['ignore_net'], it['element_net']))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out', type=Path)
    ap.add_argument('--steps', type=int, default=500)
    ap.add_argument('--batch', type=int, default=6)
    ap.add_argument('--workers', type=int, default=10)
    ap.add_argument('--seed', type=int, default=27)
    ap.add_argument('--data-seed', type=int, default=None, help='the training pictures (default: --seed)')
    ap.add_argument('--lr', type=float, default=1.5e-3)
    ap.add_argument('--context', default='none', choices=('none', 'plain', 'pyramid'))
    ap.add_argument('--blr', type=float, default=0., help="train the backbone at this rate (train.py's 1.2e-4); "
                    '0 keeps it frozen')
    a = ap.parse_args()
    if a.out.exists():
        raise SystemExit(f'{a.out} exists, not reusing it')
    a.out.mkdir(parents=True)
    torch.manual_seed(a.seed)
    dev = torch.device('cuda')
    m = Probe(context=a.context, tune=a.blr > 0).to(dev).to(memory_format=torch.channels_last)
    head = [p for n, p in m.named_parameters() if not n.startswith('backbone.')]
    groups = [dict(params=head, lr=a.lr)]
    if a.blr > 0:
        groups.append(dict(params=list(m.backbone.parameters()), lr=a.blr))
    opt = torch.optim.AdamW(groups, weight_decay=1e-4)
    warm = max(1, a.steps // 20)
    sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda s: min(1., (s + 1) / warm) * (
        1. if s < .8 * a.steps else max(.05, (a.steps - s) / (.2 * a.steps))))
    more = dict(persistent_workers=True, prefetch_factor=4) if a.workers > 0 else {}  # torch refuses them at 0
    pictures = Items(a.seed if a.data_seed is None else a.data_seed, a.steps * a.batch)
    data = torch.utils.data.DataLoader(pictures, batch_size=a.batch, num_workers=a.workers, **more)
    t0 = time.time()
    log = []
    for step, (rgb, stroke, ignore, element) in enumerate(data):
        x = (rgb.to(dev).permute(0, 3, 1, 2).float() / 255).contiguous(memory_format=torch.channels_last)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            logit = m(x)
        parts = losses(logit.float(), stroke.to(dev), ignore.to(dev), element.to(dev))
        loss = sum(parts.values())
        opt.zero_grad(set_to_none=True)
        loss.backward()
        opt.step()
        sched.step()
        if step % 50 == 0 or step == a.steps - 1:
            terms = {k: round(float(v), 4) for k, v in parts.items()}
            log.append(dict(step=step, s=round(time.time() - t0, 1), **terms))
            print(log[-1], flush=True)
    torch.save(dict(kind='probe', model=m.state_dict(), args=vars(a) | dict(out=str(a.out))), a.out / 'probe.pt')
    (a.out / 'log.json').write_text(json.dumps(log), encoding='utf-8')
    print(f'done {a.steps} steps in {time.time() - t0:.0f} s')


if __name__ == '__main__':
    main()
