# Text mask model: measured results

All numbers were measured from 29 November to 1 December 2026 on one machine (RTX 5080) with the
scripts in this folder. The band model's are at the host's cutoff of 38 of 255. The whole-picture
model's are at a matched cutoff ([below](#whole-picture-model)). "H52" is the released mask of the
earlier line-based chain, scored by the same script on the same frames. The meaning of each count is in
[README.md](README.md#scoring-band-model). Nothing here is a product guarantee; the owner's live judgement and
the open questions are in the [roadmap](../../docs/sbs-3d-roadmap.md).

## The band model packaged before the whole-picture model (round a19, step 12000)

The packaged model is now the [whole-picture model](#whole-picture-model); a19 is kept here as the
bottom-band model it replaced and the start of the whole-picture lineage. Its checkpoint, like a13's below
and rcF27's, was removed from `weights/` on 3 December 2026 and is in git history only.

| File | SHA-256 |
|---|---|
| `weights/text_mask_small_a19_step12000.pt` | `ef29ad16b4407eeed09d3fc03becb7d3a57e580bc61a149051c8d85c9336352b` |
| exported `text_mask.onnx` (FP32) | `d0fec2743c71fde9508c28926de4850cf0932761def71d45df9ca5adcb2e5b30` |
| packaged `text_mask_small_mixed_fp16_fp32io.onnx` | `6229be182a5815e1d50225e23c9f69b9b8ae800e6aebd41280327a291831e1a7` |
| packaged `text_mask_small_weights.bin` | `0752118d1e8b08a630723eaef5a1c4f46964d5c31eb90627c4261af113f96afa` |

Round a19 starts from a13 (kept in `weights/` as its starting point) and adds three things to its
recipe, measured on 30 November 2026:

- Bands of pictures narrower than 16:9, read as the host reads them: the bottom 8/27 of the
  picture, stretched to the 6:1 input (`MASK_ASPECT=.3`).
- Line drawings and flat illustration as 5% of the backgrounds (`MASK_DRAWN=.05`), whose strokes
  may be ink but stand in no text line (`MASK_DRAWN_ROLE=level`).
- Tilted text drawn by the angle the network sees (`MASK_TILT_INPUT=1`), so that "level" means the
  same in every picture shape.

How each was found is under [every round](#every-round). Against a13:

| Count | a13 | a19 |
|---|---|---|
| Line drawings without text, protected pixels in the 16:9 band (152 frames) | 445,746 on 66 frames | 130,370 on 46 frames |
| The same in a 9:16 picture's band | 55,359 | 16,569 |
| dev visible ink / gaps / closed | 98.04% / 25,615 / 695 | 98.11% / 21,588 / 781 |
| diag visible ink / gaps / closed | 98.37% / 2,861 / 83 | 98.40% / 2,749 / 89 |
| diag solid ink at 200 or more | 97.55% | 97.38% |
| dev blank frames, protected pixels (119 frames) | 143,570 | 134,985 |
| diag blank frames, protected pixels (52 frames) | 26,772 | 27,613 |
| moving 60-frame sequence, F1 / flips on stable ink | 94.58% / 1.98% | 94.46% / 2.13% |
| a line turned 4 degrees in a 16:9 picture | 93.5% | 94.9% |
| a level caption in a 9:16 picture | 90.4% | 97.6% |
| corner logos whole in the logo mask (of 120) / caption ink in the logo mask | 97 / 2,768 pixels | 94 / 678 pixels |

Small letters, HDR and compressed pictures (`small_test.py`, `robust_test.py`) are within a few
tenths of a point of a13 in every row.

### Line drawings

The training pictures of a13 were all frames of live-action video, and drawn explainer videos were
marked where their drawings stood in a row: feet, chairs, crowds, a tuk-tuk. A test set without
text was cut from seven Commons videos no round trains on (five Simpleshow Foundation explainers,
CC BY-SA; two Caminandes shorts, CC BY): a frame every 4 seconds, 152 of 185 kept after dropping by
eye every frame with text of any kind. Protected pixels in the band the host reads (16:9 frame; 4:3
and 1:1 the middle of it; 9:16 the middle enlarged to 1080x1920):

| Round | 16:9 | 4:3 | 1:1 | 9:16 |
|---|---|---|---|---|
| a13 | 445,746 | 326,376 | 175,435 | 55,359 |
| a15 (narrow bands) | 471,007 | 354,848 | 244,912 | 132,057 |
| a16 (+ 5% drawn backgrounds) | 269,743 | 183,434 | 92,668 | 40,184 |
| a17 (+ doodles in rows, filled, hatched) | 137,174 | 94,326 | 33,593 | 18,671 |
| a18 (+ drawings in no text line) | 120,332 | 83,977 | 28,400 | 16,104 |
| a19 (+ tilt by the network's angle) | 130,370 | 90,364 | 31,081 | 16,569 |

The drawn backgrounds: 58 text-free frames of six Commons films (Morevna Project episode 3 and
Pepper&Carrot episodes 3 and 6, CC BY and CC BY-SA; a Creative Commons whiteboard film, the WMO El
Nino explainer and the Ellen MacArthur Foundation's circular economy film, CC BY 3.0), and 600
pictures composed of Quick, Draw! doodles (Google, CC BY 4.0): 300 scattered, 300 with doodles of
60 to 170 px side by side in rows across the band's top edge, filled or hatched. None of them is in
the test set. Where the two parts of the mask stand on the test frames (cells of the 960x160 grid;
ink = the ink maps at 0.5 or more, row = the level-line region at 0.5 or more):

| Round | ink cells | row cells | both |
|---|---|---|---|
| a13 | 221,965 | 379,668 | 110,178 |
| a17 | 99,438 | 152,443 | 33,539 |
| a18 | 164,231 | 96,267 | 28,353 |
| a19 | 172,810 | 103,245 | 31,034 |

From a18 on the ink maps may mark a drawing's strokes and the level-line region says they are no
line of text. The test set was looked at to choose what to draw (rows, fills, hatching), so it is
no longer independent of these rounds.

### Tilted text in every picture shape

`tilt_test.py`, share of a line protected as it is turned; with `--shape` in the band of a narrower
picture as the host cuts it, by the line's angle in the picture:

| Picture, round | 0 | 4 | 6 | 8 | 12 | 20 |
|---|---|---|---|---|---|---|
| 16:9, a13 | 98.3% | 93.5% | 28.4% | 5.5% | 0.3% | 0.0% |
| 16:9, a18 | 98.1% | 86.3% | 24.1% | 8.3% | 2.5% | 0.3% |
| 16:9, a19 | 98.1% | 94.9% | 33.7% | 7.4% | 1.8% | 0.2% |
| 9:16, a13 | 90.4% | 88.9% | 88.2% | 87.6% | 76.9% | 16.2% |
| 9:16, a18 | 97.6% | 96.0% | 95.8% | 92.7% | 37.8% | 3.5% |
| 9:16, a19 | 97.6% | 96.4% | 96.6% | 96.0% | 83.0% | 8.7% |

A narrower picture's band is squashed more in height than in width, which flattens a slanted line:
8 degrees in a 9:16 picture reach the network as 2.5. Labelled by the angle in the picture, tilted
text in narrow bands taught the network that lines a few degrees off level are no text, also in
16:9 pictures; a control of the same training without narrow bands kept 93.5% at 4 degrees. a19
labels by the angle the network sees: 16:9 is back, and in a 9:16 picture a line up to about 12
degrees is taken for level, as a13 did.

### Other aspect ratios

`aspect_test.py`, captions in the band the host cuts (12 lines a cell, letters 2.2%, 3% and 4.5% of
the height, outlined and plain), share of the ink protected:

| Picture | a13 | a19 |
|---|---|---|
| 21:9, 2560x1080 | 96.6-99.9% | 96.0-99.9% |
| 16:9, 1920x1080 | 97.7-99.9% | 97.8-99.8% |
| 4:3, 1440x1080 | 98.2-99.9% | 98.4-99.9% |
| 1:1, 1080x1080 | 98.4-99.7% | 98.3-99.7% |
| 9:16, 1080x1920 | 94.1-98.6% | 94.1-99.6% |

### In the host

- The band the network reads (`host_sbs_text_mask_preprocess_cs.hlsl`) is the exact area mean of
  the host's rows for 1920x1080, 1440x1080, 1080x1080 and 1080x1920 pictures, the last three
  squashed more in height than in width (`HostSbsTextMaskGpuTest`, largest difference under 1e-5).
- The native pass against `Mask.predict`: on one real 3056x510 band with 101,585 protected
  pixels, largest difference 4 of 255 and no protect decision differs; on its middle 1128 columns,
  the band of a narrower picture, 95,011 protected pixels, largest difference 5 and 3 decisions
  differ (the fixtures `export.py` writes).

## The band model packaged before a19 (round a13, step 16000)

| File | SHA-256 |
|---|---|
| `weights/text_mask_small_a13_step16000.pt` | `681b035c0a68009cbe709f6c8bdc0738dcea527abb2d7124eb646af0a084a35a` |
| exported `text_mask.onnx` (FP32) | `4a51eab5d020b35c298fccc6e676247cd3b118ccf779b05b3608a0a815c41b9e` |
| packaged `text_mask_small_mixed_fp16_fp32io.onnx` | `68e5c66914c91461f6e4c75a55f796c74c7ee8b910914de9658a4f3a55a0d398` |
| packaged `text_mask_small_weights.bin` | `75c8847532afac749d0b3d04925dd8b5c87ab08c2a6d2e80b4db46b732e1b9e9` |

On 30 November 2026 the export and the conversion were run again from this folder and gave these
files byte for byte, and `evaluate.py`, `tilt_test.py` and `logo_eval.py` gave the numbers below
unchanged.

### Against H52

| Group | Model | Visible ink protected | Gaps protected | Gaps closed | Far pixels |
|---|---|---|---|---|---|
| dev (sources never fitted on) | H52 | 85.61% | 88,118 | 2,237 | 36,118 |
| | a13 | 98.04% | 25,615 | 695 | 66,029 |
| diag (52 diagnostic captions) | H52 | 98.24% | 10,564 | 850 | 1,408 |
| | a13 | 98.37% | 2,861 | 83 | 10,040 |
| fit (trained-on rows, a check only) | H52 | 82.60% | 25,900 | 975 | 2,254 |
| | a13 | 99.27% | 1,740 | 125 | 424 |

| Count | H52 | a13 |
|---|---|---|
| dev solid ink at 38 or more / at 200 or more | 88.99% / 84.46% | 99.61% / 93.94% |
| diag solid ink at 38 or more / at 200 or more | 98.78% / 90.28% | 99.64% / 97.55% |
| diag blank frames, protected pixels (52 frames; H52 on 48) | 39,794 | 26,772 |
| dev blank frames, protected pixels (H52 scored on 24 of the 119) | 1,501 on 24 | 54,762 on those 24; 143,570 on 119 |
| moving 60-frame sequence, F1 | not scored | 94.58% |
| the same, decisions that flip on stable ink | not scored | 1.98% |
| pixels the per-pixel head runs on (mean) | | 4.66% |

The dev blank frames are the one count where a13 is behind: those frames carry other level text
(titles, credits), which a13 marks and H52 did not. The owner's ruling is that other level text is
text.

Diagnostic captions by source (visible ink protected / gaps protected / gaps closed):

| Source | H52 | a13 |
|---|---|---|
| glasshalf | 98.99% / 342 / 36 | 97.54% / 199 / 9 |
| ibmlab | 99.24% / 278 / 12 | 98.69% / 91 / 12 |
| painter | 97.90% / 1,081 / 65 | 98.63% / 288 / 5 |
| rehearsal | 98.37% / 2,635 / 102 | 98.49% / 532 / 7 |
| spriteen | 96.59% / 52 / 6 | 99.05% / 83 / 2 |
| vorb | 91.29% / 4,803 / 222 | 96.68% / 1,628 / 46 |
| wikifunds | 99.74% / 1,373 / 407 | 98.46% / 40 / 2 |

Marked sites on the study's 36 real captures (sites protected, of all sites of that label):

| Label | Sites | H52 | a13 |
|---|---|---|---|
| fill | 299 | 287 | 299 |
| outline | 340 | 326 | 334 |
| thin fill | 63 | 63 | 63 |
| gap (should stay open) | 215 | 14 | 17 |
| background (should stay open) | 233 | 0 | 1 |

At 3840 wide, 7 of 10 marked gaps are closed by a13 (H52: 0): letters that large are coarse at the
network's 960x160 input. The three floor-carving frames once taken for a caption: 0 pixels for both.

### Cutoff

| Cutoff | dev visible / gaps / closed | diag visible / gaps / closed |
|---|---|---|
| 38 (the host's) | 98.04% / 25,615 / 695 | 98.37% / 2,861 / 83 |
| 30 | 98.43% / 33,948 / 958 | 98.64% / 3,488 / 99 |
| 24 | 98.73% / 43,351 / 1,291 | 98.86% / 4,111 / 121 |
| 20 | 98.92% / 52,160 / 1,523 | 99.01% / 4,649 / 131 |
| 16 | 99.10% / 64,544 / 1,899 | 99.16% / 5,416 / 156 |
| 12 | 99.29% / 83,695 / 2,525 | 99.32% / 6,584 / 192 |

A cutoff of 30 keeps both gap counts under half of H52's. The owner kept 38.

### Tilted text

Share of a line's ink protected as the line is turned (`tilt_test.py`):

| Angle | 0 | 2 | 4 | 6 | 8 | 12 | 20 | 35 | 50 |
|---|---|---|---|---|---|---|---|---|---|
| a13 | 98.3% | 98.4% | 93.5% | 28.4% | 5.5% | 0.3% | 0.0% | 0.0% | 0.0% |

A line is on or off as a whole; between 4 and 8 degrees it goes from one to the other.

### Small letters

Level captions of fixed letter heights over caption-free frames, 24 lines per row
(`small_test.py`). Share of their ink protected with the band at the network's 960x160, and, as a
trial the model was not trained for, at 1920x320:

| Letter height | Style | At 960x160 | At 1920x320 |
|---|---|---|---|
| 14 px at 1920 wide | outlined / plain | 94.9% / 94.0% | 99.1% / 98.1% |
| 18 px at 1920 wide | outlined / plain | 95.2% / 96.9% | 98.8% / 98.4% |
| 24 px at 1920 wide | outlined / plain | 98.9% / 98.7% | 99.5% / 99.7% |
| 32 px at 1920 wide | outlined / plain | 99.5% / 99.7% | 99.6% / 99.5% |
| 48 px at 1920 wide | outlined / plain | 99.8% / 99.5% | 99.7% / 99.6% |
| 24 px at 3840 wide | outlined / plain | 90.8% / 99.5% | 99.2% / 99.8% |
| 32 px at 3840 wide | outlined / plain | 94.2% / 97.3% | 99.6% / 98.2% |
| 40 px at 3840 wide | outlined / plain | 98.3% / 99.2% | 99.7% / 99.8% |
| 56 px at 3840 wide | outlined / plain | 99.6% / 97.2% | 99.8% / 99.7% |
| 96 px at 3840 wide | outlined / plain | 99.8% / 97.7% | 99.9% / 99.2% |

The 960x160 input holds down to letters of about 24 px at 1920 wide and 40 px at 3840 wide;
smaller letters lose 4 to 9 points.

### Other aspect ratios

The host reads the bottom rows of the analysed picture: a sixth of its width, and at least 8/27
of its height (the share of a 16:9 picture); a band whose rows follow from the height is stretched
to the network's 6:1 input. Before that rule the band was a sixth of the width alone. a13
(`aspect_test.py`, 12 lines a cell, centred between 75% and 93% of the height, letters 2.2%, 3% and
4.5% of the height, outlined and plain), share of the ink protected:

| Picture | Band before (share of height) | Before | Stretched |
|---|---|---|---|
| 21:9, 2560x1080 | 40% | 96.6-99.9% | unchanged |
| 16:9, 1920x1080 | 30% | 97.7-99.9% | unchanged |
| 4:3, 1440x1080 | 22% | 70.0-94.4% | 98.2-99.9% |
| 1:1, 1080x1080 | 17% | 22.8-81.0% | 98.4-99.7% |
| 9:16, 1080x1920 | 9% | 2.0-30.6% | 94.1-98.6% |
| 16:9, 854x480 | 30% | 96.1-99.7% | unchanged |

What the narrower pictures lost before was captions above their short band. Fitting the band into
the 6:1 input in the middle of a strip of black instead of stretching it was measured too
(95.9-99.9%) and not kept: a corner logo then stands away from the input's corner, where the logo
mask looks for it. A smooth enlargement of a band narrower than 960 gained at most one point and is
not used. Captions placed higher than 70% of a portrait picture's height were not measured.

### HDR and compressed pictures

The 52 diagnostic captions changed before the model sees them, labels kept (`robust_test.py`):

| What the model sees | Visible ink | Solid at 200+ | Gaps | Closed | Blank-frame pixels |
|---|---|---|---|---|---|
| as it is | 98.37% | 97.55% | 2,861 | 83 | 26,772 |
| HDR desktop, SDR white 80 nits | 97.94% | 97.11% | 2,886 | 101 | 21,927 |
| HDR desktop, SDR white 200 nits | 97.42% | 97.33% | 2,971 | 117 | 30,389 |
| HDR desktop, SDR white 300 nits | 97.02% | 97.24% | 2,942 | 112 | 37,177 |
| HDR desktop, SDR white 480 nits | 96.45% | 96.91% | 2,974 | 109 | 45,134 |
| JPEG quality 40 | 98.32% | 96.19% | 6,425 | 145 | 22,985 |
| JPEG quality 20 | 98.18% | 95.03% | 9,719 | 284 | 18,501 |
| JPEG quality 10 | 97.67% | 93.27% | 14,580 | 362 | 20,214 |
| half size, enlarged | 98.99% | 95.13% | 13,780 | 278 | 24,025 |
| half size, enlarged, JPEG 30 | 98.86% | 94.28% | 18,436 | 485 | 19,471 |

A bright HDR desktop costs one to two points of visible ink. Compression and enlargement keep the
ink but fatten it into the gaps. Training on such pictures (round a15g) did not change this
noticeably.

### Logo mask

The network also writes a mask for corner logos. The host does not read it (owner's ruling).

- 120 generated corner logos the training never saw: 97.7% of their pixels in the logo mask, 97 of
  them whole (90% or more); 1.1% leak into the text mask.
- The same marks away from the corners: 10.1% in the logo mask, 10.4% in the text mask.
- A real player logo: whole in the logo mask, nothing in the text mask.
- Scene graphics at the side of the picture are taken as logo candidates (cloud curls 44,081
  pixels, a silhouette and button 40,450, corner ornaments 15,184). A host that reads this mask
  must add the owner's second condition, "the pixels do not change".

### In the host

- The native pass (`host_sbs_text_mask_cs.hlsl`) against `Mask.predict` on one real 3056x510
  band with 102,294 protected pixels: largest difference 3 of 255, 4 protect decisions differ
  (`HostSbsTextMaskGpuTest`, with the fixture `export.py` writes).
- First live session (29 November 2026, 4K capture, diagnostics on): the network takes 1.61 ms
  beside a 4.25 ms depth pass, the whole depth job 4.40 ms; the four passes behind it take at most
  0.26 ms.
- The coarse part alone as a TensorRT engine: 0.50 ms.

## Every round

Scored with `evaluate.py` at the last step of each round. Rows a3, a3c and a15p were stopped early
and never scored.

| Round | Diag visible | Diag gaps | Diag closed | Diag solid at 200+ | Dev visible | Dev gaps | Diag blank pixels | Flips |
|---|---|---|---|---|---|---|---|---|
| H52 (released) | 98.24% | 10,564 | 850 | 90.28% | 85.61% | 88,118 | 39,794 | |
| a1 | 99.33% | 15,773 | 1,335 | | 98.95% | 120,032 | 57,319 | |
| a2 | 98.29% | 3,405 | 94 | | 96.56% | 22,171 | 33,853 | 2.30% |
| a4 | 98.36% | 2,809 | 70 | | 97.82% | 74,423 | 94,412 | 2.34% |
| a4c | 98.47% | 3,282 | 64 | | 97.71% | 80,581 | 93,666 | 2.26% |
| a5 | 95.70% | 3,207 | 92 | | 94.72% | 25,769 | 35,930 | 4.17% |
| a5p | 95.40% | 3,350 | 102 | | 94.58% | 26,873 | 72,349 | 4.66% |
| a6 | 98.35% | 3,178 | 80 | 96.53% | 97.76% | 21,422 | 49,428 | 2.40% |
| a7 | 98.15% | 2,136 | 59 | 95.40% | 97.64% | 18,289 | 80,503 | 2.51% |
| a8 | 98.52% | 2,939 | 63 | 97.84% | 98.17% | 27,722 | 175,577 | 2.36% |
| a9 | 98.41% | 2,941 | 82 | 97.63% | 97.96% | 23,630 | 75,316 | 2.38% |
| a9L | 98.53% | 3,108 | 88 | 97.68% | 98.16% | 28,105 | 236,042 | 2.30% |
| a10 | 98.45% | 2,986 | 87 | 97.65% | 98.40% | 38,957 | 151,193 | 2.26% |
| a11 | 98.35% | 2,958 | 100 | 97.56% | 97.75% | 24,692 | 35,659 | 2.26% |
| a12 | 98.37% | 2,847 | 89 | 97.45% | 98.18% | 25,735 | 32,389 | 2.16% |
| a13 (packaged before a19) | 98.37% | 2,861 | 83 | 97.55% | 98.04% | 25,615 | 26,772 | 1.98% |
| a14c | 98.17% | 2,382 | 84 | 93.71% | 98.24% | 63,020 | 34,552 | 1.71% |
| a14s | 98.17% | 3,935 | 150 | 90.58% | 97.97% | 82,979 | 35,002 | 1.66% |
| a15g | 98.12% | 2,842 | 103 | 96.86% | 98.02% | 21,788 | 31,596 | 2.05% |
| a15m | 98.25% | 2,436 | 102 | 97.13% | 98.07% | 21,675 | 25,376 | 2.15% |
| a15bn | 98.28% | 3,556 | 123 | 97.42% | 97.94% | 27,254 | 37,792 | 2.12% |
| a14 | 98.36% | 2,765 | 93 | 97.28% | 98.10% | 23,240 | 35,245 | 2.06% |
| a15 | 98.39% | 2,781 | 86 | 97.48% | 97.96% | 22,093 | 30,919 | 2.06% |
| a16 | 98.40% | 2,771 | 91 | 97.42% | 98.12% | 21,341 | 29,189 | 2.14% |
| a17 | 98.40% | 2,760 | 91 | 97.28% | 98.09% | 21,096 | 26,320 | 2.16% |
| a18 | 98.41% | 2,774 | 93 | 97.37% | 98.11% | 21,216 | 26,317 | 2.14% |
| **a19 (packaged until the whole-picture model)** | 98.40% | 2,749 | 89 | 97.38% | 98.11% | 21,588 | 27,613 | 2.13% |

Tilt test by round (share protected at 0, 4, 6, 8, 12 and 20 degrees):

| Round | Tilt rule | 0 | 4 | 6 | 8 | 12 | 20 |
|---|---|---|---|---|---|---|---|
| a6 | tilted text is picture | 96.2% | 90.5% | 68.1% | 44.9% | 24.3% | 13.9% |
| a7 | the same | 96.6% | 65.5% | 24.1% | 12.5% | 6.8% | 2.2% |
| a9 | the same | 96.7% | 93.1% | 50.9% | 27.6% | 18.6% | 11.0% |
| a10 | every angle is ink | 98.3% | 98.4% | 98.3% | 97.8% | 97.8% | 98.0% |
| a11 | ink at every angle, level-line region | 98.0% | 93.9% | 34.8% | 8.1% | 1.1% | 0.0% |
| a12 | the same, wider region | 98.4% | 95.2% | 43.2% | 13.1% | 2.9% | 0.2% |
| a13 | the same, with the logo mask | 98.3% | 93.5% | 28.4% | 5.5% | 0.3% | 0.0% |
| a14c | the same | 98.8% | 94.5% | 22.5% | 2.2% | 0.6% | 0.1% |
| a14c, aspect control | the same | 97.8% | 93.5% | 26.3% | 4.6% | 0.7% | 0.1% |
| a14 | the same, narrow bands | 98.0% | 90.1% | 24.9% | 4.2% | 1.6% | 1.0% |
| a15 | the same | 97.8% | 88.0% | 22.0% | 3.3% | 1.1% | 0.3% |
| a16 | the same, drawn backgrounds | 98.1% | 83.2% | 22.0% | 6.8% | 2.5% | 0.3% |
| a17 | the same | 98.1% | 85.0% | 23.8% | 8.5% | 2.6% | 0.3% |
| a18 | the same | 98.1% | 86.3% | 24.1% | 8.3% | 2.5% | 0.3% |
| a19 | tilt by the network's angle | 98.1% | 94.9% | 33.7% | 7.4% | 1.8% | 0.2% |

### What each round tried, and what was learned

How the rounds of the kept chain were run is in [README.md](README.md#training). The side rounds:

| Round | From | Steps | Switches | Tried | Outcome |
|---|---|---|---|---|---|
| a1 | backbone | 12000 | | First model: coarse ink bounds and a bounded per-pixel head | Protects more ink than H52 but closes more gaps: 677 of the 1,222 background frames carried text of their own and were labelled "no ink". |
| a2 | a1 | 16000 | | Backgrounds without their own text | Gaps fall to a third of H52's. |
| a3, a3c | a2 | stopped | a3c: `MASK_LANGS` zh, en, ja only | First label-rule trial, with and without Korean, Russian and Thai | Stopped early; repeated as a4 and a4c. |
| a4, a4c | a2 | 12000 | a4c: zh, en, ja only | Label = the full authored alpha of real glyphs, also on black bars | Withdrawn: the model drew outlines that are not in the picture (dev gaps 74k to 81k). The extra scripts made no difference either way and stay in. |
| a5, a5p | a2 | 12000 | `MASK_TILT=neg` / `pos` | Label gated per pixel by visibility | Withdrawn: seams cut through strokes (visible ink 95%, flips 4%). The rule in use drops only ink that cannot be seen at all, after closing the visible map. |
| a6 | a2 | 16000 | `MASK_TILT=neg` | Tilted text as picture; all-ink cells weighted and stroke cores sampled | Grey cores inside wide strokes fixed (solid ink at 200+: 96.5%). Tilted text is left out only when the line is long. |
| a7, a8 | a6, a7 | 14000 | `MASK_TILT=neg` | Icons and logos in the training pictures | Not kept: the model starts protecting scene graphics (blank pixels 80k and 176k). |
| a9 | a6 | 14000 | `MASK_TILT=neg MASK_LOGO=0` | Text only, second background filter | The text-only base of the later rounds. |
| a9L | a6 | 14000 | `MASK_TILT=neg MASK_LOGO=.2` | Logos only near a corner | Not kept: scene graphics again (blank pixels 236k). Logos need their own mask. |
| a10 | a9 | 16000 | `MASK_TILT=pos MASK_LOGO=0` | Text at every angle is ink | Tilted text protected at every angle, but scene objects too (flowers on a vine 1k to 46k pixels, a necklace and microphone 4k to 46k; dev gaps 39k). |
| a11 | a10 | 16000 | `MASK_TILT=both MASK_LOGO=0` | Ink at every angle and a region of level lines, multiplied inside the network | Tilted lines go on or off as a whole, scene objects 0 pixels, level captions as a9. |
| a12 | a11 | 8000 | the same | Region reaches two cells further along the line | Cuts at a line's start fall from 0.08% to 0.03% of visible ink. |
| a13 | a12 | 16000 | `MASK_TILT=both MASK_LOGO=.25` | Second mask for corner logos; text inside a logo belongs to the logo | Text mask unchanged, fewest blank pixels and flips. Packaged. |
| a14c | a13 | 12000 | `MASK_PAIR=1` (twin on another picture), HDR and compression pictures | Consistency between twins | Flips fall to 1.71% but cores grey out (solid at 200+: 93.7%) and dev gaps rise to 63k. Not kept. |
| a14s | a13 | 12000 | the same and `MASK_SLIM=1` | Slimmer decoder | Worse again, for 0.497 to 0.438 ms. The time is in the backbone; the decoder stays as it is (owner's ruling). |
| a15g | a13 | 12000 | `MASK_AUG=1` | HDR and compression pictures alone | Level with a13; so the damage in a14c came from the twins. |
| a15m | a13 | 12000 | `MASK_PAIR=1 MASK_AUG=0 MASK_TWIN=shift` | Twin = the same picture moved a few pixels | Harmless, gaps a little lower, flips not lower (2.15%). |
| a15p | a13 | stopped | `MASK_PAIR=1 MASK_AUG=0` | Twin on another picture, alone | Stopped at step 5000 when the twin rule changed. |
| a15bn | a13 | 12000 | `MASK_AUG=1 MASK_BN=1` | Train the backbone's batch normalization (the publisher's fine-tunable weights) | No gain over a15g; the fused backbone stays. |
| a14 | a13 | 12000 | `MASK_ASPECT=.3` (4:3, 1:1, 9:16), seed 14 | Bands of narrower pictures, stretched as the host does | 9:16 captions 95-99.6% in the host's band; diag blank pixels 35k; 4-degree tilt 90.1%. |
| a14c, aspect control | a13 | 12000 | `MASK_ASPECT=0`, seed 14 | The same training without narrow bands, run in the folder of the pair round above and replacing its checkpoints (that round's scores are from before) | Restarting the training alone moves blank pixels on a few graphic frames by tens of thousands; tilt as a13 (93.5%). |
| a15 | a13 | 12000 | `MASK_ASPECT=.3`, any shape from 9:16 to 16:9, real captions cut to 4:3-16:10, seed 15 | Narrow bands, closer to a13 | The base of the next rounds; 4-degree tilt 88.0%; line drawings as bad as a13. |
| a16 | a13 | 12000 | a15 and `MASK_DRAWN=.05` | Line drawings and flat illustration as 5% of the backgrounds | Line drawings 40% fewer protected pixels. |
| a17 | a13 | 12000 | the same, 300 more doodle pictures | Doodles in rows, filled and hatched | Line drawings 69% fewer protected pixels than a13. |
| a18 | a13 | 12000 | a17 and `MASK_DRAWN_ROLE=level` | A drawing's strokes may be ink; only the level-line region must say no (owner's rule) | Level-line cells on drawings 37% fewer than a17; line drawings 73% fewer protected pixels than a13. |
| a19 | a13 | 12000 | a18 and `MASK_TILT_INPUT=1` | Tilted text drawn by the angle the network sees | 16:9 tilt back to 94.9%; the rest as a18. Packaged. |

Across all rounds the flips on stable ink stay between 2.0% and 2.3% unless ink quality is given
up for them.

## Whole-picture model

This section covers the network that reads the whole picture at 960x544 ([README.md](README.md#whole-picture-model)).
Everything in it was measured on 1 December 2026. The candidate is **round rcF27 at step 1000**,
chosen by the owner on 1 December 2026, and it is the packaged model.

| File | SHA-256 |
|---|---|
| `step-1000.pt` of run `claude-rcF27` (the candidate) | `38195ee111db79b35aadff62c5c0fbc6013caf8bd0dcda311d0c17601a5102c6` |
| `step-6000.pt` of run `claude-h4` (its start) | `ac507db81e73fdaa06d95299d8cbeed8e0259d9c242c53191f4b3dec531b1429` |
| `step-12000.pt` of run `claude-f2` (h4's start) | `2c4b88a0e68eae3d7dea7a79764c0f392abe87be71565f0d274d0ef7c03391c5` |

`fingerprint.py 40` under each round's environment:

| Round | Data, first 40 items | Model |
|---|---|---|
| f2 | `c1b47061...256b68b0` | |
| h4 | `c1a76d02...50c3cf5c` | |
| rcF27 | `acfaa0f2...1cf01ecd` | `8cabaaa5...631142d0` (the candidate) |

These values were the same before and after the unused switches were taken out of the training code.
They were the same again for rcF27 with the scripts in this folder, and with the eight switches that
`MASK_QUOTA` does not read left out of its environment.

Round 5 (lu27 step 2000 and the real frames): data `d40afaee...e6848d`, lu27 `d37dc11c...085393`, the same
before and after the 3 December 2026 clean-up that fixed the round-5 recipe in the code (run19.sh's folders
only); 100 training steps of the old and the new code gave the same losses. The review fixes of the same day
(a brand mark is no longer text ink; a font corner logo's unit is its whole mark) change the data to
`4854dd43...17587e`.

How each number is measured is in [README.md](README.md#scoring-whole-picture-model). In short:

- Every count is taken at the cutoff where the study's dev caption coverage is 98%.
- **px/MP** is protected pixels per megapixel on text-free frames. The headline is the mean of the films,
  simpleshow and caminandes groups. **band** is the same headline with protection counted only in the
  host's bottom band.
- The 'new' groups are the held-out pools of `build_pools.py`.
- The overlay test gives the share of each kind's label protected. For 'tilted' it is the share
  wrongly protected.
- The real-title test has 54 frames of text over a picture ("scene") and 46 of text on black ("dark").

### Full-length runs

Seed 27, every test frame. h4 is the start of every round below. crF27 is round cr's recipe and rcF27 is
round rc's, both trained on a 6000-step schedule. smF27 is rcF27's run with the network's input at
768x448, stopped at step 1000.

False protection, px/MP, and the dev-98% cutoff:

| Checkpoint | Headline | Marked | Band | films | simpleshow | caminandes | new 3d | new 2d | new dense | new 2d-scene | Cutoff |
|---|---|---|---|---|---|---|---|---|---|---|---|
| h4, step 6000 | 850 | 21.0% | 320 | 1,715 | 605 | 229 | 60 | 11,342 | 4,587 | 5,900 | 43 |
| crF27, step 6000 | 331 | 24.0% | 212 | 197 | 434 | 363 | 53 | 3,533 | 1,726 | 3,080 | 41 |
| **rcF27, step 1000 (candidate)** | 403 | 19.4% | 171 | 184 | 756 | 268 | 40 | 4,333 | 1,800 | 2,881 | 40 |
| rcF27, step 2000 | 669 | 28.7% | 397 | 197 | 1,312 | 500 | 85 | 6,718 | 3,021 | 4,568 | 24 |
| rcF27, step 3000 | 573 | 25.7% | 350 | 177 | 1,251 | 289 | 47 | 5,100 | 2,308 | 4,190 | 32 |
| rcF27, step 4000 | 518 | 26.7% | 313 | 229 | 879 | 447 | 85 | 6,503 | 3,248 | 5,166 | 29 |
| rcF27, step 5000 | 488 | 25.3% | 327 | 254 | 673 | 535 | 80 | 4,944 | 2,187 | 4,115 | 26 |
| rcF27, step 6000 | 530 | 26.9% | 336 | 317 | 723 | 549 | 98 | 5,454 | 2,560 | 4,629 | 27 |
| smF27 (768x448), step 1000 | 1,176 | 37.0% | 493 | 548 | 2,066 | 914 | 192 | 10,609 | 4,209 | 6,788 | 38 |

Overlay test and real-title test:

| Checkpoint | sub | short | lower | title | vert | credit | mark | tilted | real scene | real dark |
|---|---|---|---|---|---|---|---|---|---|---|
| h4, step 6000 | 97.8% | 96.1% | 94.9% | 87.2% | 93.2% | 69.2% | 76.6% | 13.4% | 85.2% | 90.7% |
| crF27, step 6000 | 98.3% | 98.4% | 98.7% | 87.4% | 98.3% | 76.9% | 84.3% | 13.4% | 80.5% | 93.3% |
| **rcF27, step 1000 (candidate)** | 98.4% | 99.1% | 98.7% | 86.8% | 97.5% | 76.9% | 85.5% | 12.9% | 88.9% | 95.6% |
| rcF27, step 2000 | 98.6% | 99.1% | 99.2% | 89.3% | 98.6% | 79.8% | 87.6% | 19.7% | 89.8% | 95.9% |
| rcF27, step 3000 | 98.9% | 99.0% | 98.7% | 90.5% | 98.6% | 78.1% | 86.5% | 18.5% | 89.4% | 96.0% |
| rcF27, step 4000 | 98.7% | 99.0% | 98.9% | 90.7% | 98.9% | 79.2% | 85.5% | 17.3% | 89.4% | 95.8% |
| rcF27, step 5000 | 98.7% | 98.9% | 99.2% | 89.7% | 98.9% | 80.7% | 89.0% | 16.3% | 89.2% | 95.8% |
| rcF27, step 6000 | 98.7% | 98.9% | 99.2% | 90.0% | 98.9% | 80.8% | 88.1% | 15.9% | 89.3% | 95.8% |
| smF27 (768x448), step 1000 | 98.3% | 99.1% | 96.9% | 87.4% | 98.0% | 76.7% | 85.5% | 22.3% | 91.2% | 96.2% |

At step 1000 rcF27 has the lowest marked share and band of its run, and the real-title coverage of
step 6000. Later steps protect a little more title and credit ink for 85 to 266 more px/MP. The doodle
groups, scored as errors (`FP_DOODLES=1`), give 1,119 px/MP for rows and 824 for columns at the
candidate's step 1000, and 2,516 and 1,603 for smF27.

### 500-step rounds

Each round is trained for 500 steps from h4 on seeds 27, 28 and 29 and scored on every second caption
row and test frame (`FP_QUICK=2`). The values are means of the three seeds, and the headline's range over
the seeds is in brackets. The spread between seeds is as large as many of the changes, so rounds are
compared seed by seed. These numbers are not on the same frames as the full-length runs above.

| Round | What changed | Outcome |
|---|---|---|
| v | Independent draws: h4's recipe with more picture shapes, Openclipart explainer scenes, dense drawings, scene text, decorative titles, and the Blender frames and mined pictures as hard backgrounds (`MASK_HARD=.3`) | The base of q. |
| q | The same data through the balanced sampler (`MASK_QUOTA`), with pools split by source from the new held-out groups | Kept: px/MP 486 to 363, band 230 to 148. |
| bk | Overlays rendered by libass and brand marks (`MASK_OVERLAY_BANK`, `MASK_LOGO_BANK`) | Kept: px/MP 275. Titles fall (overlay test 89% to 85%, real scene 86% to 77%). |
| tf | Level scene text always on a board; titles bigger and dressed; half the title recipe from the bank | Kept; real scene 78%. |
| oc | Film credits over the picture (bank kind opening); half the subtitles from the bank | Kept; real scene 79%. |
| wf | The train bank also in the common Windows faces; a third of the subtitles from the bank (`MASK_BANK_SUB=.3`) | Kept; px/MP 268. |
| cr | End-credit blocks (bank kind roll) in the title recipe | Real titles 81% / 89% for px/MP 346. The owner chose its recipe for the first full-length run, crF27. |
| bd | The broad bank: 833 decorative Google Fonts families and gradient or texture fills | Not kept: px/MP 434 for no clear gain. The candidate's bank has neither. |
| rt | bd plus the real titles of six more films (labels from boxes, Otsu or text on black) as 35% of the real-caption slot | Real titles up to 89% / 96%, but px/MP 665. Not kept. |
| rc | cr plus those real titles labelled by their boxes only (`train4`), as 15% of the slot | Real titles 88% / 95% at px/MP 368, close to cr. Its recipe is rcF27's. |
| rp | rc plus repeated drawings of the scene (bands, ribbons, wallpapers) as picture | Not kept: px/MP 467, real scene 84%. |
| ra | rc plus the words of scene graphics and text written on the picture's surface as picture, and gentler repeated drawings | Not kept: px/MP 458, title 77%. With the doodle groups scored, rows and columns were 464 and 716 px/MP (rc: 575 and 535). |

The rounds before q drew every choice independently. Rounds bk to wf were trained on earlier states of
the bank, which was rendered again as kinds and faces were added; from cr on they read the bank of
README.md. The switches that only v's base and rounds bd, rp and ra used have been removed from the code.

False protection, px/MP:

| Round | Headline (seeds) | Marked | Band | films | simpleshow | caminandes | new 3d | new 2d | new dense | new 2d-scene |
|---|---|---|---|---|---|---|---|---|---|---|
| v | 486 (432-564) | 28.6% | 230 | 285 | 1,016 | 156 | 61 | 10,851 | 3,460 | 5,784 |
| q | 363 (291-409) | 23.5% | 148 | 289 | 629 | 170 | 53 | 14,000 | 4,705 | 5,697 |
| bk | 275 (212-393) | 21.1% | 162 | 225 | 505 | 94 | 25 | 6,406 | 1,122 | 2,566 |
| tf | 281 (192-398) | 21.5% | 159 | 231 | 517 | 95 | 27 | 6,794 | 1,321 | 2,640 |
| oc | 291 (224-382) | 21.5% | 157 | 223 | 556 | 93 | 29 | 6,795 | 1,409 | 2,676 |
| wf | 268 (200-396) | 20.7% | 152 | 231 | 472 | 101 | 29 | 6,762 | 1,354 | 2,613 |
| cr | 346 (280-466) | 21.2% | 162 | 237 | 691 | 110 | 39 | 7,412 | 1,794 | 3,075 |
| bd | 434 (311-582) | 24.8% | 190 | 260 | 909 | 133 | 46 | 7,555 | 2,101 | 3,247 |
| rt | 665 (470-882) | 31.0% | 277 | 374 | 1,410 | 212 | 87 | 11,159 | 3,577 | 4,803 |
| rc | 368 (296-485) | 23.2% | 175 | 258 | 724 | 123 | 47 | 8,897 | 2,256 | 3,372 |
| rp | 467 (443-485) | 29.3% | 231 | 348 | 867 | 185 | 72 | 6,282 | 1,932 | 3,326 |
| ra | 458 (364-510) | 23.9% | 212 | 343 | 885 | 147 | 68 | 8,098 | 2,220 | 3,449 |

Overlay test and real-title test:

| Round | sub | short | lower | title | vert | credit | mark | tilted | real scene | real dark |
|---|---|---|---|---|---|---|---|---|---|---|
| v | 98.5% | 98.3% | 95.1% | 89.0% | 94.7% | 68.9% | 79.8% | 19.1% | 83.2% | 89.5% |
| q | 98.5% | 97.3% | 95.1% | 88.7% | 93.1% | 69.0% | 77.9% | 13.5% | 85.6% | 91.3% |
| bk | 98.4% | 97.3% | 97.5% | 84.7% | 97.3% | 72.3% | 81.6% | 15.7% | 76.5% | 84.7% |
| tf | 98.1% | 97.8% | 96.9% | 84.8% | 97.2% | 70.4% | 82.0% | 15.5% | 78.1% | 86.9% |
| oc | 98.0% | 97.7% | 96.5% | 84.8% | 97.0% | 70.0% | 81.8% | 15.2% | 79.1% | 86.7% |
| wf | 97.9% | 97.5% | 96.3% | 85.0% | 96.7% | 69.4% | 82.3% | 14.8% | 79.2% | 86.6% |
| cr | 97.9% | 97.7% | 96.6% | 84.6% | 96.7% | 70.4% | 82.5% | 15.5% | 81.0% | 89.2% |
| bd | 97.8% | 98.0% | 96.7% | 85.3% | 96.6% | 70.8% | 81.8% | 16.7% | 81.5% | 89.5% |
| rt | 98.7% | 98.7% | 97.7% | 87.6% | 97.8% | 75.6% | 85.1% | 19.5% | 89.2% | 95.9% |
| rc | 98.1% | 98.0% | 97.0% | 84.8% | 97.1% | 72.4% | 83.7% | 15.5% | 88.0% | 95.4% |
| rp | 98.3% | 98.3% | 97.0% | 84.0% | 97.5% | 72.2% | 82.1% | 17.5% | 84.4% | 95.4% |
| ra | 97.1% | 97.5% | 96.7% | 76.6% | 97.8% | 72.9% | 83.2% | 16.7% | 84.9% | 95.3% |

### The first live test and round lw (2 December 2026)

The owner's first live test of rcF27 step 1000 (a short drama in a browser, 4K HDR) found glyphs torn between
the text plane and the scene, and marks in the corners held at the plane. Four Dump 3D frames became the live
test (`live_test.py`; the frames stay outside the repository). The host's mask equalled the model's on them (0.1
to 0.4% of the protected pixels differ, at edges). Where the text was torn or missed, the model saw the ink but
not the line or column it stands in:

| Place | Protected | Ink (hi) | Row region | Column region |
|---|---|---|---|---|
| a subtitle | 100% | 0.98 | 1.00 | 0.00 |
| 三 of 三日后 | 49% | 0.84 | 0.23 | 0.00 |
| 阿 of a vertical name card | 46% | 0.87 | 0.18 | 0.06 |
| 狸 of that name | 0% | 0.64 | 0.06 | 0.02 |
| the card's role column | 39% | 0.53 | 0.04 | 0.31 |
| the card's divider line | 0% | 0.13 | 0.05 | 0.02 |

The corner marks came from the logo branch: a star in the sky and the strokes of a flag's character touching the
channel's logo. Round lw adds character cards, scene-change captions and see-through watermarks to the bank
(`overlay_bank.py` kinds `card`, `time`, `wm`; the owner ruled that see-through watermarks are not protected),
small bright dots in the corners and scene characters touching brand marks (`MASK_CORNER_NEG`). Each run is a
1000-step fine-tune of rcF27 step 1000 (`--lr 3e-4 --blr 2.4e-5`); lc27 is the control with the old recipe.

| Run | Live glyph px | Torn | Missed | Corner logo FP px | Watermark px | px/MP at 38 | dev at 38 | Real titles (scene / dark) |
|---|---|---|---|---|---|---|---|---|
| rcF27 step 1000 | 81.0% | 19 | 19 | 337 | 5,789 | 419 | 98.15% | 88.9 / 95.6 |
| lc27 (control) | 89.8% | 12 | 14 | 0 | 6,721 | 428 | 97.72% | 88.9 / 95.6 |
| lw27 | 93.4% | 9 | 12 | 172 | 3,467 | 327 | 97.82% | 87.9 / 95.7 |
| lw28 | 93.3% | 9 | 13 | 161 | 3,790 | 645 | 97.41% | 89.9 / 95.8 |

Most of the tearing went with the fine-tune alone: rcF27's step 1000 lies early in a 6000-step schedule. The new
data took three more torn and two more missed glyphs and half the watermark. The two seeds agree on the live test
and differ by two times on the text-free pictures (seed noise, as before). lw27 went to the second live test.

A least logo size (owner, 2 December 2026: logo protection over-protected). `MASK_LOGO_OPEN=k` opens the logo
area by a k-cell square before the corner zone, so a region narrower than k cells of the area map (about 0.7%
of the picture's height a cell) is no logo. On lw27, without training:

| Variant | Live corner logo FP px | Live logo protected (worst frame) | px/MP at 38 | films | caminandes | Synthetic marks (coverage / half-protected) |
|---|---|---|---|---|---|---|
| none | 172 | 99.8% | 327 | 169 | 233 | 86.8% / 89% |
| k = 5 | 72 | 99.8% | 292 | 137 | 172 | 86.2% / 88% |
| k = 7 | 0 | 99.8% | 266 | 108 | 129 | 84.3% / 85% |
| k = 5, corner zone .2 | 72 | 74.4% | 281 | 113 | 171 | 86.2% / 88% |

A zone of .2 cut the live test's channel logo (its top at 77% of the height), so the zone stays at .28. The owner
chose k = 7; the smallest synthetic marks (about 5% of the height) are what it loses.

The logo area reaches about two cells past a mark's ink on each side, so k = 7 loses marks of about 3 cells or
less (on lw27: three marks of 2.4 to 2.9 cells, two of 6.8 cells, of 100). Owner: the synthetic marks under the
least size leave training and test. `overlay_recall.py` leaves out 'mark' pictures under k - 4 cells (13 of 100);
on the other 87, lw27 protects 88.1% of the mark pixels (89.7% half-protected) without the opening and 87.0%
(88.5%) with k = 7. Training draws no mark under `MASK_MARK_MIN` of the height (from the next round, .025).

### What the unit planes cost (2 December 2026)

The packaged lu27 exports planes 17 and 18 (`MASK_UNITS=1`), which no host pass reads yet (owner: given out, not
used). Their cost was measured on the same checkpoint exported with and without `MASK_UNITS`, both converted by
`convert.py` (the 19-plane one is byte for byte the packaged network), with TensorRT 11.2 `trtexec --stronglyTyped
--useCudaGraph --noDataTransfers` for 15 s each, two rounds, on an idle RTX 5080. The median GPU time was
1.521 and 1.516 ms with 17 planes and 1.532 and 1.535 ms with 19: the head and its two outputs add about
0.015 ms (1%) per inference.

### Round 6: more steps or a fresh start, with the relabelled real frames (3 December 2026)

Every run uses the round-5 recipe in the code, with the real labels of 3 December (corner logos, decoration lines and
ornaments). The control is lu27 step 2000 scored again, because the live test and the real labels changed after it
was first scored. A continues lu27 for 2000 steps (lr 3e-4, backbone 2.4e-5). B starts from the backbone for 10000
steps (lr 1.5e-3, backbone 1.2e-4). All scores are at the host cut (38) unless named; "held" is `real_score.py` on
the held-out real frames (319 units).

| Run | dev at 38 | px/MP at 38 | px/MP at dev 98% | title | credit | mark | tilted (low good) | real-scene | live protected | live false px | live torn/missed | held recall | held row missed | held false cells a frame |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| control (lu27) | 97.65 | 105 | 142 | 87.0 | 74.0 | 88.0 | 12.5 | 88.6 | 88.0 | 1468 | 29/24 | 89.9 | 1.9% | 8.9 |
| A, seed 27 | 97.91 | 174 | 186 | 88.9 | 79.6 | 82.7 | 17.6 | 90.5 | 89.5 | 1052 | 29/16 | 91.1 | 1.6% | 9.6 |
| A, seed 28 | 98.04 | 165 | 163 | 89.2 | 78.7 | 82.2 | 16.5 | 90.6 | 91.1 | 1989 | 32/14 | 91.9 | 1.6% | 10.8 |
| B, seed 27 | 95.42 | 85 | 179 | 88.4 | 82.0 | 81.5 | 19.0 | 94.6 | 83.1 | 402 | 30/34 | 91.7 | 2.3% | 4.3 |
| B + 2000 at A's rates, seed 27 | 95.79 | 74 | 164 | 89.2 | 82.3 | 82.3 | 20.4 | 95.0 | 85.7 | 328 | 30/30 | 92.1 | 2.3% | 4.5 |
| B + 2000 at A's rates, seed 28 | 96.4 | 95 | 203 | 88.8 | 81.3 | 80.4 | 23.0 | 94.5 | 83.5 | 1016 | 29/32 | 92.1 | 1.9% | 4.8 |
| B with light restyle greys, seed 27 | 95.08 | 55 | 198 | 89.3 | 84.9 | 84.0 | 22.5 | 93.8 | 84.4 | 615 | 32/27 | 91.5 | 3.6% | 4.4 |

At matched held-out recall B is cleaner than A, not only lower: swept over cuts 20 to 48, B gives 91.7% at 4.3 false
cells a frame and A 91.9% at 10.8 (the control reaches 92.4% only at 11.8). Most of the difference is the drama
source (1018 false cells under the control, 76 under B): pearl chains read as columns, the plaque on a city gate
(scene text) and bright sky. B's live loss is not its cut: even at cut 20 it protects 85.8% of the live glyph
pixels. What it misses is light text on a bright picture: live4's grey brush title on the orange sky, the white
glyphs of live6's title on the bright sword, the grey corner logo and channel name of live6, and among the
held-out units a white notice on a pale sky and a pale book cover. Fine-tuning B for 2000 more steps did not bring
these back. Half of the restyled greys made light, near a bright background's brightness (the last row), raised
the brush title (狐 0% to 27%, 族 5% to 33%) but lost held-out rows; on one seed that is noise, and it was
reverted.

### Round 9: two runs of one seed, and the gate's "no" (3 December 2026)

Every run starts from the backbone at B's rates for 500 steps, seed 27, and is scored at step 500 on 15 fixed
text-free pictures a group at the host cut (38; px/MP, fence = the share of ink-high cells whose region is .2 to .8)
and on the held-out real frames. "Apart" is the share of protected pixels that only one run of the pair protects.

| Pair | films px/MP | simpleshow px/MP | 2d-heldout px/MP | 2d-scene px/MP | fence 2d-heldout / 2d-scene | held recall | held false cells | apart 2d-heldout / 2d-scene / simpleshow |
|---|---|---|---|---|---|---|---|---|
| control, run 1 / run 2 | 14 / 2 | 1140 / 1150 | 7669 / 2074 | 3844 / 3242 | 28-38% / 49-56% | 94.0 / 92.9 | 16.1 / 18.4 | 76% / 44% / 38% |
| scene-graphic words free (`synth.SCENE_WORD_FREE`) | 0 / 124 | 1602 / 428 | 2860 / 4848 | 3878 / 3991 | 19-49% / 46% | 93.7 / 93.9 | 17.6 / 20.1 | 47% / 24% / 73% |
| the gate's "no" | 0 / 0 | 47 / 174 | 1800 / 1019 | 1638 / 2027 | 23-33% / 38-39% | 94.6 / 94.5 | 13.5 / 14.1 | 53% / 44% / 80% |
| the gate's "no" down to -2 | 0 / 43 | 216 / 349 | 137 / 306 | 1034 / 1481 | 0-36% / 19-21% | 95.3 / 94.7 | 13.4 / 11.4 | 100% / 55% / 66% |
| the same, 2000 steps (the pair, step 2000) | 1 / 0 | 0 / 0 | 73 / 579 | 1220 / 1317 | 9-35% / 15-21% | 89.1 / 91.0 | 6.4 / 6.9 | 98% / 43% / - |

Two runs of one seed differ from step 100 (`train.py` sets no deterministic mode), and on drawings by more than
seeds 27 and 28 ever did, so the earlier seed gaps were this run-to-run spread, not the seed. Where the pair
disagrees the region decides (14k of 21k cells on 2d-heldout): the region is trained cell by cell, but the text
mask is gated by the greatest logit of a 3x5 window, so calm "no" cells opened the gate through the highest one.
Asking the widened gate itself "no" put both runs below both controls on every group, with the held-out recall
kept; it is now always on. What false protection remains is still placed differently by the two runs (the
protected pixels are four times fewer). Freeing the words of scene graphics was mixed and is not used.

Asking the gate's "no" down to a logit of -2 (`train.GATE_MARGIN`, now always on) took the false protection of
drawings lower again; what is left are single blobs that one run of the pair protects and the other does not, so
"apart" reaches 100% on a few hundred pixels. Trained for 2000 steps, the pair agrees on every total but one
blob of one held-out drawing (124 against 1480 pixels). Its held-out recall falls from 95% at step 1000 to 89-91% at
step 2000, as the false cells fall from 12 to 6.5.

## Redesign P0

Measured 3 and 4 December 2026 with the redesign's tools (`evaluate2.py`, `exp.py`, `backbone_check.py`); the
decisions they led to are in [REDESIGN.md](REDESIGN.md) sections 3, 4, 6 and 7.

**The quick tier.** 925 text-free pictures in six groups (after the re-check's 204 exclusions and 36 repeated
frames: the live-film group held 67 pictures of only 34 frames, three of them 9 to 11 times each; the scores below
used an exact thumbnail key, and the final repeat test of `evaluate2.py` swaps two of the 925: it also drops a
re-encoded live-film frame and a re-tinted drawing, and keeps two drawings the exact key had merged) and 300 synthetic
pictures (seed 900001: 496 'yes' elements, 462 units). The labels scored as a model find every element and unit with
no false blob, in 7 s; a probe scores in about 10 s. Ignored pixels: 0.71% of the text pixels (within the [ignore limit](REDESIGN.md#9-settled-owner-12-03)),
the letterless icons 6.72% apart.

**The backbone check.** A stroke head on the PP-OCRv6 stem and neck, trained 500 steps of 6 pictures with the
section 5 losses; scores at the host's cut, two seeds each (27 / 28); the blob share is the share of text-free
pictures with a false blob (cut and blob size: `CUT` and `BLOB` in [evaluate2.py](evaluate2.py)).

| Head | Element recall | Blob, all | Live films | 3D films | Drawn films | Drawn 2D | Photos | Doodles |
|---|---|---|---|---|---|---|---|---|
| No context, backbone frozen | 78.6 / 80.0 | 86.5 / 88.9 | 85.3 / 91.2 | 64.4 / 72.2 | 84.2 / 86.8 | 93.4 / 93.4 | 93.3 / 95.5 | 100 / 99.0 |
| Three 3x3 convs at 136x240, frozen | 78.0 / 80.9 | 86.8 / 89.4 | 82.4 / 94.1 | 67.1 / 72.6 | 84.2 / 87.7 | 93.4 / 94.1 | 91.0 / 95.5 | 100 / 99.0 |
| Pyramid (136x240, 68x120, 34x60), frozen | 77.8 / 81.5 | 79.2 / 83.0 | 61.8 / 85.3 | 55.7 / 60.3 | 77.2 / 77.2 | 87.8 / 90.0 | 83.2 / 93.3 | 96.0 / 97.0 |
| Pyramid, backbone trained at 1.2e-4 | 86.1 / 86.3 | 63.2 / 69.7 | 35.3 / 50.0 | 32.4 / 37.0 | 50.9 / 62.3 | 78.2 / 84.9 | 73.0 / 79.8 | 84.3 / 88.4 |

By the paired rule, the three convs change nothing; the frozen pyramid is better on the filmed and drawn films and
the same elsewhere; the trained pyramid is better on every metric. At the cut where it keeps 60-63% recall (96), its
false blobs on 3D and live films fall to 1-5%. Every head still fires too often at the host's cut after 500 steps.
A frozen pyramid run again with the same seeds scored within 1-3 points of the first.

**Seeds: the pictures, not the first weights.** The trained pyramid, first weights by pictures:

| First weights | Pictures | Element recall | Blob, all | Live films | Drawn 2D | Photos |
|---|---|---|---|---|---|---|
| 27 | 27 | 85.5 | 58.0 | 35.3 | 70.9 | 67.4 |
| 28 | 27 | 85.7 | 58.5 | 29.4 | 66.8 | 61.8 |
| 27 | 28 | 86.3 | 61.5 | 41.2 | 77.5 | 71.9 |
| 28 | 28 | 87.1 | 67.7 | 41.2 | 83.0 | 79.8 |

Seed 28's model protects more on every group (pictures where only it fires outnumber the reverse in every group,
its largest blobs about twice the size), and its flips lie far from the blob line. Hence the paired decision rule
and the picture bank.

**Speed** (PyTorch bf16, channels-last, per picture in a batch of 16, RTX 5080): backbone 1.37 ms; the probe with no
context 4.34 ms, three convs 4.46 ms, the pyramid 4.63 ms; today's coarse network (lu27) 7.49 ms. The pyramid adds
about 0.3 ms here; TensorRT is measured at packaging.

**Size.** Of 2257 labelled real text boxes over 793 frames, 0.2% are under 4 px high at the network's size and 1.3%
from 4 to 8 px. The size and contrast lines are set in P1 (section 4).

## Simple model

One seed, 4,800 steps, batch 23 with 6 real items, drawn bank `bank_l2` (16,000 pictures). Every simple net is
grouped by one rule (a block is the cells that hold text and their neighbours). 10 December 2026.

- **s2**: the earlier network (`model2`), the teacher of the real labels.
- **no**: the first simple baseline. The final audit found two faults in its mix: out-of-scope text meant to be
  ignore was written over the cut, so it was taught as text on 175 partly scoped items, and 74 of the 270 drawn test
  pictures and 4 of the out-of-scope test's were in the mix under other names. Its drawn-2d and out-of-scope figures
  are therefore not fair.
- **base2**: the same settings on the corrected mix (`teach_mix2_no`, 3,946 items). **The baseline.**

Held-out real frames (333 frames, 964 elements; scope applied):

| Net | Whole | Missed | False, per thousand | Blob frames | Whole, depth varies (198) | Missed |
|---|---|---|---|---|---|---|
| s2 | 92.7 | 0.1 | 0.31 | 7.8 | 97.0 | 0.0 |
| no | 90.2 | 6.1 | 0.69 | 8.1 | 96.5 | 3.0 |
| base2 | 90.7 | 6.4 | 0.38 | 7.2 | 97.0 | 3.0 |

The misses of the simple nets are one yellow bracket in one video, answered as a line (the line answer finds 96%
of it) and not as text.

Text-free pictures, false area per thousand / pictures with a blob:

| Net | All (927) | 3D films | Doodles | Drawn 2D | Drawn films | Live films | Photos |
|---|---|---|---|---|---|---|---|
| s2 | 0.24 / 3.0 | 0.03 / 0.5 | 0.08 / 3.0 | 0.73 / 7.0 | 0.02 / 0.9 | 0.01 / 0.0 | 0.02 / 1.1 |
| no | 0.20 / 3.2 | 0.06 / 0.5 | 0.35 / 6.5 | (0.28 / 4.1) | 0.24 / 3.5 | 0.05 / 2.9 | 0.00 / 0.0 |
| base2 | 0.39 / 4.2 | 0.04 / 0.5 | 0.52 / 10.5 | 0.88 / 5.2 | 0.01 / 0.9 | 0.00 / 0.0 | 0.06 / 2.2 |

Out-of-scope text (150 stills of signatures, copyright lines and watermarks), share still protected / pictures:
s2 87.4 / 87.3, no (39.1 / 36.7), base2 36.1 / 26.0.

Drawn test (500 pictures), base2: letters found 90.3%, lone marks 76.5%, lines 89.0%, false 0.64 per thousand.

Real lines (163 boxed lines; found by the line answer or as text), base2: name|role hairline 94% of 17, brackets of
the held-out clip 100% of 12, accent bar 100% of 5, short bars between two captions 100% of 31, the chapter strip's
bars 30% of 44 (the open gap). The held-out clips alone (41 lines, mostly drawn and level lines that are out of
scope): 34%.

Open: doodles (false area over s2's), the chapter-strip bars, lone marks on flat drawings.

### Scored as the host protects (11 December 2026)

Until this date the scorers read the text answer alone, inside the cells' blocks. The host protects a pixel where
the text answer or the line answer (where a line is the likelier half) reaches the cut, and drops nothing after
that (Codex's review of 11 December). `simple.Simple.shown_native` now gives that mask, and every simple scorer
reads it; on six real frames it matches the export's two planes to 2 of 255 (GPU against CPU). base2, re-scored:

| Test | Text answer alone (before) | What the host protects |
|---|---|---|
| Real frames: whole / missed | 90.7% / 6.4% | 96.7% / 0.4% |
| Real frames: false per thousand / blob frames | 0.38 / 7.2% | 0.40 / 7.8% |
| Depth varies (198): whole / missed / false | 97.0% / 3.0% / 0.12 | 100% / 0.0% / 0.12 |
| Text-free pictures, all 927: false / blob | 0.39 / 4.2% | 0.38 / 4.2% |
| Drawn test: letters / lone marks / lines found | 90.3% / 76.5% / 89.0% | 90.4% / 76.5% / 90.5% |
| Drawn test: false per thousand | 0.61 ('no' text) | 0.50 ('no' in both outputs) |
| Out-of-scope text protected | 36.1% | 36.3% |

The real misses were the yellow bracket, which the line answer protects. The line answer adds almost no false
area on real frames (0.38 to 0.40), so the strip and dock rounds' comparison above, made on the text answer for
every net, stands. The real banks hold no line labels: a line protected over a 'no' text pixel counts as false.

### Chapter strips and docks (10 December 2026, reverted)

Two data rounds aimed at the chapter-strip bars, each one seed, 4,800 steps, base2's settings on a bank of its own
(16,000 pictures, seed 27):

- **strip**: a new drawing of three to six cells of short titles across the bottom (or top) of the picture with an
  upright bar between two cells, a darkened band behind half of them; 14% of the separator drawings.
- **dock**: the strip only along the bottom edge and spanning the picture; half of the strips are a progress bar
  (the band across the picture, lighter over the played part, as both real clips draw it: a band about 7-8% of the
  picture's height, not a thin line; background, so 'no'); 6% of the training pictures get a row of five to twelve
  app icons near the bottom, without words ('no', the owner's ruling).
- **w28**: base2's settings from other first weights (`--seed 28 --data-seed 27`), for the noise between two runs.

| Net | Real whole | Real false, per thousand | Blob frames | False, depth varies | Drawn false | Lone marks | Strip bars (44) | Out of scope |
|---|---|---|---|---|---|---|---|---|
| base2 | 90.7 | 0.38 | 7.2 | 0.12 | 0.61 | 76.5 | 29.5 | 36.1 |
| w28 | 89.6 | 0.45 | 5.7 | 0.14 | 0.63 | 76.3 | | |
| strip | 91.2 | 0.84 | 9.6 | 0.29 | 0.61 | 74.1 | 70.5 | 33.6 |
| dock | 91.2 | 1.47 | 12.6 | 0.57 | 0.90 | 75.8 | 52.3 | 38.3 |

"Depth varies" is the held-out frames' false area where the depth around the text varies by at least 0.05.
The strip bars were found as text more than as lines (the line answer alone: strip 9%, dock 16%).

The rise in false area is beyond the two runs' difference. Most of it lies on repeated patterns: backdrop
calligraphy (one video, five frames), a grid of glowing rings in a VR game, and a VR picture's real dock of app
icons. The drawn docks themselves were learned (their area protected: base2 75 per thousand, dock 1.4), but the
lesson did not reach the real dock's coloured icons. A row of repeated cells seems to teach "a repeated row of
items is protected". Both rounds were reverted; base2 stays the baseline.
