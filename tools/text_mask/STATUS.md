# Text mask model: where it stands

The host has shipped [Simple Aster45](README.md#packaging-the-simple-model) with Q1920
since 16 December 2026. The measurements below cover base2 and its earlier challengers.

**Current state.** The current model is the simple model, shipped as the Simple Aster45 checkpoint. This
document was written on 11 December 2026 for base2, the simple model's checkpoint packaged before Aster45;
neither it nor [RESULTS.md](RESULTS.md) holds measurements of Aster45. The sections marked "(history)"
describe base2 and the models and data rounds before it. The open problems, the judging rule and the next
options were written for base2 and have not been checked again for Aster45.

Status on 11 December 2026: the current model, the problems still open, what has been tried, and what each
attempt gave. The numbers behind each statement are in [RESULTS.md](RESULTS.md); how to train, score and package
is in [README.md](README.md); the host's side is in [Host SBS pipeline](../../docs/host-sbs.md#text-mask).

## What the mask is for

Host 3D turns a flat picture into two eyes by moving each pixel by its depth. Overlay text (subtitles, captions and
titles, their decoration, corner logos) must not be torn or bent by the depth behind it. The mask says which
pixels are such text; the host holds them on one plane. A wrong answer only shows where the depth behind the text
varies: over flat depth, a missed or extra pixel looks the same either way.

What the mask must find (owner's scope, 9 December 2026): subtitles, captions and titles (large centred titles
too), their decoration (brackets, bars, underlines), and corner logos. Text that is part of the scene (signs,
screens, text printed on objects), slide, code and chart text, signatures, watermarks and scrolling comments
(danmaku) are out of scope: the mask should leave them, and tests score them as "ignore" or "no".

## The base2 reference model (history)

- **Name:** base2 (`weights/text_mask_simple_base2s27.pt`), packaged on 10 December 2026.
- **Structure** (`simple.py`, fixed by the owner on 9 December 2026: gaps are closed with data, not with new outputs
  or loss terms): one output with three answers per network pixel (ground, text, line or decoration), plus a
  training-only block output derived from the text label.
- **Input:** the picture shrunk to the network's size at the nearest of seven trained shapes (16:9 is 960x544; the
  others run from 9:16 to 3.5:1), without stretching.
- **Output:** two planes, the text answer and the line answer. The host protects a pixel where either reaches the
  cutoff (38 of 255).
- **Training:** one seed, 4,800 steps, batch 23. Each batch holds drawn pictures from a 16,000-picture bank (text
  drawn over real backgrounds by `synth2.py`) and 6 real frames labelled by a teacher network and read by people.
- **In the host:** a TensorRT FP16 engine with one profile per shape. The mask branch takes about 2.9 ms (median)
  per frame on the 16:9 evaluation clips (RTX 5080). The browser and video-player paths were live-tested in the
  headset on 10 December 2026 (Edge): good.

### How good it is

Measured on what the host protects (the text answer or the line answer; scored this way since 11 December 2026,
[RESULTS.md](RESULTS.md#scored-as-the-host-protects-11-december-2026)). Held-out real frames (333 frames from 6
videos no training data comes from):

| Measure | base2 |
|---|---|
| Text elements protected whole | 96.7% |
| Text elements missed | 0.4% |
| False protection, per thousand pixels | 0.40 |
| Frames with a false blob | 7.8% |
| Where the depth behind the text varies: whole / missed / false | 100% / 0.0% / 0.12 |

Drawn test (500 pictures): letters found 90.4%, lone marks (logos, icons) 76.5%, lines 90.5%, false 0.50 per
thousand. Out-of-scope text still protected: 36.3% of its pixels.

## Problems still open

In order of what a viewer would notice first:

1. **Repeated patterns protected.** Rows or grids of similar small things (backdrop calligraphy, glowing rings in a
   VR game, a VR app dock, rows of doodles) draw false protection. It is the largest part of the false area on
   real frames, and every attempt to teach it with drawn examples has so far made it worse (see below).
2. **Real negatives cannot teach "not a line".** The training mix sets every real frame's line label to
   "ignore" (`simple/teach_mix.py`, `nl`), so a real pixel labelled "not text" may be answered as a line at no
   cost, and the host protects lines. Real counter-examples need "no line" as well before they can fix
   problem 1. (The real misses, 6.4% on the text answer alone, are 0.4% on what the host protects: the yellow
   bracket is held as a line.)
3. **Lone marks on flat drawings.** Logos and icons are found 92% of the time over live film, but only 53% on
   flat illustrations and 71% on drawn 2D pictures. The same shapes are scene content there, so part of this
   cannot be separated (the owner accepted that for lone clip art).
4. **Chapter-strip bars.** In one real clip (c10), the upright bars between two-row chapter titles are found 30% of
   the time. The one-row strips of another clip (c17) are found 100%.
5. **Out-of-scope text.** 36% of signatures, copyright lines and watermarks are still protected. Harmless over flat
   depth, which is where they usually sit.
6. **Dashed and drawn lines** in the real-line test (diagram lines, dashed links) are rarely found. They are mostly
   out of scope.

## What has been tried

### Earlier models (to 1 December 2026) (history)

- **Line-based chain (H52):** the released mask before the own models: found text lines, then masked inside them.
  The band model replaced it and was scored against it on the same frames.
- **Band model (rounds a1-a19):** a per-pixel mask over a band of the picture. Packaged twice (a13, then a19).
  What was learned: icons and logos in the same output made it protect scene graphics, so logos got a mask of
  their own (a13). Line drawings and doodles needed their own backgrounds (a16-a18). Consistency between twin
  pictures greyed out stroke cores and was dropped. The per-round table is in
  [RESULTS.md](RESULTS.md#what-each-round-tried-and-what-was-learned).
- **Whole-picture model (`model2`, redesign P0 and P1):** several outputs (stroke, units, regions, unit planes).
  It found more text, but the region output tore glyphs, corner logos produced false blobs, and its many terms
  made rounds hard to read. It is now the teacher that labels the real frames.

### Simple model (from 9 December 2026)

The owner fixed one simple structure and moved all further work into the data. Steps that held:

- An audit of the training mix found out-of-scope text taught as text, and 78 test pictures inside the training
  data under other names. The corrected mix gave base2: real false area fell from 0.69 to 0.38 per thousand.
- The seven picture shapes: reading a picture unstretched at its nearest shape, instead of stretching it to
  960x544, keeps narrow pictures readable (9:16 letters found 53% stretched, 92% at its own shape).
- The labelling rules, set by the owner one case at a time (short dashes beside text are text, faint text is
  "ignore", text backgrounds are not protected, lone logos are text, and others; README.md and the rulings in the
  drawing code hold them).

### Data rounds of 10 December 2026 (reverted) (history)

Aimed at the chapter-strip bars (problem 4):

Measured on the text answer alone, the same way for every net:

| Round | What was added | Strip bars found | Real false, per thousand | False where depth varies |
|---|---|---|---|---|
| base2 | (baseline) | 30% | 0.38 | 0.12 |
| base2 again, other first weights | (noise check) | | 0.45 | 0.14 |
| strip | chapter strips drawn across the bottom | 70% | 0.84 | 0.29 |
| dock | strips only on the bottom edge, progress bands, rows of app icons as "no" | 52% | 1.47 | 0.57 |

The strips found the bars, but the model then protected repeated patterns everywhere (problem 1). The drawn docks
were learned (75 per thousand of their area protected before, 1.4 after) but did not carry over to a real dock.
The noise check shows these rises are real, not chance. Both rounds were reverted and base2 stays. Details are in
[RESULTS.md](RESULTS.md#chapter-strips-and-docks-10-december-2026-reverted).

A finding kept from them: a real video's progress bar is not a thin line. The chapter strip itself is the bar: a
band about 7-8% of the picture's height, lighter over the played part. As a background behind text, it is not
protected.

## How a round is judged

- One seed, 4,800 steps. A second seed only when the differences fall inside the noise.
- The noise between two runs of the same data: real false area about ±0.1 per thousand, drawn false about
  ±0.05. Changing the data moves the training stream as much as a new seed does, so small differences mean little.
- Every figure is of what the host protects (`simple.Simple.shown_native`), the text answer and the line answer.
- The deciding numbers are the held-out real frames (especially where depth varies), the drawn test's letters and
  lone marks, and the out-of-scope share. A gain on the target that raises false area on real frames is not kept.
- Labels are audited against the rules (sample sheets of the generator's own output) before any rendering or
  training.

## Next options

- **Repeated patterns:** hard negatives cut from real frames (rows and grids of similar things), not drawn ones.
  The dock round showed that drawn negatives do not reach real pictures.
- **Coloured brackets:** retain these as regression cases. The combined mask already protects the yellow bracket.
- **Lone marks on flat drawings:** accept the part that cannot be separated, and measure the rest on its own.
- **Chapter strips:** leave until real-frame negatives exist; the bars are one clip, and the one-row strips are
  already found.
