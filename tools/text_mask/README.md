# Text mask model: training, evaluation and packaging

The host ships [Simple Aster45](#packaging-the-simple-model) as one self-contained file,
`src_assets/windows/assets/models/text_mask_small_mixed_fp16_fp32io.onnx`.
This folder holds its checkpoint, backbone, model code and training and scoring tools.
[Host SBS pipeline](../../docs/host-sbs.md#text-mask) describes how the host uses the network.
[RESULTS.md](RESULTS.md) and [STATUS.md](STATUS.md) record earlier training comparisons.

**Current state.** The current model is the simple model (`simple.py`), packaged as the Simple Aster45
checkpoint: [Simple model](#simple-model) and [Packaging the simple model](#packaging-the-simple-model)
describe it. The sections marked "(history)" describe the two earlier models, the band model and the
whole-picture model (`model.py`), which are no longer packaged; every subsection of a section marked
"(history)" belongs to that earlier model.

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

The historical whole-picture checkpoint came from nine rounds with changes to the generator
and loss. The earlier rounds' code and commands are in Git history (commit ad279868e and before).

## Files

| File | What it is |
|---|---|
| `weights/pp_ocrv6_small_stem_neck.onnx` | The backbone: stem and neck of PaddlePaddle's PP-OCRv6 small text detector (Apache-2.0), cut from the publisher's inference graph. SHA-256 `422abe6e...67dc`. |
| `weights/text_mask_simple_Aster45_161334d291f8.pt` | Current Simple checkpoint for `export_simple.py`. The [packaged provenance](../../src_assets/windows/assets/models/text_mask_small_mixed_fp16_fp32io.provenance.json) records its digest and training settings. |
| `weights/text_mask_whole_lu27_step2000.pt` | Historical whole-picture checkpoint from a 2,000-step fine-tune of lzc27 step 1000 in the live round of 2 December 2026 with the overlay-unit head (run `claude-lu27`, step 2000, seed 27; `research/live-round-20261202/run8.sh`, whose training switches are in git history, commit ad279868e and before; scores in `research/live-round-20261202/lu27*.txt` and `.json`). Same network as rcF27 plus the unit head; `model.Mask` loads it as it is. SHA-256 `c2004012...9ca5`. A PyTorch state dictionary; load it with `weights_only=True`. The lw27, lz27 and lzc27 checkpoints packaged before it (`258e4f9d...a087`, `604ba584...c4fd`, `27fdb948...ad04`) stay in their run folders. The earlier packaged checkpoints (whole-picture rcF27 step 1000, `38195ee1...02c6`, the one lw27, lz27 and lzc27 start from; band a19 step 12000, `ef29ad16...352b`, and a13 step 16000, `681b035c...a35a`) are in git history only. |
| `simple.py` | The packaged network. `Simple.shown_native` computes the protected pixels at the source size. |
| `model.py` | Earlier whole-picture network with a coarse decoder and per-pixel head. |
| `synth.py` | The drawing of captions, tilted text, logos and scene text that `full_synth.py` uses, and `Bands`: the background frames and the real captions of the study's fitting rows. |
| `train.py` | Training. |
| `evaluate.py` | Scores a checkpoint beside the released H52 masks with the study's labels and counts. |
| `tilt_test.py`, `small_test.py`, `robust_test.py`, `logo_eval.py`, `aspect_test.py`, `aspect_logo_test.py` | Side tests: text turned from level to steep (also in narrower pictures), small letters, HDR and compressed pictures, the logo mask, captions and corner logos in pictures of other aspect ratios with the band as the host cuts it. |
| `drawings_cut.py`, `drawings_test.py`, `drawings_parts.py` | The line-drawing test: frames of drawn videos without text, the pixels a checkpoint protects in them, and whether the ink maps or the level-line region marks them. |
| `film_frames.py`, `film_plates.py`, `doodles.py`, `doodles_dense.py` | The drawn backgrounds (`plates-drawn/`): frames of drawn films without their bars, and pictures composed of Quick, Draw! doodles. |
| `plates.py`, `plate_text.py`, `plate_text2.py` | Cut background frames from the study's videos and find those that carry text of their own. |
| `plates_with_text.json` | The result of that search: of 5,028 cut frames, 3,328 are dropped and 1,700 kept. |
| `export_simple.py`, `convert.py` | Export the Simple checkpoint and check the FP32 and converted FP16 ONNX hashes. `export.py` covers the older whole-picture network. |
| `backbone_bn.py` | Puts the backbone's batch normalization back from the publisher's safetensors. Its training trial gave no gain and was removed; the script stays as a check. |
| `paths.py` | The folders outside the repository. |
| `REDESIGN.md` | The approved redesign of the model and training system (3 December 2026); its phase P0 (below) is done ([results](RESULTS.md#redesign-p0)); P1 is being built (the rows below marked P1). |
| `elements.py`, `test_elements.py` | Redesign P0: the label rules of `REDESIGN.md` section 4 (elements, glyph height, contrast, the label table, units by the geometric rule, cell targets) and their tests. |
| `synth2.py` | Redesign P0: `full_synth.py`'s pictures labelled by `elements.py`, text objects kept apart; `synth2.py <out> [seed] [n]` writes label sheets. |
| `evaluate2.py`, `test_evaluate2.py` | Redesign P0: the quick tier (text-free pictures, 300 synthetic ones and, since P1, 200 separator pictures) packed once and scored in seconds: blob share, element recall (also by contrast and height), unit recall, merges and splits, separators found; since P2 a low-contrast part and the held-out real frames (`TEXT_MASK_REAL_FRAMES`), and each score's counts per case for `exp.py`'s paired comparison. |
| `exp.py` | Redesign P0: an experiment of arms and seeds, one GPU run at a time, scored by `evaluate2.py`, with the decision rule against the control arm. |
| `backbone_check.py`, `size_line.py` | Redesign P0: a stroke head on the PP-OCRv6 backbone (the backbone check), and the glyph height and contrast down to which a checkpoint finds level text. |
| `model2.py`, `bank.py`, `train2.py`, `test_bank.py` | Redesign P1: the new model (section 3: strokes for the native pass and the cells and links of units), the pre-rendered picture bank (section 7: pictures, labels and native points by seed), the trainer with the section 5 losses, and their tests. |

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

The packaged model is the simple model; its export, conversion and packaging steps are in
[Packaging the simple model](#packaging-the-simple-model). `export.py` exports the earlier
[whole-picture model](#whole-picture-model), which is no longer packaged: its nineteen-plane output and the
weights file of its two small networks have no reader in the host any more.

## Outside data

| Variable | Holds |
|---|---|
| `TEXT_MASK_STUDY` | The caption study: panels with `alignment.json`, per film `caption-<t>.png`, `clean-<t>.png` and the authored or glyph alpha; `labels/`, `visible/` and `release/` (the released H52 masks) per panel; `stroke_field_protocol.json` (which sources may be fitted on); `full_line_source.py` (36 real captures with marked sites); and the source videos `plates.py` lists. |
| `TEXT_MASK_WORK` | This pipeline's own folder: `plates/` (the cut background frames), `plates-drawn/` (the drawn backgrounds, see below) and `preview/`. |
| `TEXT_MASK_FFMPEG` | The folder with `ffmpeg.exe` and `ffprobe.exe` for `film_frames.py` and `drawings_cut.py`; default the build's `tools/`. |
| `TEXT_MASK_FONTS` | The font files the generator draws with; default `C:/Windows/Fonts`. The names are in `synth.py`. |
| `TEXT_MASK_SEQUENCE` | `manifest.json` of the sixty-frame moving-shot holdout (`evaluate.py` only). |
| `TEXT_MASK_FLOOR` | The floor-carving frames once taken for a caption (`logo_eval.py`). |
| `TEXT_MASK_BN_WEIGHTS` | The publisher's `model.safetensors` of PP-OCRv6 small det (`backbone_bn.py` only). |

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
row. `plates-drawn/` holds 658 pictures of drawings without text, which the band rounds read directly and
the whole-picture sampler reads through `pools.json`:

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

<a id="training"></a>

## Training (history)

The bottom-band model's training (`synth.Bands` as a sampler and its switches) was removed when the
whole-picture recipe was fixed (see [Whole-picture model](#whole-picture-model)); its commands and
switches are in git history (commit ad279868e and before) and its measurements in RESULTS.md. The chain
that produced the band model, each round starting from the one before (`--batch 6` throughout; `--lr`
is the decoder and heads, `--blr` the backbone; `--workers 14`; the switches column names the switches
of that time):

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
| a19 | a13 step 16000 | 12000 | 15 | 5e-4 / 4e-5 | `MASK_TILT=both MASK_LOGO=.25 MASK_AUG=0 MASK_ASPECT=.3 MASK_DRAWN=.05 MASK_DRAWN_ROLE=level MASK_TILT_INPUT=1` | narrower pictures, drawn backgrounds, tilt by the network's angle; packaged until the whole-picture model |

One round of 16000 steps took about half an hour on the RTX 5080. The side rounds that were not
kept are in RESULTS.md.

<a id="scoring-band-model"></a>

## Scoring (band model) (history)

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

<a id="whole-picture-model"></a>

## Whole-picture model (history)

A second network of the same design reads the whole analysed picture instead of its bottom band. The
candidate was round `rcF27` at step 1000, chosen by the owner on 1 December 2026. The host previously shipped
its fine-tune lu27 (`weights/text_mask_whole_lu27_step2000.pt`). This section says how it
was made and scored; its rounds and measurements are in [RESULTS.md](RESULTS.md#whole-picture-model).

- **Input:** the whole picture as RGB 0..1, area-scaled to 960x544 (`model.GW`, `model.GH`), so every
  picture shape is stretched to the network's 960:544, as the band was to 6:1.
- **Network:** `model.py` builds one network and needs no switch. The region the protection is confined
  to has two parts, level lines and vertical columns. A logo is not text ink: the text mask is taken out
  of logo areas, and the logo network protects a logo in the corners (`model.LOGO_ZONE`). The tasks share
  only the backbone and neck; the columns have their own layers and the logo has its own decoder. The
  least size of a logo's area, `model.LOGO_OPEN` = 7 cells of the area map (owner 12-02), applies at
  inference and export only and changes no weight. The overlay-unit head gives, at the region grid
  (GH/4 x GW/4), each overlay unit's box and its core (the box less one cell around) as two logits,
  exported as planes 17 and 18 and read by no host pass yet (owner 12-02: given out, not used yet). A
  checkpoint from before that head (rcF27, h4) still loads; the head keeps its first values.
- **Output:** `Mask.predict` gives an opacity (0-255) per native pixel: the greater of the text mask and the
  logo mask. The text mask covers ink in a level line or a vertical column. The logo mask covers marks in
  the picture's corners: the outer 28% of its width and of its height.
- **Training labels:** tilted text and text of the scene are drawn as ink of no line, so they are not
  protected. Each `full_synth.Pictures` item holds the picture, the ink, its kind, the ink of no line,
  the ink of a column and a logo's whole mark.
- **Region loss:** the level-line and column region is trained cell by cell, and its "no" is also trained on
  the widened gate the text mask uses (the greatest logit of a 3x5 window, `Coarse.region`), down to a logit
  of -2 (`train.GATE_MARGIN`), five times on drawn backgrounds. Without that term a window of calm "no" cells opened the gate through its highest cell,
  and two runs of the same seed disagreed on most false pixels of drawings ([RESULTS.md](RESULTS.md), round 9).

### Files

| File | What it is |
|---|---|
| `full_synth.py` | The picture generator (`Pictures`): whole background frames with captions, titles, vertical text, logos, scene text and look-alikes, drawn by the balanced sampler (`MASK_QUOTA`). |
| `fetch_blender.sh`, `fetch_bulk.sh`, `fetch_pd12m_meta.sh`, `pd12m_pick.py`, `fetch_pd12m_images.py`, `fetch_assets.sh`, `fetch_openclipart.sh`, `fetch_more.py` | The downloads. Each records the owner's approval in its header. |
| `more_cut.py`, `blender_keep.py` | Frames of the Blender films, and the text-free ones kept after the eye check. |
| `openclipart_keep.py`, `openclipart_drop.py` | The Openclipart drawings of the chosen subjects, and `keep.json` without those the eye check found letters in. |
| `mine.py`, `mine_pictures.py`, `mine_export.py`, `mine_sort_export.py` | Mining with an earlier checkpoint, the sheets for the eye check, and the export of what it found. |
| `build_pools.py` | The background pools of the balanced sampler and their held-out test groups. |
| `overlay_bank.py`, `logo_bank.py` | Overlays rendered by libass, and brand marks rasterized from Simple Icons. |
| `real_title_test.py`, `real_title_test2.py` | Real titles and credits of open films, labelled: the real-title test and the training set. |
| `film_test_cut.py`, `test_fp_sets.py` | The 'films' test group, and the groups of the text-free test set. |
| `make_overlay_test.py` | The overlay test. |
| `curve.py`, `overlay_recall.py` | Scoring: false protection against caption coverage over the cutoff, and the overlay and real-title tests. The one-off diagnostics of the rounds (matched false protection, failed titles, checkpoint differences, mask parts, sampler previews, one-pass pictures) are in git history. |
| `temporal_test.py`, `new_line_test.py` | The mask over time on real six-second sequences (coverage, flicker, torn and false protection), and the measurement of the host's new-line test on their cached frames ([Host SBS pipeline](../../docs/host-sbs.md)). |
| `fingerprint.py` | SHA-256 fingerprints of a recipe's data and of a checkpoint. |
| `data_manifest.py` | Every file the candidate's training and scoring read, with its size and SHA-256 (`data/manifest.jsonl`); `--check` compares a machine's data with it. |

### The data folder

The pictures stay outside the repository: about 4.7 GB in 39,103 files, some of them not ours to
redistribute (the caption study's film frames, anime-bg). What decides them is kept here instead, so that
the downloads and scripts above rebuild the same data and the manifest proves it:

| Path | Holds |
|---|---|
| `data/manifest.jsonl` | One line per file read: its group (training pool, bank, test group), the variable it lies under, its path there, bytes and SHA-256. |
| `data/eye_checks/` | The eye checks of the mined pictures (`a*.jsonl`, `steamboat.jsonl`: text or not; `sort*.jsonl`: scene, overlay, both, none, unclear; `pd*.jsonl`: PD12M), as `mine_export.py`, `mine_sort_export.py` and `build_pools.py` read them from `TEXT_MASK_MINE/check/`. |
| `data/real_titles/` | The frames found with overlay text and the boxes drawn on them: `test/` for the 100-frame test (with the Sintel boxes in `real_title_test.py`), `train/` for the 106-frame training set (`train3src/` under `TEXT_MASK_REAL_TITLES`). |
| `data/lists/` | `pools.json` and `test_groups.json` with paths written as `$VARIABLE/...`; the Openclipart `keep.json`; the Blender cut's `keep.json` and `drop.txt`; PD12M's `pick.json`. |

### Outside data

These variables come in addition to the ones above. As before, a machine's values belong in its local
`AGENTS.md`.

| Variable | Holds |
|---|---|
| `TEXT_MASK_BLENDER` | The seven Blender films: `download/`, `cut/` (`more_cut.py`: `frames/`, `keep.json`, `drop.txt`) and `hard/` (the kept frames). |
| `TEXT_MASK_MINE` | The mining runs, one folder per source (`animebg/`, `steamboat/`, `pd12m/`: `regions.json`, `pictures.json`, `pictures/`, `pictures-text/`), and `check/`, the eye checks' jsonl files. |
| `TEXT_MASK_MINED` | The mined pictures the eye check found free of text (`animebg/`, `steamboat/`). |
| `TEXT_MASK_SORTED` | The mined pictures with text, sorted by eye (`<source>/train`, `test-scene`, `test-overlay`). |
| `TEXT_MASK_PD12M` | PD12M: `metadata/`, `pick.json` and `images/<style>/`. |
| `TEXT_MASK_POOLS` | The background lists from `build_pools.py` and the train/test assignments in `pools_split.json` from `split_pools.py`. |
| `TEXT_MASK_REAL_TITLES` | Real titles: `frames/`, `frames2/` and `frames3/`, `stats.json`, the eye check's `find_*.jsonl` and `boxes_*.jsonl` (the training set's in `train3src/`), `empty/` (an `index.json` of `[]`), and the outputs `test/`, `test2/` and `train4/`. |
| `TEXT_MASK_FP_TEST` | The text-free test groups `films/` (`frames/`, `keep.json`), `doodles-rows/test2/` and `doodles-cols/test3/`. |
| `TEXT_MASK_DRAWINGS_TEST` | The line-drawing test: `drawings_cut.py`'s `frames/` and `exclude.txt`, the frames with text anywhere in the picture. This is a longer list than the band test's. |
| `TEXT_MASK_OVERLAY_FONTS` | The 32 Google Fonts families of `fetch_assets.sh`, one folder each. |
| `TEXT_MASK_OVERLAY_TEST` | The overlay test of `make_overlay_test.py`, one folder per kind. `export.py` takes its logo fixture from `mark/0002.png`. |

`overlay_bank.py`, `more_cut.py` and `film_test_cut.py` run FFmpeg from `TEXT_MASK_FFMPEG`. The build's
FFmpeg 8.1.2 has the libass filter that the bank needs. Two scripts need interpreters of their own:
`pd12m_pick.py` needs `pyarrow` (26.0.1 was used) and `logo_bank.py` needs PyMuPDF (2.2, installed by
`fetch_assets.sh`).

### Data, in order

Every download goes into a folder of its own. The downloads are untrusted input: PIL decodes the
pictures, the approved FFmpeg decodes the videos, and every script runs with `-I`.

**1. Downloads.**

```
bash fetch_blender.sh $TEXT_MASK_BLENDER/download
bash fetch_bulk.sh <anime-bg> <steamboat>                  # deepghs/anime-bg, Steamboat Willie frames
bash fetch_pd12m_meta.sh $TEXT_MASK_PD12M/metadata
<pyarrow python> -I pd12m_pick.py $TEXT_MASK_PD12M/metadata $TEXT_MASK_PD12M/pick.json 1500
python -I fetch_pd12m_images.py $TEXT_MASK_PD12M/pick.json $TEXT_MASK_PD12M/images 500
bash fetch_assets.sh $TEXT_MASK_OVERLAY_FONTS <simple-icons> <pymupdf-venv>   # Simple Icons was 16.39.0
bash fetch_openclipart.sh <openclipart>     # MASK_CLIPART_DIR = <openclipart>/unpacked/usr/share/openclipart/png
python -I fetch_more.py <films2>            # six more open films, for the real titles to train on
```

**2. Frames and drawings, checked by eye.**

```
MORE_EVERY=5 MORE_PER=20 python -I more_cut.py $TEXT_MASK_BLENDER/download $TEXT_MASK_BLENDER/cut
python -I blender_keep.py $TEXT_MASK_BLENDER/cut $TEXT_MASK_BLENDER/hard     # 514 of 632 frames
python -I openclipart_keep.py $MASK_CLIPART_DIR <check>
python -I openclipart_drop.py $MASK_CLIPART_DIR <check>                      # keep.json: 1,581 of 1,828
```

**3. Mining with round h4.** `mine.py` runs h4's step 6000 over pictures that should be free of text. A
picture with 500 or more protected pixels at cutoff 45 is a hit, and `mine_pictures.py` draws the hits
on sheets for the eye check.

```
python -I mine.py <h4 step-6000> 45 $TEXT_MASK_MINE/animebg animebg:<anime-bg>   # 8,057 pictures, 3,356 hits
python -I mine.py <h4 step-6000> 45 $TEXT_MASK_MINE/steamboat dir:<steamboat>    # 470, 54
python -I mine.py <h4 step-6000> 45 $TEXT_MASK_MINE/pd12m dir:$TEXT_MASK_PD12M/images   # 4,500, 1,234
python -I mine_pictures.py $TEXT_MASK_MINE/<source> <source spec>
python -I mine_export.py $TEXT_MASK_MINE/animebg animebg:<anime-bg> $TEXT_MASK_MINED/animebg check/a1.jsonl ... check/a5.jsonl
python -I mine_export.py $TEXT_MASK_MINE/steamboat dir:<steamboat> $TEXT_MASK_MINED/steamboat check/steamboat.jsonl
MINE_ONLY="check/a1.jsonl;..." python -I mine_pictures.py $TEXT_MASK_MINE/animebg animebg:<anime-bg>
python -I mine_sort_export.py $TEXT_MASK_MINE/animebg animebg:<anime-bg> $TEXT_MASK_SORTED/animebg 1 check/sort1.jsonl check/sort2.jsonl check/sort3.jsonl
python -I mine_sort_export.py $TEXT_MASK_MINE/steamboat dir:<steamboat> $TEXT_MASK_SORTED/steamboat 0 check/sort_steamboat.jsonl
```

(`check/` is `$TEXT_MASK_MINE/check`.) The
first check marks the pictures with text on each sheet. Every other picture on a checked sheet becomes a
hard background, 1,799 from anime-bg and 15 from Steamboat. The second check sorts the pictures with
text: scene text only, overlay, both, none or unclear. The PD12M hits were sorted in `check/pd1.jsonl`
and `check/pd2.jsonl`.

**Eye checks.** Claude subagents did every check by eye: they read the contact sheets and wrote what
they found. That is the jsonl files above, and `find_*.jsonl` and `boxes_*.jsonl` for the real titles;
each script's docstring gives the format. The checks of the Openclipart drawings, the Blender frames and
the 'films' test group are lists inside `openclipart_drop.py`, `blender_keep.py` and `film_test_cut.py`.

The archived AnimeBG lists account for 3,355 picture numbers (1,799 clean and 1,556 sorted),
one fewer than the reported hit count. A picture with 500 protected pixels can have no region
with at least 100 pixels. New runs list these hits separately under `unboxed` in `regions.json`
so they can be inspected without changing the numbering of reviewed crops. The archive lacks
the original regions file needed to attribute the historical difference.

When reviewing new runs, keep the original `pictures.json` with its sheets. Review numbers are
zero-based. A first-pass row refers to one sheet and may only mark numbers printed on that sheet.
The second pass uses the original picture numbers even when the selected pictures fit on fewer
sheets. Duplicate or unknown review IDs stop the export. If a new decision moves or removes
pictures, export to fresh folders so earlier JPEGs cannot enter a different group.

**4. Pools and test groups.**

```
python -I build_pools.py $TEXT_MASK_POOLS $TEXT_MASK_MINE/check/pd1.jsonl $TEXT_MASK_MINE/check/pd2.jsonl
python -I film_test_cut.py <the six drawn films> $TEXT_MASK_FP_TEST/films      # 70 of 262 frames in the original run
python -I doodles_dense.py <quickdraw-dir> $TEXT_MASK_FP_TEST/doodles-rows 100 rows 7001
python -I doodles_dense.py <quickdraw-dir> $TEXT_MASK_FP_TEST/doodles-cols 100 columns 7002
```

`build_pools.py` writes four pools, 3d (295 pictures), 2d (2,232), flat (900) and dense (652). Each has a
held-out test group cut from other sources: 219, 296 and 215 pictures, and 121 scene-text pictures held
out from anime-bg. The 'simpleshow' and 'caminandes' groups are the line-drawing test of
`drawings_cut.py`, without its frames with text: 72 and 46 frames.

For a new split, run the following from `tools/text_mask` after preparing the background pools,
film plates and clip art. Use a nonempty JSON object mapping group names to lists of readable
image paths. The same manifest can be used for `TEXT_MASK_EVAL_FREE`.

```
python -I split_pools.py <text-free-test-manifest.json> [more-manifests.json ...]
```

The split excludes the three held-out films and Pepper&Carrot episode 6 when building the pools.
Keep a separate cut directory per set of source videos. Existing PNGs are reused by name after
verification. Use positive sampling intervals and sheet sizes. The review sheet font is
`segoeui.ttf` in `TEXT_MASK_FONTS` (default `C:/Windows/Fonts`).

The split and evaluation compare 48×27 grey thumbnails of the input at the host's chosen network
shape. A repeat in the text-free evaluation has a maximum difference strictly below 12 levels.
The split removes backgrounds within 30 levels of the text-free set, then assigns connected groups
of near-copies together across picture pools. Clip art is still split by name. A rebuilt split can
change membership. Keep the original lists for historical comparisons and use a fresh bank for a
changed split. Repack the evaluation set and score both checkpoints on that same set.

**5. Banks.**

```
python -I overlay_bank.py <bank> train 1500
BANK_KINDS=roll python -I overlay_bank.py <bank> train 1500
python -I overlay_bank.py <bank> test 150
<pymupdf python> -I logo_bank.py <simple-icons>/simple-icons-16.39.0.tgz <unpack-dir> <logos>
(training environment) MASK_OVERLAY_BANK=<bank>/test MASK_LOGO_BANK=<logos>/test python -I make_overlay_test.py <overlay-test> 100
```

`make_overlay_test.py` pastes with `full_synth.py`'s current constants (restyled overlays, a least mark
size). The overlay test in use was rendered with rcF27's recipe, so rendering it again gives other
pictures.

The roll kind was added after the other seven, and it was rendered from the split's own seed. Its
second command makes the bank the candidate was trained on: the font of every one of its 11,999
overlays is the one drawn again by the script. The test split and the overlay test (792 pictures) were
rendered before the title kind was redrawn. Running them again gives the same sub, short and lower
overlays but other title, vert and credit overlays, and adds opening and roll.

**6. Real titles.** The frames are the first 120 s and the last 300 s of each film at one frame a
second:

```
ffmpeg -t 120 -i <film> -vf fps=1 <dir>/<key>_head_%03d.png
ffmpeg -sseof -300 -i <film> -vf fps=1 <dir>/<key>_tail_%03d.png
```

`frames/` holds Sintel (`sintel`) and Spring (`spring`). `frames2/` holds the other five Blender films
(`bbb`, `charge`, `coffee`, `sprite`, `wingit`). `frames3/` holds the six films of `fetch_more.py` (`ed`,
`tos`, `cosmos`, `hero`, `dweebs`, `glass`). `frames2/` and `frames3/` were cut with
`fps=1,scale=1920:-2`.

```
python -I real_title_test.py frames test                                              # Sintel: 5 + 14
python -I real_title_test2.py test2 test frames2 frames -- find_a.jsonl find_b.jsonl    # the test: 54 + 46
python -I real_title_test2.py train4 empty frames3 -- train3src/find_c.jsonl train3src/find_d.jsonl   # training: 18 + 88
```

These commands run in `$TEXT_MASK_REAL_TITLES`. `real_title_test.py` writes `stats.json` there when it
is missing.

These scripts gave the inputs of the candidate's own round byte for byte on 1 December 2026: `pools.json`,
`test_groups.json`, the three real-title sets, `keep.json` of the drawings and the 'films' group.

### Training

`train.py` trains the whole-picture model with one recipe, round 5 of the live round of 2 December 2026.
Its shares are constants beside the owner's rulings: in `full_synth.py` (backgrounds, overlays, logos,
look-alikes and the free map), `synth.py` (`LEVEL_TILT`) and `train.py` (`REAL_BATCH`, `REAL_W`). The
free map is the synthetic data's "ignore" (owner 12-02, the three-label rule): flat tilted overlay lines,
level scene words with no board, the characters beside a brand mark, logos and marks fainter than
`FAINT_MIN` and see-through watermarks go to it, and no loss asks about its cells (their ink is still
ink). Only these variables remain:

| Variable | Meaning | Round 5 |
|---|---|---|
| `MASK_QUOTA` | `pools.json`: the balanced sampler, required. Shares are fixed per block instead of drawn independently: per 10 batches 6 are 16:9, 2 portrait and 2 other shapes; per 20 pictures the backgrounds are live 5, 3d 3, 2d 4, flat 3, dense 2 and real captions 3, and the text recipes none 4, subtitle 7, title 3, logo 4 and vertical 2. | `pools.json` |
| `MASK_OVERLAY_BANK` | The overlay bank's `train/`. It supplies a share of the subtitles (`BANK_SUB`), three quarters of the titles (titles, rolls, film credits and lower thirds), 60% of the vertical text, and the channel names beside marks. | bank `train/` |
| `MASK_OVERLAY_BANK_EXTRA` | A second bank's `train/` with the kinds `card`, `time` and `deco` (character cards, scene-change captions and decoration lines; `CARDS`, `TIMES`, `DECO`). | bank `20261202c/train` |
| `MASK_LOGO_BANK` | The logo bank's `train/`. 60% of the logo recipe pastes a mark near a corner (the whole mark is the logo mask), half the time with a channel name. | logos `train/` |
| `MASK_CLIPART_DIR` | The Openclipart PNGs with `keep.json`. They make 70% of the flat backgrounds (explainer scenes) and the dense drawings over film frames. | the Openclipart `png/` |
| `MASK_REAL_TITLES` | A folder in `real_title_test2.py`'s layout. A share (`REAL_TITLE_SHARE`) of the real-caption background slot is a real title frame, cut where half of its text is kept. | `train4/` |
| `MASK_REAL` | A folder of labelled real frames (see "Real frames" below). Each step also takes `REAL_BATCH` of its training frames; only the region and the units are asked about them. Unset: no real frames. | `real-frames-20261202` |
| `MASK_VRAM_GB` | Training memory stays below this many GB, so that it does not spill into shared memory and run three times slower. | `13` |

```
MASK_QUOTA=$TEXT_MASK_POOLS/pools.json MASK_OVERLAY_BANK=<bank>/train MASK_OVERLAY_BANK_EXTRA=<bank-20261202c>/train \
MASK_LOGO_BANK=<logos>/train MASK_CLIPART_DIR=<openclipart>/unpacked/usr/share/openclipart/png \
MASK_REAL_TITLES=$TEXT_MASK_REAL_TITLES/train4 MASK_REAL=<real-frames> MASK_VRAM_GB=13 \
  python -I train.py <runs>/<name> --steps 500 --batch 6 --workers 10 --seed 27 --init weights/text_mask_whole_lu27_step2000.pt --lr 3e-4 --blr 2.4e-5
```

The earlier rounds' commands (the band rounds, f2, h4, rcF27, lu27 and the round-2 to round-5 trials) are in
git history, commit ad279868e and before, and their measurements in RESULTS.md.

`train.py` sets no deterministic mode, so a new run gives other weights from the same pictures.
`fingerprint.py` shows that the pictures are the same: RESULTS.md has the lineage's values.

### Scoring (whole-picture model)

```
FP_NEW=1 FP_ALSO_BAND=1 python -I curve.py <checkpoint> <out>/<name>.json        # writes <name>-band.json too
python -I overlay_recall.py <checkpoint> <out>/<name>.json <overlay-test>        # <name>-overlay.json
python -I overlay_recall.py <checkpoint> <out>/real/<name>.json $TEXT_MASK_REAL_TITLES/test2
```

For the real-title test, copy `<name>.json` to
`real/` first, because `overlay_recall.py` writes its result beside the curve it reads. `curve.py`
measures the caption coverage of the study's dev and diag rows against false protection on the
text-free test set at nine cutoffs:

- **marked:** the share of frames with 500 or more protected pixels;
- **px/MP:** protected pixels per megapixel.

The headline is over the films, simpleshow and caminandes groups; px/MP is the mean of the three.
Rounds are compared at the cutoff where dev coverage is 98%, interpolated over the sorted dev values:

```
d = [r['dev'] for r in curve]; k = argsort(d); np.interp(98, d[k], [r[key] for r in curve][k])
```

`overlay_recall.py` takes that cutoff, rounded, for the overlay test and the real-title test. It
reports the share of label pixels protected per kind. 'tilted' is only reported: under the three-label
rule flat tilted overlay text is free to protect or not.

Two more scores use the host's protection (the greater of the text and corner logo masks at 38/255):

```
python -I live_test.py <checkpoint> <out>/<name>-live.json        # $TEXT_MASK_LIVE_TEST: frames dumped live, boxes.json
python -I real_score.py <checkpoint> <real frames> <out>/<name>-heldout.json
```

`live_test.py` scores the overlays boxed in frames dumped from a live stream (their glyphs protected,
torn or missed) and the protection outside every box. It reads the folder's `boxes.json`, which
`--prepare` writes from its `BOXES`: after changing `BOXES`, write `boxes.json` again. `real_score.py`
scores the held-out sources of the labelled real frames: positive-cell recall, units missed and hit,
false cells per frame, and the share of corner-logo cells protected.

### Real frames

Real frames teach the region what synthetic data could not (owner 12-02). The rule for every label,
real or synthetic, is in `apply_labels.py`'s docstring: positive, logo, ignore and negative.

```
python -I real_frames.py <clips> <frames>                    # frames from the owner's clips, one folder per source
python -I prelabel.py <frames> <checkpoint>                  # ink at the region grid, grid pictures for the labeller
# a labeller writes <frames>/_prelabel/labels/<source>.json: rough boxes in percent, by the rule
python -I apply_labels.py <frames> [source ...]              # label maps, check pictures, low_ink.json
```

`<frames>/_prelabel/split.json` holds whole sources out of training (`real_score.py` scores them). A
show the live test comes from must be held out. A positive box can only be positive where the prelabel
model saw ink: `low_ink.json` lists the positive boxes with little ink, to look at by eye.
`real_data.py` caches the bands and maps by the boxes and the files' states.


**500-step comparison.** A change is first trained for 500 steps from h4's step 6000 with the round's
environment, `--workers 10 --lr 3e-4 --blr 2.4e-5`, on seeds 27, 28 and 29. Each seed is scored with
`FP_NEW=1 FP_QUICK=2 FP_ALSO_BAND=1`, that is every second caption row and test frame, and against the
overlay and real-title tests. Two scorings run at a time, and only when no training runs. Rounds are
compared seed by seed at matched dev 98%. The spread between seeds of one recipe is as large as many
changes; round rc's px/MP was 296, 485 and 323. Only a full-length run is scored on every frame.

## Simple model

The owner's decision of 9 December 2026: one fixed structure (`simple.py`), and gaps are closed with data. It has one
output of three answers per network pixel (ground, text, line or decoration) and a training-only block output whose
target is derived from the text label. A host reads the text and line answers; a block is the cells that hold text
and their neighbours. It trains with `train2.py`'s loop, data and schedule, and the scorers written for `model2`
run on it through `simple.py run`. Its measured rounds are in [RESULTS.md](RESULTS.md), "Simple model".

Before reusing a synthetic bank, run `python bank.py verify <P1>/bank_l2/s27` for each seed folder.
This read-only scan checks the images, label archives and declared shapes. It cannot establish whether
the annotations are correct. A bank rendered by another code revision requires a fresh render or an
explicit `--other-code` after review.

For an interrupted run, repeat the training command with the original total step count and add
`--resume <out>/ckpt-500.pt` (substitute the desired checkpoint). The trainer compares the code hash,
data manifests, schedule and training settings. It restores the optimizer, generators and unfinished
loss averages. Keep the original output folder or use a new one. To reuse weights from a different
experiment or an older checkpoint without this metadata, choose a new output folder and use
`--warm-start <net.pt>`. The optimizer and schedule then start from step zero.

Outside data is named by `TEXT_MASK_P1` (the redesign's working folder: banks, tiers, the mixes and test banks),
`TEXT_MASK_RESEARCH` (the outside test sets and clips) and, for the depth cache, `TEXT_MASK_DEPTH_CODE` and
`TEXT_MASK_DEPTH_WEIGHTS`. The readers' verdicts and boxes are in `data/simple/`.

| File | Purpose |
|---|---|
| `simple.py` | The model, its loss, and the `train` and `run` entries. |
| `scoring_nets.py` | Validates checkpoint names and loads training checkpoints on CPU so optimizer state stays off the GPU. |
| `simple_bank.py` | Checks real-bank indices, applies shared label rules and writes the completed manifest. |
| `simple/teach_all.py` | Labels the real frames and stills with the teacher's answers. |
| `simple/teach_audit_sheets.py`, `simple/teach_mix.py` | The readers' audit sheets, and the training mix after the audit (`nl`: no item asks about lines). |
| `simple/scope_train_sheets.py`, `simple/scope_apply.py` | The scope sheets, and the scope applied to a bank: out-of-scope overlay text becomes ignore. |
| `simple/scope_split.py`, `simple/scope_no.py` | The out-of-scope test's pictures, and the final mix: whole out-of-scope stills are 'no', and no test picture trains (by content). |
| `simple/real_fit.py`, `simple/depth_cache.py`, `simple/depth_ring.py` | Held-out real frames: elements found and false area, and the same where the depth around the text varies. |
| `simple/score6.py`, `simple/real_host2.py` | The drawn test by element kind, and the host's rule on real frames. |
| `simple/scope_test.py` | Share of out-of-scope text still protected. |
| `simple/lines_test_prep.py`, `simple/lines_real_score.py` | The real-line test: frames, and the share of each boxed line found. |
| `simple/intro_scan.py` | Contact sheets of the clips, to look for a layout. |

```
python simple/teach_mix.py <P1>/teach_mix2_nl nl
python simple/scope_apply.py train <P1>/teach_mix2_nl <P1>/teach_mix2_sc
python simple/scope_no.py <P1>/teach_mix2_sc <P1>/teach_mix2_no
python simple/scope_apply.py held <P1>/real_bank_test_g <P1>/real_bank_test_sc2
python simple.py train <out> --bank <P1>/bank_l2 --steps 4800 --batch 23 --real <P1>/teach_mix2_no --real-n 6
python simple.py run simple/real_fit.py <P1>/real_bank_test_sc2 name=<net.pt> [...]
python simple.py run simple/depth_ring.py name=<net.pt> [...]
python simple.py run simple/scope_test.py name=<net.pt> [...]
python simple.py run simple/lines_real_score.py name=<net.pt> [...]
```

Use a distinct name for each checkpoint in a comparison. Paths may contain `=`. When building
a new mix, keep the original banks intact. The audit sheets highlight strokes at the training
threshold (`CUT`, currently 38 of 255). The reviews refer to item and element numbers, so check
the sheets again when source ordering or labels change. New manifests record the index digest,
review decisions and line policy as those stages run. They cannot detect edits to an individual
PNG or label archive made outside the pipeline. After a review change, rebuild the affected
stages into new folders before starting a new run.

An ignored stroke is written as `CUT // 2`: over 'no' and under the cut. A real-frame figure is fair only for
frames no training mix holds: `real_tier` is in the mix, so `real_host2.py`'s real part is a training figure for a
net trained with `--real`. In the line test only clips c23 and c24 are held out.

### Packaging the simple model

The packaged model is the simple model `weights/text_mask_simple_Aster45_161334d291f8.pt`:

```
<training python> -I export_simple.py <out-dir>
<modelopt python> -I convert.py <out-dir>
```

`export_simple.py` writes `text_mask.onnx` (FP32, input `band` 1x3xHxW RGB 0..1, output `maps` 1x2xHxW:
the text answer's probability, and the line answer's where a line is the likelier half). The host enlarges each
plane to the picture as `Simple.predict_native` does and protects a pixel where either reaches the cutoff;
[Host SBS pipeline](../../docs/host-sbs.md#text-mask) owns that. There is no weights file. To package: copy
the converted file into `src_assets/windows/assets/models/`, update the provenance file beside it and the pins
(the `text_mask` section of the Depth Coordinate V2 contract generator, its Python mirror and contract test, and
`tools/sbsbench/test_text_mask_model_asset.py`), raise the contract's schema, rebuild, and run the host's
`HostSbsTextMaskGpuTest` group with `SUNSHINE_TEXT_MASK_FIXTURE` set to the folder `export_simple.py` wrote.
`export.py` and the sections above describe the whole-picture model, which is no longer packaged.

The exported network's height and width are free. The host reads a picture at the one of `elements.SHAPES`
nearest its own shape, as training and scoring do (`net_size`; the contract lists the shapes as `picture_shapes`
and `test_text_mask_model_asset.py` holds the two lists together). The evaluation suite is 16:9 only:
`simple/host_shapes.py <build-dir> <work-dir>` runs the built host on one of its caption clips cut to 16:9, 4:3,
1:1, 3:4, 9:16 and 21:9 and compares the opacity the host drew with the checkpoint's mask at the same shape. Run it after a
change to the shapes, the engine's profiles or the passes around the network. Stretching every picture to 960x544 instead
was measured on the drawn test (letters found, own shape against stretched): 21:9 93 to 95%, 3.5:1 90 to 87%,
4:3 90 to 87%, 1:1 87 to 75%, 3:4 94 to 65%, 9:16 92 to 53%.
