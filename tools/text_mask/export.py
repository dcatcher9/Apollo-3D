"""What the host needs of a checkpoint.  Usage: export.py <out-dir> [checkpoint.pt]

Without a checkpoint the packaged one in weights/ (paths.CHECKPOINT) is exported.  Writes
  text_mask.onnx        the network: band 1x3x544x960 RGB 0..1 in (the whole picture), maps 1x19x544x960 out
                        (FP32; convert.py makes the packaged file of it): plane 0 the line region as a
                        probability, 1 and 2 text lo and hi, 3 to 8 the text's features, 9 and 10 logo lo and
                        hi, 11 to 16 the logo decoder's own features, 17 and 18 the overlay units' box and core
                        logits (the host reads none of them yet). The logo planes are the inference's: the
                        logo area opened by model.LOGO_OPEN and kept in the corners, as Mask.predict's
  text_mask_weights.bin the two small networks as rows of four float32, in the order the shader
                        host_sbs_text_mask_cs.hlsl reads them (text, then logo)
and, when the caption study is at hand (TEXT_MASK_STUDY),
  fixture/              one real picture with everything a test of the shader needs: the picture as the
                        host's display colour (RGBA float32), the maps, the two expected masks (text and
                        logo; the host's protection is the greater of them, as Mask.predict's), and
                        meta.json with the sizes and constants
  fixture-narrow/       the same for a narrower picture, which the network reads stretched differently
  fixture-logo/         the same for a 16:9 picture with a corner logo, from the overlay test
                        (TEXT_MASK_OVERLAY_TEST, mark/0002.png), so the logo path is checked too
The picture is one real 16:9 caption frame of the study's dev rows and its middle 720 columns (a 2:3 picture,
stretched in width).  All after checking the row layout by evaluating the small networks from the rows alone."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch.nn import functional as F  # noqa: E402

import paths  # noqa: E402
from model import FEATS, GH, GW, Mask, bounds_and_features, head_inputs, radii, to_band  # noqa: E402


class Both(torch.nn.Module):
    def __init__(self, c):
        super().__init__()
        self.c = c

    def forward(self, band):
        raw, level, logo_raw, area = self.c.parts(band)
        # The logo's lo, hi and its six features as Mask.predict finds a logo: in the picture's corners only.
        planes = [self.c.line_region(level), self.c.gated(raw, level, area), self.c.logo_maps(logo_raw, area, inference=True)]
        # planes 17 and 18: the overlay units' box and core logits, at the output's size as the area maps are
        planes.append(F.interpolate(self.c.last_units, scale_factor=4., mode='bilinear', align_corners=False))
        return torch.cat(planes, 1)


def rows(head):
    """One small network as rows of four, as the shader indexes them."""
    w1, b1, w2, b2, w3, b3 = [p.detach().numpy().astype('f4') for p in head.parameters()]
    a, b = w1.shape[0], w2.shape[0]
    assert a % 4 == 0 and b % 4 == 0 and w1.shape[1] == 59
    parts = [np.pad(w1, ((0, 0), (0, 1))).reshape(a * 15, 4), b1.reshape(a // 4, 4), w2.reshape(b * (a // 4), 4), b2.reshape(b // 4, 4), w3.reshape(b // 4, 4),
             np.array([[b3[0], 0, 0, 0]], 'f4')]
    return np.concatenate(parts), a, b


def from_rows(r, a, b, x):
    """The small network evaluated from the rows alone, with the shader's own offsets."""
    q1, q2 = a // 4, b // 4
    xin = np.pad(x, ((0, 0), (0, 1)))
    w1 = r[:a * 15].reshape(a, 60)
    o = a * 15
    h1 = np.maximum(xin @ w1.T + r[o:o + q1].reshape(-1), 0)
    o += q1
    h2 = np.maximum(h1 @ r[o:o + b * q1].reshape(b, a).T + r[o + b * q1:o + b * q1 + q2].reshape(-1), 0)
    o += b * q1 + q2
    return h2 @ r[o:o + q2].reshape(-1) + r[o + q2, 0]


def main():
    out = Path(sys.argv[1])
    ckpt = Path(sys.argv[2]) if len(sys.argv) > 2 else paths.CHECKPOINT
    out.mkdir(parents=True, exist_ok=True)
    m = Mask().eval()
    m.load_state_dict(torch.load(ckpt, map_location='cpu', weights_only=True)['model'])

    net = Both(m.coarse).eval()
    torch.onnx.export(net, (torch.rand(1, 3, GH, GW),), str(out / 'text_mask.onnx'), input_names=['band'], output_names=['maps'], opset_version=17, dynamo=False)

    text_rows, A, B = rows(m.head)
    logo_rows, _, _ = rows(m.head_logo)
    weights = np.concatenate([text_rows, logo_rows])
    weights.tofile(out / 'text_mask_weights.bin')
    print(f'exported to {out}: weights {len(weights)} rows ({A}/{B} hidden)')
    if not paths.has_study():
        print('TEXT_MASK_STUDY is not set: no fixture written, and the row layout was not checked against PyTorch')
        sys.exit(0)

    from PIL import Image  # noqa: E402

    # a whole 16:9 frame with a two-line caption (dev row of 'bitmap-real', never fitted on), and its middle 2:3
    picture = np.asarray(Image.open(paths.study() / 'bitmap-real' / 'tattoos1' / 'caption-0.png').convert('RGB'))
    narrow = picture.shape[0] * 2 // 3
    cut = (picture.shape[1] - narrow) // 2
    pictures = [('fixture', picture), ('fixture-narrow', picture[:, cut:cut + narrow])]
    # a brand mark in a corner: the logo head with its own features
    pictures.append(('fixture-logo', np.asarray(Image.open(paths.overlay_test() / 'mark' / '0002.png').convert('RGB'))))
    for folder, im in pictures:
        im = np.ascontiguousarray(im)
        fx = out / folder
        fx.mkdir(exist_ok=True)
        H, W = im.shape[:2]
        rgb = torch.from_numpy(im).float()[None] / 255
        with torch.no_grad():
            maps = net(to_band(rgb, 'area'))
            idx = torch.arange(H * W)
            ys, xs = (idx // W)[None], (idx % W)[None]
            worst = 0.
            for name, planes, head, r in (('text', maps[:, 1:9], m.head, text_rows), ('logo', maps[:, 9:17], m.head_logo, logo_rows)):
                lo, hi, samp = bounds_and_features(planes, ys, xs, H, W)
                need = ((hi[0] - lo[0]) > .5 / 255) & (hi[0] >= .1)
                x = head_inputs(rgb, ys[:, need], xs[:, need], samp[:, need])[0]
                if len(x):
                    worst = max(worst, float(np.abs(from_rows(r, A, B, x.numpy()) - head(x).numpy()).max()))
        # The text mask alone and the logo mask (in the corners only): the host's test takes the greater of the two,
        # which is Mask.predict's protection.
        text = m.predict(torch.from_numpy(im), logo='text')[0]
        logo = m.predict(torch.from_numpy(im), logo='corners')[0]
        assert (np.maximum(text, logo) == m.predict(torch.from_numpy(im))[0]).all()
        np.concatenate([im.astype('f4') / 255, np.ones((H, W, 1), 'f4')], 2).tofile(fx / 'band_rgba_f32.bin')
        maps[0].numpy().astype('f4').tofile(fx / 'maps_f32.bin')
        text.tofile(fx / 'text_mask.u8')
        logo.tofile(fx / 'logo_mask.u8')
        r = radii(W)
        meta = dict(band_width=W, band_height=H, radius_third=r[2], radius_fourth=r[3], hidden_first=A, hidden_second=B, skip=.1, opacity_gain=1.,
                    map_width=GW, map_height=GH, planes=int(maps.shape[1]), features=FEATS, weight_rows=int(len(weights)), rows_per_head=int(len(text_rows)),
                    text_protected=int((text >= 38).sum()), logo_protected=int((logo >= 38).sum()),
                    protected=int((np.maximum(text, logo) >= 38).sum()), checkpoint=ckpt.name)
        (fx / 'meta.json').write_text(json.dumps(meta, indent=1))
        # For the host's test, which reads plain numbers: width height radius3 radius4 hidden1 hidden2 weight-rows
        (fx / 'meta.txt').write_text(f'{W} {H} {r[2]} {r[3]} {A} {B} {len(weights)}' + chr(10))
        print(f'{folder}: picture {W}x{H}, radii {r}, {int((text >= 38).sum())} text and {int((logo >= 38).sum())} logo pixels protected; '
              f'small networks from the rows differ from PyTorch by at most {worst:.2e}')


if __name__ == '__main__':
    main()
