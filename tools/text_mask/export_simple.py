"""What the host needs of a simple model's checkpoint (simple.py).  Usage: export_simple.py <out-dir> [checkpoint.pt]

The host's native pass (host_sbs_text_mask_cs.hlsl) was written for the earlier model: nineteen planes, and two
small networks that settle each pixel between a low and a high bound. The simple model needs none of that: its text
answer, enlarged to the picture, is the mask. So that the host can try the model as it stands, this writes the
model in the earlier one's form:
  text_mask.onnx        band 1x3x544x960 RGB 0..1 in, maps 1x19x544x960 out. With t the text answer's
                        probability and u the line answer's where a line is the likelier half (0 elsewhere):
                          plane 1, 2    the text's low and high bound: high is +20 where t in the 3x3 cells around
                                        reaches NEAR, low is +20 where it is at least SURE in all of them; else -20
                          plane 3       t (the first of the text's six features; the other five are zero)
                          plane 9, 10, 11  the same of u, in the earlier model's logo planes: the host protects a
                                        line as it protected a logo
                          the rest      0 (plane 0) and -20 (17, 18): the host does not read them
  text_mask_weights.bin the two small networks. Each reads its first feature as the cells around the pixel blend
                        it, which is the answer enlarged to the picture as the scorers enlarge it, and gives it
                        back: the shader takes a sigmoid of the network's output, so the network is the logit
                        function, straight between 48 points of which one is the cutoff. A pixel is therefore on
                        the same side of the cutoff as in simple.Simple.predict_native; the pixels that are not
                        (rounding) are counted and printed for the fixture pictures.
With the caption study at hand (TEXT_MASK_STUDY, and TEXT_MASK_OVERLAY_TEST for the third) it writes the three
fixtures the host's HostSbsTextMaskGpuTest reads, as export.py does; the expected masks are this file's own
evaluation of the shader's arithmetic."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch.nn import functional as F  # noqa: E402

import paths  # noqa: E402
from elements import CUT  # noqa: E402
from model import radii  # noqa: E402
from simple import Simple  # noqa: E402

GH, GW = 544, 960
A, B = 48, 24                  # the small networks' widths the host is built for
NEAR, SURE = .05, .99          # under NEAR in every cell around, a pixel cannot reach the cutoff
EDGE = (CUT - .5) / 255        # the least probability that rounds to the cutoff
assert NEAR < EDGE


class Adapter(torch.nn.Module):
    def __init__(self, net):
        super().__init__()
        self.net = net

    @staticmethod
    def bounds(f):
        hi = torch.where(F.max_pool2d(f, 3, 1, 1) >= NEAR, 20., -20.)
        lo = torch.where(-F.max_pool2d(-f, 3, 1, 1) >= SURE, 20., -20.)
        return [lo, hi, f] + [torch.zeros_like(f)] * 5

    def forward(self, band):
        kind, _ = self.net(band)
        p = torch.softmax(kind.float(), 1)
        t, u = p[:, 1:2], p[:, 2:3]
        u = torch.where(u >= .5, u, torch.zeros_like(u))
        off = torch.full_like(t, -20.)
        return torch.cat([torch.zeros_like(t)] + self.bounds(t) + self.bounds(u) + [off, off], 1)


def knots():
    """The 48 probabilities the small network's logit is exact at: even in the logit, one moved to the cutoff."""
    k = 1 / (1 + np.exp(-np.linspace(-6., 6., A)))
    k[np.abs(k - EDGE).argmin()] = EDGE
    return k


def rows():
    """One small network as rows of four, as the shader indexes them: the logit of input 53, its first feature,
    straight between the knots. The first layer is the feature less each knot; the second gathers the rising and
    the falling changes of slope (each must be positive to pass it); the last takes their difference."""
    k = knots()
    value = np.log(k / (1 - k))
    slope = np.diff(value) / np.diff(k)
    change = np.concatenate([slope[:1], np.diff(slope), [0.]])  # nothing changes after the last knot
    w1, b1 = np.zeros((A, 60), 'f4'), -k.astype('f4')
    w1[:, 53] = 1
    w2, w3 = np.zeros((B, A), 'f4'), np.zeros(B, 'f4')
    w2[0], w2[1] = np.maximum(change, 0), np.maximum(-change, 0)
    w3[0], w3[1] = 1, -1
    return np.concatenate([w1.reshape(A * 15, 4), b1.reshape(A // 4, 4), w2.reshape(B * (A // 4), 4),
                           np.zeros((B // 4, 4), 'f4'), w3.reshape(B // 4, 4), np.array([[value[0], 0, 0, 0]], 'f4')])


def small(x):
    """The small network's output for the blended feature x (a float32 tensor), from the rows, as the shader's."""
    r = torch.from_numpy(rows())
    b1 = r[A * 15:A * 15 + A // 4].reshape(-1)
    o = A * 15 + A // 4
    w2 = r[o:o + B * (A // 4)].reshape(B, A)
    h = torch.relu(x[..., None] + b1)
    return torch.sigmoid(torch.relu(h @ w2[0]) - torch.relu(h @ w2[1]) + r[-1, 0])


def shader(maps, H, W, first):
    """The native pass's opacity of one mask (its low plane is `first`), 0..255 uint8 HxW, in float32 as the
    shader computes it."""
    gy = ((torch.arange(H, dtype=torch.float32) + .5) * GH / H - .5)[:, None]
    gx = ((torch.arange(W, dtype=torch.float32) + .5) * GW / W - .5)[None]
    y0, x0 = gy.floor(), gx.floor()
    fy, fx = gy - y0, gx - x0
    ya, yb = y0.long().clamp(0, GH - 1), (y0.long() + 1).clamp(0, GH - 1)
    xa, xb = x0.long().clamp(0, GW - 1), (x0.long() + 1).clamp(0, GW - 1)
    cells = lambda p: [p[ya, xa], p[ya, xb], p[yb, xa], p[yb, xb]]  # noqa: E731
    lo, hi, f = (cells(maps[first + i]) for i in range(3))
    low = torch.sigmoid(torch.stack(lo).amin(0))
    high = torch.maximum(torch.sigmoid(torch.stack(hi).amax(0)), low)
    blend = [(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy]
    s = small(sum(c * b for c, b in zip(f, blend)))
    out = torch.where(high - low <= .5 / 255, low, low + (high - low) * s)
    out = torch.where(high < .1, torch.zeros_like(out), out)
    return (out.clamp(0, 1) * 255).round().byte().numpy()


def main():
    out = Path(sys.argv[1])
    ckpt = Path(sys.argv[2]) if len(sys.argv) > 2 else paths.SIMPLE_CHECKPOINT
    out.mkdir(parents=True, exist_ok=True)
    m = Simple().eval()
    m.load_state_dict(torch.load(ckpt, map_location='cpu', weights_only=True)['model'])
    net = Adapter(m).eval()
    torch.onnx.export(net, (torch.rand(1, 3, GH, GW),), str(out / 'text_mask.onnx'), input_names=['band'],
                      output_names=['maps'], opset_version=17, dynamo=False)
    weights = np.concatenate([rows(), rows()])
    weights.tofile(out / 'text_mask_weights.bin')
    print(f'exported to {out}: weights {len(weights)} rows ({A}/{B} hidden)')
    if not paths.has_study():
        print('TEXT_MASK_STUDY is not set: no fixture written')
        return
    from PIL import Image
    picture = np.asarray(Image.open(paths.study() / 'bitmap-real' / 'tattoos1' / 'caption-0.png').convert('RGB'))
    narrow = picture.shape[0] * 2 // 3
    cut = (picture.shape[1] - narrow) // 2
    pictures = [('fixture', picture), ('fixture-narrow', picture[:, cut:cut + narrow]),
                ('fixture-logo', np.asarray(Image.open(paths.overlay_test() / 'mark' / '0002.png').convert('RGB')))]
    for folder, im in pictures:
        im = np.ascontiguousarray(im)
        fx = out / folder
        fx.mkdir(exist_ok=True)
        H, W = im.shape[:2]
        rgb = torch.from_numpy(im).float()[None].permute(0, 3, 1, 2) / 255
        with torch.no_grad():
            band = F.interpolate(rgb, (GH, GW), mode='area')
            maps = net(band)[0]
            p = torch.softmax(m(band)[0].float(), 1)
        text, line = shader(maps, H, W, 1), shader(maps, H, W, 9)
        # the scorers' mask: the text probability enlarged, as simple.Simple.predict_native gives it
        ref = F.interpolate(p[:, 1:2], (H, W), mode='bilinear', align_corners=False)[0, 0]
        ref = (ref * 255).round().byte().numpy()
        other = int(((text >= CUT) != (ref >= CUT)).sum())
        np.concatenate([im.astype('f4') / 255, np.ones((H, W, 1), 'f4')], 2).tofile(fx / 'band_rgba_f32.bin')
        maps.numpy().astype('f4').tofile(fx / 'maps_f32.bin')
        text.tofile(fx / 'text_mask.u8')
        line.tofile(fx / 'logo_mask.u8')
        r = radii(W)
        meta = dict(band_width=W, band_height=H, radius_third=r[2], radius_fourth=r[3], hidden_first=A, hidden_second=B,
                    skip=.1, map_width=GW, map_height=GH, planes=int(maps.shape[0]), weight_rows=int(len(weights)),
                    text_protected=int((text >= CUT).sum()), line_protected=int((line >= CUT).sum()),
                    other_side_of_the_cutoff_than_the_scorers=other, checkpoint=ckpt.name)
        (fx / 'meta.json').write_text(json.dumps(meta, indent=1))
        (fx / 'meta.txt').write_text(f'{W} {H} {r[2]} {r[3]} {A} {B} {len(weights)}' + chr(10))
        print(f'{folder}: picture {W}x{H}, {meta["text_protected"]} text and {meta["line_protected"]} line pixels '
              f'protected; {other} pixels on the other side of the cutoff than the scorers\' mask')


if __name__ == '__main__':
    main()
