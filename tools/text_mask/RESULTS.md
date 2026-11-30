# Text mask model: measured results

All numbers were measured on 29 November 2026 on one machine (RTX 5080) with the scripts in this
folder, at the host's cutoff of 38 of 255. "H52" is the released mask of the earlier line-based
chain, scored by the same script on the same frames. The meaning of each count is in
[README.md](README.md#scoring). Nothing here is a product guarantee; the owner's live judgement and
the open questions are in the [roadmap](../../docs/sbs-3d-roadmap.md).

## The packaged model (round a13, step 16000)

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
| **a13 (packaged)** | 98.37% | 2,861 | 83 | 97.55% | 98.04% | 25,615 | 26,772 | 1.98% |
| a14c | 98.17% | 2,382 | 84 | 93.71% | 98.24% | 63,020 | 34,552 | 1.71% |
| a14s | 98.17% | 3,935 | 150 | 90.58% | 97.97% | 82,979 | 35,002 | 1.66% |
| a15g | 98.12% | 2,842 | 103 | 96.86% | 98.02% | 21,788 | 31,596 | 2.05% |
| a15m | 98.25% | 2,436 | 102 | 97.13% | 98.07% | 21,675 | 25,376 | 2.15% |
| a15bn | 98.28% | 3,556 | 123 | 97.42% | 97.94% | 27,254 | 37,792 | 2.12% |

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

Across all rounds the flips on stable ink stay between 2.0% and 2.3% unless ink quality is given
up for them.
