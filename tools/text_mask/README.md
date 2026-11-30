# Text mask model: training, evaluation and packaging

This folder holds everything in the repository that made the packaged text mask network
(`src_assets/windows/assets/models/text_mask_small_mixed_fp16_fp32io.onnx` and
`text_mask_small_weights.bin`): the model code, the picture generator, the training and scoring
scripts, the backbone it starts from, and the trained checkpoint. What the host does with the
network is owned by [Host SBS pipeline](../../docs/host-sbs.md#text-mask); the measured results of
every training round are in [RESULTS.md](RESULTS.md).

## What can be reproduced from the repository alone

| Step | Needs | Result |
|---|---|---|
| Export the checkpoint and convert it | this folder, the two interpreters below | the packaged files, byte for byte (`convert.py` checks the SHA-256 values) |
| Score a checkpoint | the caption study and the two side folders (outside the repository) | the numbers in RESULTS.md |
| Train | the caption study, the background frames, the fonts (outside the repository) | a new model of the same recipe, not the same weights |

The training pictures are not in the repository: they are frames of other people's videos, system
fonts and a labelled caption study, about 2 GB together. Without them the model can still be
exported, converted and run, but not retrained or rescored. The scripts name these folders through
environment variables (`paths.py`); the values for a machine belong in its local `AGENTS.md`.

A second limit: the mainline checkpoint is the last of a chain of nine rounds, and the generator
and the loss changed between rounds. The scripts here are the final state. Training the chain again
with them gives a model of the same design and, as far as the later rounds showed, the same
quality, but the weights will differ.

## Files

| File | What it is |
|---|---|
| `weights/pp_ocrv6_small_stem_neck.onnx` | The backbone: stem and neck of PaddlePaddle's PP-OCRv6 small text detector (Apache-2.0), cut from the publisher's inference graph. SHA-256 `422abe6e...67dc`. |
| `weights/text_mask_small_a19_step12000.pt` | The trained checkpoint the packaged model is exported from (run `claude-a19`, step 12000). SHA-256 `ef29ad16...352b`. A PyTorch state dictionary; load it with `weights_only=True`. |
| `weights/text_mask_small_a13_step16000.pt` | The checkpoint packaged before, and the one round a19 starts from (run `claude-a13`, step 16000). SHA-256 `681b035c...a35a`. |
| `model.py` | The model: coarse part (backbone, small decoder, level-line region, logo area) and the per-pixel head. `Mask.predict` is the reference for the host's native pass. |
| `synth.py` | The picture generator (`Bands`): captions, tilted text, logos and scene text drawn over background frames, plus real captions of the study's fitting rows. |
| `train.py` | Training. |
| `evaluate.py` | Scores a checkpoint beside the released H52 masks with the study's labels and counts. |
| `tilt_test.py`, `small_test.py`, `robust_test.py`, `logo_eval.py`, `aspect_test.py`, `aspect_logo_test.py` | Side tests: text turned from level to steep (also in narrower pictures), small letters, HDR and compressed pictures, the logo mask, captions and corner logos in pictures of other aspect ratios with the band as the host cuts it. |
| `drawings_cut.py`, `drawings_test.py`, `drawings_parts.py` | The line-drawing test: frames of drawn videos without text, the pixels a checkpoint protects in them, and whether the ink maps or the level-line region marks them. |
| `film_frames.py`, `film_plates.py`, `doodles.py`, `doodles_dense.py` | The drawn backgrounds (`plates-drawn/`): frames of drawn films without their bars, and pictures composed of Quick, Draw! doodles. |
| `plates.py`, `plate_text.py`, `plate_text2.py` | Cut background frames from the study's videos and find those that carry text of their own. |
| `plates_with_text.json` | The result of that search: of 5,028 cut frames, 3,328 are dropped and 1,700 kept. |
| `export.py`, `convert.py` | The checkpoint as the host's two files, and the check that they are the packaged ones. |
| `backbone_bn.py` | Puts the backbone's batch normalization back from the publisher's safetensors (trial `MASK_BN=1`; no gain, not used by the mainline). |
| `paths.py` | The folders outside the repository. |

## Interpreters

Two Python 3.12 environments were used. Versions as measured on the training machine
(RTX 5080, Windows 11):

- Training, scoring and export: `torch 2.11.0+cu128`, `numpy 2.4.4`, `onnx 1.22.0`,
  `opencv-python 5.0.0.93`, `pillow 12.2.0`, `scipy 1.18.0`.
- Conversion: the evaluator's pinned interpreter (see
  [sbsbench](../sbsbench/README.md#required-evaluation-loop)) with `nvidia-modelopt 0.45.0`,
  `onnx 1.21.0` and `onnxruntime-gpu 1.22.0`. Conversion runs on the CPU.

Run every script with `-I` and from this folder.

## Export and convert (no outside data)

```
<training python> -I export.py <out-dir>
<modelopt python> -I convert.py <out-dir>
```

`export.py` writes `text_mask.onnx` (FP32, input `band` 1x3x160x960 RGB 0..1, output `maps`
1x11x160x960) and `text_mask_weights.bin` (the two small networks as rows of four float32 in the
order `host_sbs_text_mask_cs.hlsl` reads them). `convert.py` runs ModelOpt AutoCast (FP16 inside,
FP32 input and output) with a calibration file it makes from numbers alone, and prints for each of
the three files whether its SHA-256 is the one in the packaged provenance file. It exits 0 when all
three are.

To package a new model: copy the two files into `src_assets/windows/assets/models/`, update the
adjacent provenance file and the `text_mask` section of the Depth Coordinate V2 contract generator
(the hashes are pinned there and in `tools/sbsbench/test_text_mask_model_asset.py`), rebuild, and
run the host's `HostSbsTextMaskGpuTest` group with `SUNSHINE_TEXT_MASK_FIXTURE` set to the
folder `export.py` writes when the study is at hand. That test compares the shader with PyTorch
on one real band (`fixture/`) and on the middle of it, the band of a narrower picture that the
network reads squashed more in height than in width (`fixture-narrow/`).

## Outside data

| Variable | Holds |
|---|---|
| `TEXT_MASK_STUDY` | The caption study: panels with `alignment.json`, per film `caption-<t>.png`, `clean-<t>.png` and the authored or glyph alpha; `labels/`, `visible/` and `release/` (the released H52 masks) per panel; `stroke_field_protocol.json` (which sources may be fitted on); `full_line_source.py` (36 real captures with marked sites); and the source videos `plates.py` lists. |
| `TEXT_MASK_WORK` | This pipeline's own folder: `plates/` (the cut background frames), `plates-drawn/` (the drawn backgrounds, see below) and `preview/`. |
| `TEXT_MASK_FFMPEG` | The folder with `ffmpeg.exe` and `ffprobe.exe` for `film_frames.py` and `drawings_cut.py`; default the build's `tools/`. |
| `TEXT_MASK_FONTS` | The font files the generator draws with; default `C:/Windows/Fonts`. The names are in `synth.py`. |
| `TEXT_MASK_SEQUENCE` | `manifest.json` of the sixty-frame moving-shot holdout (`evaluate.py` only). |
| `TEXT_MASK_FLOOR` | The floor-carving frames once taken for a caption (`evaluate.py`, `logo_eval.py`). |
| `TEXT_MASK_BN_WEIGHTS` | The publisher's `model.safetensors` of PP-OCRv6 small det (`MASK_BN=1` only). |

The fitting rule of the study is kept: only sources named under `fit` in
`stroke_field_protocol.json` and earlier development clips are trained on; the selection and
diagnostic sources are never read by `plates.py` or `synth.py`.

### Background frames

```
python -I plates.py 70                                  # 1,222 frames
python -I plate_text.py <claude-a1 step-12000> <claude-a2 step-16000>
python -I plates.py 230 b                               # a denser second cut: 5,028 in all
python -I plate_text2.py <claude-a9 step-14000>
```

More than half of the first cut carried text of its own (titles, slides, burned-in captions), which
taught the model to leave such text alone. `plate_text.py` and `plate_text2.py` drop every frame an
earlier model finds text in; `plates_with_text.json` is their result and is read by `synth.py`. With
the same frames in `plates/` it gives the same 1,700 backgrounds without those earlier models.

### Drawn backgrounds

Every frame above is live action; a model trained on them alone marks line drawings that stand in a
row. `plates-drawn/` holds 658 pictures of drawings without text, read with `MASK_DRAWN`:

- 58 frames of six Wikimedia Commons films, one every 20 seconds, frames with any text dropped by
  eye: `Morevna_Episode_3.0.2_(English).webm` and `Morevna_Project_-_Pepper&Carrot_(animated_comic)_-_Episode_6_-_The_Potion_Contest.webm`
  (CC BY 4.0), `Pepper&Carrot_Episode_3_-_The_Secret_Ingredients.ogv` (CC BY-SA 4.0),
  `Vad_är_Creative_Commons?_-Animated_whiteboard_film-.webm`, `El_Niño_–_WMO_animated_explainer_video_(Spanish).webm`
  and `Explaining_the_Circular_Economy_and_How_Society_Can_Re-think_Progress_-_Animated_Video_Essay.webm` (CC BY 3.0).
- 600 pictures composed of Quick, Draw! doodles (Google, CC BY 4.0; the first MiB of 35 category
  files of `quickdraw_dataset/full/binary`): 300 scattered (`doodles.py`), 300 dense
  (`doodles_dense.py`: doodles of 60 to 170 px side by side in rows across the band's top edge,
  filled or hatched; never smaller, so that a row of them is not a caption's size).

```
python -I film_frames.py <film-dir> <frames-dir>
python -I film_plates.py <frames-dir> <out-dir>          # then drop frames with text by eye
python -I doodles.py <quickdraw-dir> <out-dir> 300
python -I doodles_dense.py <quickdraw-dir> <out-dir> 300
```

The line-drawing test (`drawings_*.py`) is cut from seven other Commons videos: the Simpleshow
Foundation's `What_is_Obesity`, `Why_smoking_is_bad_for_you`, `Road_to_Burnout`,
`Maternal_Mortality` and `The_Political_Spectrum` (CC BY-SA), and `Caminandes_3_-_Llamigos` and
`Caminandes-_Llama_Drama` (CC BY). No training picture comes from them.

## Training

```
python -I train.py <run-dir> --steps N [--batch 6] [--workers 14] --seed S [--init <checkpoint>] --lr L --blr B
```

Switches are environment variables read by `synth.py`, `train.py` and `model.py`:

| Variable | Meaning | Mainline |
|---|---|---|
| `MASK_TILT` | `neg`: tilted text is picture; `pos`: it is ink; `both`: ink at every angle, and the level-line region is trained apart | `both` |
| `MASK_LOGO` | share of pictures with a corner logo | `.25` |
| `MASK_LANGS` | scripts and their shares | default (zh, en, ja, ko, ru, th) |
| `MASK_AUG` | `1` adds the HDR desktop's look and strong compression | did not exist yet; `0` gives the mainline's pictures |
| `MASK_PAIR`, `MASK_TWIN` | consistency training on twins of a picture | off |
| `MASK_SLIM` | a slimmer decoder | off |
| `MASK_BN` | train the backbone's batch normalization | off |
| `MASK_ASPECT` | share of batches that are bands of pictures narrower than 16:9 (their bottom 8/27, stretched to 6:1 as the host does) | `.3` |
| `MASK_DRAWN` | share of backgrounds taken from `plates-drawn/` | `.05` |
| `MASK_DRAWN_ROLE` | `level`: on a drawn background the ink maps are not asked about the drawing's strokes, and the level-line region is asked five times as hard that they are in no line | `level` |
| `MASK_TILT_INPUT` | `1`: tilted text is drawn by the angle the network sees, steeper in a narrower picture's band, so that "level" means the same in every picture shape | `1` |

The chain that produced the packaged model, each round starting from the one before
(`--batch 6` throughout; `--lr` is the decoder and heads, `--blr` the backbone; `--workers 14`):

| Round | Start | Steps | Seed | lr / blr | Switches | What changed |
|---|---|---|---|---|---|---|
| a1 | the backbone | 12000 | 1 | 1.5e-3 / 1.2e-4 | | first model |
| a2 | a1 step 12000 | 16000 | 2 | 1e-3 / 8e-5 | | backgrounds without text of their own |
| a6 | a2 step 16000 | 16000 | 6 | 1e-3 / 8e-5 | `MASK_TILT=neg` | tilted text as picture; stroke cores weighted |
| a9 | a6 step 16000 | 14000 | 9 | 8e-4 / 6e-5 | `MASK_TILT=neg MASK_LOGO=0` | text only, second background filter |
| a10 | a9 step 14000 | 16000 | 10 | 8e-4 / 6e-5 | `MASK_TILT=pos MASK_LOGO=0` | text at every angle is ink |
| a11 | a10 step 16000 | 16000 | 11 | 8e-4 / 6e-5 | `MASK_TILT=both MASK_LOGO=0` | level-line region inside the network |
| a12 | a11 step 16000 | 8000 | 12 | 5e-4 / 4e-5 | `MASK_TILT=both MASK_LOGO=0` | region reaches two cells further along the line |
| a13 | a12 step 8000 | 16000 | 13 | 8e-4 / 6e-5 | `MASK_TILT=both MASK_LOGO=.25` | second mask for corner logos; packaged until a19 |
| a19 | a13 step 16000 | 12000 | 15 | 5e-4 / 4e-5 | `MASK_TILT=both MASK_LOGO=.25 MASK_AUG=0 MASK_ASPECT=.3 MASK_DRAWN=.05 MASK_DRAWN_ROLE=level MASK_TILT_INPUT=1` | narrower pictures, drawn backgrounds, tilt by the network's angle; **packaged** |

One round of 16000 steps took about half an hour on the RTX 5080. The side rounds that were not
kept are in RESULTS.md.

## Scoring

```
python -I evaluate.py <checkpoint> <out-dir> [--save]     # writes result.json, prints the tables
python -I tilt_test.py [--shape=4:3|1:1|9:16] <checkpoint> [more checkpoints]
python -I small_test.py <checkpoint> [sheet.jpg]
python -I aspect_test.py <checkpoint> [more checkpoints] [--sheet sheet.jpg]
python -I aspect_logo_test.py <checkpoint> [more checkpoints] [--sheet sheet.jpg]
python -I drawings_test.py <frames-dir> <out-dir> <exclude.txt> label=<checkpoint> [...]
python -I drawings_parts.py <frames-dir> <exclude.txt> label=<checkpoint> [...]
python -I robust_test.py <checkpoint>
python -I logo_eval.py <checkpoint> <out-dir>
```

`evaluate.py` reports three groups: `dev` (rows of sources never fitted on), `diag` (the 52
diagnostic captions) and `fit` (trained-on rows, as a check). Its counts at the host's cutoff of 38
of 255:

- **visible**: share of visible caption ink that is protected;
- **gaps** (`strict`): pixels inside a letter's counters and between close strokes that are
  protected though they are not ink;
- **closed** (`closed3`): gaps of one to three pixels that are closed completely;
- **solid at 200+**: share of solid visible ink given nearly full opacity;
- **far**: protected pixels away from any caption. The study counts every such pixel; other level
  text on the screen is wanted by the owner, so this is not an error count;
- **blank**: protected pixels on the same frames without their caption;
- **flips**: on sixty frames of moving shots with a held caption, how often a true ink pixel changes
  its decision from one frame to the next.
