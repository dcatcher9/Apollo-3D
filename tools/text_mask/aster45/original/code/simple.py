"""The simple mask model (owner 9 December 2026: one structure for text and decoration, fixed; gaps are closed with
data, not with terms). Two outputs:
  kind    per network pixel one of three: ground, text (logos and icons with it), line or decoration
  block   per cell (a quarter of the network's size): in a block of text. A training output only: its target is
          derived from the text label (the text cells, their gaps closed, a cell of margin), and a host does not
          read it: a block is the cells that hold text and their neighbours (predict_native).
Each is trained by two standard terms: cross-entropy over the labelled pixels and the hardest of the ground (three
ground pixels to a labelled one, the text detectors' usual balance), and Dice.

A pixel's label is the set of answers it allows: where a label is 'ignore' both of its answers are allowed, and
the loss is -log of the allowed answers' summed probability (a real frame asks nothing about lines: there "not
text" allows ground and line).

simple.py train <train2.py's arguments>     trains (train2's loop, data and schedule)
simple.py run <script.py> <its arguments>   runs a scorer written for model2 with this net behind model2.load
                                            (a model2 checkpoint loads as itself, so both can be compared)"""
import os
import runpy
import sys
from pathlib import Path

import torch
from torch import nn
from torch.nn import functional as F

sys.path.insert(0, str(Path(__file__).resolve().parent))
import model2  # noqa: E402
from elements import CUT, GRAPHIC, net_size  # noqa: E402
from model import block, build_backbone  # noqa: E402

GROUND = 3      # ground pixels taken for each labelled one: the hardest
FLOOR = .005    # and at least this share of the ground (a picture without text still has a hardest part)


TRAINING_KEYS = ('stroke', 'ignore', 'deco', 'deco_ignore')


def model_input(rgb_u8, band_u8=None):
    """Reduce the native RGB in floating point. A supplied byte band is for historical scoring only."""
    if band_u8 is not None:
        return band_u8.permute(2, 0, 1)[None].float() / 255
    h, w = rgb_u8.shape[:2]
    return F.interpolate((rgb_u8.float() / 255)[None].permute(0, 3, 1, 2), net_size(h, w), mode='area')


class Simple(nn.Module):
    def __init__(self):
        super().__init__()
        self.last_lines = self.last_wordless = None
        self.checkpoint_backbone = False
        self.backbone = build_backbone()
        self.neck = nn.Sequential(nn.Conv2d(96, 48, 1), nn.ReLU(inplace=True))
        self.c4 = nn.Sequential(block(48, 48), block(48, 48))
        self.down8, self.down16 = model2.down(), model2.down()
        self.c8 = nn.Sequential(block(48, 48), block(48, 48))
        self.c16 = nn.Sequential(block(48, 48), block(48, 48))
        self.join = nn.Sequential(nn.Conv2d(48 * 4, 48, 1), nn.ReLU(inplace=True))
        self.mid = nn.Sequential(block(48 + 24, 40), block(40, 32))
        self.fine = nn.Sequential(block(35, 24), block(24, 24))
        self.kind = nn.Conv2d(24, 3, 1)
        self.blocks = nn.Sequential(block(48, 32), nn.Conv2d(32, 1, 1))
        with torch.no_grad():
            self.kind.bias.copy_(torch.tensor([2., -1., -1.]))
            self.blocks[1].bias.fill_(-3.6)

    def forward(self, band, with_lines=False):
        """band: Bx3xGHxGW RGB in 0..1 -> (kind logits Bx3xGHxGW, block logits Bx1xGH/4xGW/4[, a zero: train2's
        loop asks for a third output])."""
        mean = band.new_tensor([.485, .456, .406])[None, :, None, None]
        std = band.new_tensor([.229, .224, .225])[None, :, None, None]
        inputs = (band[:, [2, 1, 0]] - mean) / std
        if self.training and self.checkpoint_backbone:
            from torch.utils.checkpoint import checkpoint
            # The backbone has no stateful normalization. Recompute its
            # activations in backward to keep the full batch and its top-k.
            stem, neck = checkpoint(self.backbone, inputs, use_reentrant=False)
        else:
            stem, neck = self.backbone(inputs)
        n = self.neck(neck)
        size = n.shape[2:]
        c8 = self.c8(self.down8(n))
        n = self.join(torch.cat((n, self.c4(n), F.interpolate(c8, size=size, mode='bilinear', align_corners=False),
                                 F.interpolate(self.c16(self.down16(c8)), size=size, mode='bilinear',
                                               align_corners=False)), 1))
        half = self.mid(torch.cat((F.interpolate(n, scale_factor=2., mode='bilinear', align_corners=False), stem), 1))
        x = F.interpolate(half, scale_factor=2., mode='bilinear', align_corners=False)
        out = self.kind(self.fine(torch.cat((x, 2 * band - 1), 1))), self.blocks(n)
        return out + (band.new_zeros(()),) if with_lines else out

    @torch.no_grad()
    def predict_native(self, rgb_u8, chunk=None, band_u8=None, skip=0.):
        """model2.Net.predict_native's answer from this net, for the scorers: (text HxW uint8 numpy, the text
        answer enlarged to the picture's size; blocks CHxCW: a cell is in a block when it or a cell beside it holds
        text); last_lines: the line answer GHxGW, where a line is the likeliest of the three; last_wordless: zeros
        (there is no such plane: every block is kept). chunk and skip are model2's and unused."""
        H, W, _ = rgb_u8.shape
        band = model_input(rgb_u8, band_u8)
        with torch.autocast('cuda', dtype=torch.bfloat16):
            kind, _ = self(band)
        p = torch.softmax(kind.float(), 1)
        cells = F.max_pool2d(F.max_pool2d((p[:, 1:2] >= CUT / 255).float(), 4), 3, 1, 1)[0, 0]
        self.last_lines = (p[0, 2] * (p[0].argmax(0) == 2)).cpu().numpy()
        self.last_wordless = torch.zeros_like(cells).cpu().numpy()
        text = F.interpolate(p[:, 1:2], (H, W), mode='bilinear', align_corners=False)[0, 0]
        return (text * 255).round().byte().cpu().numpy(), cells.cpu().numpy()

    @torch.no_grad()
    def shown_native(self, rgb_u8, band_u8=None, *, return_lines=False):
        """The opacity the host protects with (HxW uint8 numpy, the picture's size; protected where it reaches CUT):
        export_simple.py's two planes (the text answer's probability, and the line answer's where a line is the
        likelier half), each enlarged to the picture and rounded to eight bits, the greater of the two. Nothing
        drops or adds a pixel after that (docs/host-sbs.md, the native pass), so the scorers' figures for what the
        host shows come from this, in FP32 as the exported model. With return_lines, also return the raw line
        decision at network resolution for the separate line diagnostic."""
        H, W, _ = rgb_u8.shape
        band = model_input(rgb_u8, band_u8)
        p = torch.softmax(self(band)[0].float(), 1)
        line = p[:, 2:3]
        strong = line >= .5
        maps = torch.cat((p[:, 1:2], torch.where(strong, line, torch.zeros_like(line))), 1)
        up = F.interpolate(maps, (H, W), mode='bilinear', align_corners=False)[0]
        # Rounding is monotone. Take the maximum after enlargement, then quantize only
        # one plane and avoid allocating a native-size int64 argmax.
        shown = torch.maximum(up[0], up[1]).mul_(255).round_().byte().cpu().numpy()
        return (shown, strong[0, 0].cpu().numpy()) if return_lines else shown


def balanced(cost, labelled, ground, counts=None):
    """The mean over labelled pixels and the exact hardest ground pixels."""
    if counts is None:
        counts = torch.stack((labelled.sum(), ground.sum())).tolist()
    n, available = counts
    k = min(available, max(GROUND * n, int(FLOOR * available)))
    total = (cost * labelled).sum()
    if k:
        # A known-size gather avoids CUDA synchronizing to discover the length of cost[ground].
        # Preserve the compacted order so topk breaks ties as in the original loss.
        if hasattr(torch, 'nonzero_static'):
            indices = torch.nonzero_static(ground.flatten(), size=available).flatten()
            candidates = cost.flatten().index_select(0, indices)
        else:
            candidates = cost[ground]
        total = total + candidates.topk(k).values.sum()
    return total / max(1, n + k)


def dice(p, target, asked):
    """1 - Dice of probabilities p against target over the asked pixels of the batch."""
    p, t = p * asked, (target & asked).float()
    return 1 - (2 * (p * t).sum() + 1) / (p.sum() + t.sum() + 1)


def losses(m, kind, blocks, _lines, b, _blob_weight=None):
    """kind Bx3xGHxGW, blocks Bx1xCHxCW logits; b: train2's batch. The four terms and two readings."""
    t_yes = b['stroke'] >= CUT
    t_no = (b['ignore'] == 0) & (b['stroke'] <= 5)
    t_ign = ~t_yes & ~t_no
    d_yes = (b['deco'] >= GRAPHIC) & ~t_yes
    d_no = (b['deco_ignore'] == 0) & (b['deco'] == 0)
    d_ign = ~d_yes & ~d_no & ~t_yes
    allowed = torch.stack((~t_yes & ~d_yes, t_yes | (t_ign & ~d_yes), d_yes | d_ign), 1)
    logp = F.log_softmax(kind, 1)
    cost = -torch.logsumexp(logp.masked_fill(~allowed, float('-inf')), 1)
    p = logp.exp()
    labelled, ground = ~allowed[:, 0], allowed[:, 0] & ~(allowed[:, 1] & allowed[:, 2])
    # the block target from the text label alone: the text cells, their gaps closed, a cell of margin, less the
    # lines; the cells around it, and those not certainly free of text, are not asked
    near = lambda x, k: F.max_pool2d(x.float()[:, None], k, 1, k // 2)[:, 0] > 0  # noqa: E731
    cell = lambda x: F.max_pool2d(x.float()[:, None], 4)[:, 0] > 0  # noqa: E731
    ct, cl = cell(t_yes), cell(d_yes)
    c_yes = near(~near(~near(ct, 5), 5) | ct, 3) & ~(cl & ~ct)
    c_ok = c_yes | ~(cell(~t_no) | near(c_yes, 5))
    x = F.binary_cross_entropy_with_logits(blocks[:, 0], c_yes.float(), reduction='none')
    c_ground = c_ok & ~c_yes
    # One host read for the two dynamic top-k sizes.
    counts = torch.stack((labelled.sum(), ground.sum(), c_yes.sum(), c_ground.sum())).tolist()
    out = {'kind': balanced(cost, labelled, ground, counts[:2]),
           'text_dice': dice(p[:, 1], t_yes, ~t_ign), 'line_dice': dice(p[:, 2], d_yes, ~d_ign)}
    out['block'] = balanced(x, c_yes, c_ground, counts[2:]) + dice(torch.sigmoid(blocks[:, 0]), c_yes, c_ok)
    with torch.no_grad():  # readings, not terms: the labelled pixels the net answers right
        hit = p.argmax(1)
        out['text_hit'] = ((hit == 1) & t_yes).sum() / t_yes.sum().clamp_min(1)
        out['line_hit'] = ((hit == 2) & d_yes).sum() / d_yes.sum().clamp_min(1)
    return out


def load(state, dev):
    """model2.load's place: this net when the checkpoint is one, model2's own otherwise. A model2 net is scored as
    if no block were wordless unless SIMPLE_KEEP_CORNER=1: its corner rule then drops nothing, as for this net
    (Codex's review of 12-09: one grouping rule for both sides of a comparison)."""
    if 'kind.weight' not in state['model']:
        m = _load(state, dev)
        if os.environ.get('SIMPLE_KEEP_CORNER') != '1':
            read = m.predict_native

            def no_corner(*a, **k):
                out = read(*a, **k)
                m.last_wordless = m.last_wordless * 0
                return out
            m.predict_native = no_corner
        # not packaged: what it would show is its text answer
        def shown_native(rgb_u8, band_u8=None, *, return_lines=False):
            shown = m.predict_native(rgb_u8, band_u8=band_u8)[0]
            return (shown, m.last_lines >= .5) if return_lines else shown
        m.shown_native = shown_native
        return m
    m = Simple().to(dev).eval()
    m.load_state_dict(state['model'])
    return m


_load = model2.load

if __name__ == '__main__':
    mode, sys.argv = sys.argv[1], sys.argv[2:]
    if mode == 'train':
        import train2
        sys.argv.insert(0, 'train2.py')
        train2.main(keys=TRAINING_KEYS, model_factory=Simple, loss_fn=losses, trainer='simple.py')
    else:
        model2.load = load
        runpy.run_path(sys.argv[0], run_name='__main__')
