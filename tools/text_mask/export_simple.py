"""What the host needs of a simple model's checkpoint (simple.py).  Usage: export_simple.py <out-dir> [checkpoint.pt]

Without a checkpoint the packaged one in weights/ (paths.SIMPLE_CHECKPOINT) is exported. Writes
  text_mask.onnx   band 1x3x544x960 RGB 0..1 in, maps 1x2x544x960 out (FP32; convert.py makes the packaged file of
                   it): plane 0 the text answer's probability, plane 1 the line answer's where a line is the
                   likelier half (0 elsewhere)
The host's native pass (host_sbs_text_mask_cs.hlsl) enlarges each plane to the picture, as
simple.Simple.predict_native does, and protects a pixel where either reaches the cutoff.
With the caption study at hand (TEXT_MASK_STUDY, and TEXT_MASK_OVERLAY_TEST for the third) it writes the three
fixtures the host's HostSbsTextMaskGpuTest reads: per picture the maps (maps_f32.bin), the two masks PyTorch gives
(text_mask.u8, line_mask.u8) and the picture's width and height (meta.txt)."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch.nn import functional as F  # noqa: E402

import paths  # noqa: E402
from elements import CUT  # noqa: E402
from simple import Simple  # noqa: E402

GH, GW = 544, 960


class Answers(torch.nn.Module):
    def __init__(self, net):
        super().__init__()
        self.net = net

    def forward(self, band):
        p = torch.softmax(self.net(band)[0].float(), 1)
        line = p[:, 2:3]
        return torch.cat((p[:, 1:2], torch.where(line >= .5, line, torch.zeros_like(line))), 1)


def main():
    out = Path(sys.argv[1])
    ckpt = Path(sys.argv[2]) if len(sys.argv) > 2 else paths.SIMPLE_CHECKPOINT
    out.mkdir(parents=True, exist_ok=True)
    m = Simple().eval()
    m.load_state_dict(torch.load(ckpt, map_location='cpu', weights_only=True)['model'])
    net = Answers(m).eval()
    torch.onnx.export(net, (torch.rand(1, 3, GH, GW),), str(out / 'text_mask.onnx'), input_names=['band'],
                      output_names=['maps'], opset_version=17, dynamo=False)
    print(f'exported to {out}')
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
            maps = net(F.interpolate(rgb, (GH, GW), mode='area'))
            masks = F.interpolate(maps, (H, W), mode='bilinear', align_corners=False)[0]
        text, line = ((x * 255).round().byte().numpy() for x in masks)
        maps[0].numpy().astype('f4').tofile(fx / 'maps_f32.bin')
        text.tofile(fx / 'text_mask.u8')
        line.tofile(fx / 'line_mask.u8')
        meta = dict(band_width=W, band_height=H, map_width=GW, map_height=GH, planes=int(maps.shape[1]),
                    text_protected=int((text >= CUT).sum()), line_protected=int((line >= CUT).sum()),
                    checkpoint=ckpt.name)
        (fx / 'meta.json').write_text(json.dumps(meta, indent=1))
        (fx / 'meta.txt').write_text(f'{W} {H}' + chr(10))  # for the host's test, which reads plain numbers
        print(f'{folder}: picture {W}x{H}, {meta["text_protected"]} text and {meta["line_protected"]} line pixels '
              f'protected')


if __name__ == '__main__':
    main()
