# Text mask: training system redesign (proposal, 3 December 2026)

Goal (owner, 12-03): a stable training system to iterate quickly on, and a model whose job is simple enough to be
learned the same way every time. Every boundary the network must draw is one it can see: a "yes" and a "no" never
look alike in the picture, and what is unclear is "ignore" (owner 12-03, after two outside reviews).

**Current state.** This is the dated proposal for the redesign's model (`model2`: strokes, units and per-unit
planes). That model is not the packaged one: the owner fixed the simple model on 9 December 2026
([README.md](README.md#simple-model)), and `model2` is now the teacher that labels the real frames
([STATUS.md](STATUS.md)). The sections marked "(history)" describe `model2`'s job, network, losses, host
contract and plan. The unmarked sections (2, 4, 6, 7 and 9) cover lessons, labels, evaluation and workflow whose
tools the simple model still uses; where they disagree with README.md or STATUS.md, those two are current.

## 1. The new job (history)

The network finds text and groups it into units of text that sit together; the host gives every unit its own depth
plane.

- **Strokes.** The network marks every glyph, at any angle and in any script, whether it is a subtitle, a title, a
  sign or a label in the scene, and every wordmark and mark that sits next to text. Drawings, line art, clip art,
  animation and textures are not strokes (owner 12-03): glyphs have a shape of their own (counters, junctions, a
  regular rhythm) that a text backbone is built to see, while drawn strokes look like hatching, fences, blinds and
  twigs. That the backbone separates them well enough is checked in P0, not assumed: today's text output did fire
  on drawings (round 9).
- **Units.** Strokes that sit together by a fixed geometric rule are one unit: a line of text, a block of lines set
  close together, a sign's text, a logo with its word (section 9). No reading is needed to label or find one.
- **Planes.** The host computes one plane per unit from the depth map under that unit's masked pixels (today's plane
  rule, applied per unit instead of once for all text), and follows each unit's plane over time.
- **No overlay-vs-scene decision.** It is too hard to learn reliably (owner 12-03), and depth cannot make it either:
  measured on 818 real frames, overlay and other ink groups have the same depth contrast to their surroundings (AUC
  0.45-0.59; `research/live-round-20261202/depth_groups.py`). The per-unit plane makes the distinction unnecessary:
  a sign's text sits at the sign's depth, a subtitle in front of the scene under it.

What this removes: the level-line region gate, the column region, the logo area and corner zone, tilted text and
scene text as negatives, rules about which text is "overlay", authored-opacity rules, and the label conflicts between
them. A false unit now flattens a small patch at its own depth instead of pulling it to the subtitle plane, so an
error costs less.

## 2. Lessons from the old system, and the rule each sets

| # | What we struggled with | Root cause (measured) | Rule |
|---|---|---|---|
| L1 | Runs of one seed differed as much as seeds did. | GPU kernels are not deterministic; the model amplified the tiny differences (L2, L3). Deterministic mode would hide it, not fix it (owner: not relied on). | Robust by design; stability tested with two seeds on ordinary kernels against a fixed target. |
| L2 | Small differences flipped whole blocks on drawings. | A product of separately trained factors; the region was trained per cell but used as a window maximum (round 9). | Train the exact output the host uses. No hard max/min the loss does not see. |
| L3 | After the gate fix, ink decided half of what still differed. | Ink was not trained on drawings, the region not on free text: untrained outputs. | Every output pixel has a target, or a counted "ignore". |
| L4 | Label conflicts (scene-graphic words positive here, negative there) and rulings spread over generator code. | The overlay-vs-scene policy, and look-alike pictures with opposite labels. | One small table (section 4) whose "yes" and "no" do not look alike; the unclear band between them is "ignore". |
| L5 | Real labels trained only the region; real frames could not correct the final mask. | Two label spaces. | One label space: strokes and units, for synthetic and real frames alike, by the same rules. |
| L6 | Logo trimming at inference only; two scalings in training, one in the host. | Train/inference mismatch. | Training does what the host does. |
| L7 | The packaged model is the end of a 9-round fine-tune chain. | Candidates were fine-tunes. | Every candidate from the backbone, one recipe. |
| L8 | Headline px/MP, live false pixels, small groups: 31-164% apart between runs of one recipe. | Means dominated by the largest blob, near-empty groups, 15-picture samples. | Metrics = the training goal, per element and per picture (section 6). |
| L9 | 75 minutes before an answer; env switches; 60+ scripts; name collisions; leftovers. | No experiment driver. | One config, one command, one table, tracked every 500 steps. |
| L10 | Recall fell late in training while false pixels fell. | Plain BCE, fixed cut, no balance; look-alike classes the rarer of which erodes. | Losses with a margin at the cut on both sides; recall and false strokes both gate a change. |

## 3. Model (new contract) (history)

```
band 3x544x960 (area mean, as the host; no coordinate planes) and the picture's squeeze (one number)
  -> PP-OCRv6 small stem + neck (kept: text prior; the time is in it), trained at 3e-4 (1.2e-4 before c21)
  -> log(squeeze) times a learned 48-vector added to the neck
  -> context: a three-scale pyramid at 136x240, 68x120 and 34x60 (two 3x3 convs each; each step down is a
     3x3 convolution of stride 2, since 12-07), joined at 136x240, fed to all outputs
  -> fine decoder: bilinear upsampling, stem and band joined, at 544x960
outputs
  stroke:  lo, hi, 6 features at 544x960  -> host's native pass + small head -> stroke opacity per pixel
  unit:    at 136x240, per 4x4 cell: in a unit; linked to its right, lower, lower-right and lower-left
           neighbours; its unit holds no letters (6 planes; with the links of the cells above and to the
           left, all 8 neighbours)
  lines:   one plane made at 272x480 from the decoder's features before the fine blocks, enlarged to
           544x960, where it is labelled, trained and scored
```

The stroke output is the compact signs (letters, the icons and emoji of a text line, logos and icons that
stand alone); the lines output is the lines, frames and decorations beside text ("The one design" in section 4).

- **The picture's squeeze as an input** (owner 12-04, audit 3 D0): the band is always 960x544, so a 9:16 picture
  is squeezed 3.1 times more down than across, a 32:9 one 2 times more across. The labels are measured at the
  picture's true shape (section 4), so the model is told the squeeze, (544 / H) / (960 / W), and adds its
  logarithm times a learned vector to the neck's 48 channels. The vector starts at zero and log 1 = 0, so a 16:9
  picture and a checkpoint from before see no change. The host knows the frame's shape and passes the same number.
- **No coordinate input.** Everything the network answers is local and relative; with no overlay-vs-scene decision
  there is no position rule to learn, and extra input channels would break the pretrained first layer.
- **Grouping by cell links** (owner 12-03), as in PixelLink: each cell says whether it lies in a unit and whether it
  belongs to the same unit as its right and its lower neighbour. The host joins linked cells (connected
  components). Every answer is local (a cell and its neighbour, a receptive field of ~15 cells), so it works for any
  line length, angle or curve, needs no unit centre, no long-range offset and no whole-picture context. A unit's
  cells are every cell holding any of its stroke pixels plus the area its geometric rule bridges (section 9), so
  neighbouring cells of one unit are connected. The links are 8-connected, as in PixelLink: a thin word tilted 45°
  can narrow to cells that touch only at a corner, which right and down links alone would split.
- **Bilinear upsampling** as the base: a learned upsampling (conv + pixel shuffle) can oscillate 2x2 early,
  which widens `hi - lo` and so the number of pixels the native head must run on. It is an arm, not the base.
- **The context and the backbone** were settled by P0's backbone check (owner 12-03): a stroke head on the frozen
  backbone fired on drawings; three 3x3 convs at 136x240 changed nothing; the pyramid, whose 34x60 level sees a text
  line or a whole drawing, cut false blobs at the same recall; training the backbone too (1.2e-4) helped on every
  measure, both seeds (element recall 86% against 80%). All still fire too often at the host's cut after 500
  steps; the bar is set in P1. P1's first arm: the stroke decoder without the full-size picture skip (or with it
  squeezed), which may let it answer on local edges whatever the context says.
- One stroke output; the native pass and its small head stay as they are, with one head instead of two.
- Cost: the backbone is unchanged; the logo decoder and the region heads go; the unit output is one small head of
  five planes. Measured before packaging against today's 0.497 ms decoder.

## 4. Labels

One table for synthetic and real pictures. Sizes are glyph heights in the network's 960x544 picture (so the same
rule holds at every source resolution), read along the glyph's own direction; every distance, length, reach and
blur ratio is measured at the picture's true shape (owner 12-04, audit 3 D0: the picture scaled the same both ways
by the larger of the network's two scales), so a layout labels the same at every picture shape; contrast is measured in display RGB at that size, never taken from the
authored opacity. In the generator it is the 90th percentile, over the element's footprint, of the largest channel
difference between the picture with the element and the clean background, so a thin or outlined glyph whose mean
colour is near the background still counts as clear. Real frames have no clean background: there it is the
stroke's 90th-percentile difference to a 4-pixel ring around it; the generator measures the same way where its
drawing covers its own background (owner 12-04, audit 4 D7): text on a plate of its own drawing (judged against the
plate, not the scene behind it) and every mark. The thresholds are start values; they are fixed on
the first P1 seed pair that meets its recall and false-blob targets (owner 12-03, after the P0 review): today's
model is no ruler for them, its row and column gate hides plain text (it finds 20% of plain 12 px lines).
`size_line.py` on that pair, plain text apart from outlined, puts each line where plain text falls below 85%
element recall, before P2 relabels the real frames.

The measures are in `elements.py` (with `test_elements.py`). An element is about one line: pieces joined within
1.8 h along the drawing's line direction (a letter-spaced title stays one) and 0.4 h across (a glyph's parts and
accents; the units' gap, audit 3 D1). Its direction is the drawer's when the generator draws it (audit 3 S4: short
level CJK lines read as vertical by their ink), else the angle whose rows across it are sharpest, searched near its main axis, level and
vertical (the main axis alone is skewed by lines of unequal length and diagonal for two columns side by side). Its
h is the median line height over 32-pixel stretches, each read with its neighbours so a large CJK glyph's stroke
bands do not count as lines; a stretch of stroke-only glyphs (二, 三, spaced wide) is read with the stretches within
about 1.5 glyphs, and bands under half the pieces' size are left out when the element has lines of that size
(audit 12-04: '二十' read 5 px of 43). Ink is alpha >= 0.25 at the network's size, where a 1-pixel stroke of a 1920
picture is 0.5. A word of x-height only in a block whose lines are 4 px or taller is "ignore", not "no", so one
block never mixes the two. Drawn ink too faint or thin to be an element joins the nearest "yes" text of its own
drawing by the badge rule ("yes" with its own contrast, else "ignore"), so a stroke of a spaced 二 or a divider is
never a hole in protected text (audit 3 S2); the rest is "ignore", and scene text with no readable element at all
is "no".

| Element | Stroke target |
|---|---|
| Glyphs and wordmarks, any angle, overlay or scene, height >= 8 px, contrast >= 18/255 and in focus | yes (its shape) |
| Shadow, glow, extrusion and outline drawn with a glyph | yes, part of the glyph |
| A mark, frame, box, plate, card, underline or separator next to text (within ~1.5 glyph heights) that reaches no farther than that, in the same size and contrast | yes, part of the text's element and unit |
| A line or plate that runs farther than ~1.5 glyph heights past its text (real frames: full-width rules, panel borders) | ignore, the whole line or plate |
| Glyphs 4-8 px high, contrast 6-18/255, or scene text between the focus cut-offs | ignore |
| Letterless standalone icons and logos (a play button, a star, a brand mark without its word); rows and columns of one repeated icon or shape | ignore |
| Glyphs under 4 px, contrast under 6/255, or scene text past the blur cut-off (blurry text in a background) | no |
| Drawings, line art, clip art, doodles, animation, hatching, skylines, crowds, foliage, textures, photographs | no |

**The owner's rule of 12-06 (it replaces the table and the rulings of this section wherever they differ; the
generator, the banks and the tests follow it since 12-07; older text below that differs is history).** The step C trial showed what mixed rules cost: the real frames called a
caption's plate "no" and the synthetic data called it "yes", and the real frames taught nothing.

The text mask is letters only. Overlay graphics are a second target, trained with the text on shared
features since 12-07 (the graphics output below); logos are overlay graphics.

| What | Text mask |
|---|---|
| Letters (glyphs and wordmarks) of overlay text, with the shadow, glow, outline or extrusion drawn on the glyph; a separator typed as a character inside a line of text (·, ｜, —). A typed dash or bar standing alone as its own element has the pixels of a drawn line and is "ignore" (owner 12-06; `synth2.BAR`) | yes |
| A mark in a text line: about the glyphs' height, on the line, next to letters (an emoji, an inline icon, a small logo beside a name) | yes, with its line |
| Any other mark or logo, at any size: alone, above or below its text (an icon over a name), or in the line but larger than two glyph heights. A logo can look like letters, so it is never taught as "not text" (owner 12-06, after the audit); it is the graphics output's target | ignore |
| A plate, box, card, bubble or bar behind text; a frame around text; a drawn line beside, under or between text (owner 12-06: lines belong to the graphics layer, the text mask is text only; this reverses the 12-03 ruling that a short separator is part of its text, and the "separators found" figure of sections 6 and 10 now counts lines the network still protects, lower being better); a decorative shape or drawing that is part of the picture | no |
| Text that is clearly on an object in the scene, at any size and however sharp (road paint, a shop front, a tail fin, a shirt print, a street sign on its pole, far signs, lanyards, book spines, screens and papers): pinned to one flat depth it would lift off its surface | no |
| Scene text that faces the camera flat and crisp, so that it could pass for an overlay (a label plate filling the view), and text whose kind cannot be told | ignore |
| Overlay text too small, faint or blurred to ask (the size and contrast rows below) | ignore |

*The table below is the record of 12-06 and 12-07. Since the night of 12-07 a logo or an icon that stands
alone is the text output's wherever it stands, and the second output holds the lines alone: read its rows on
corner logos and marks with "The one design" at the end of this section, which is the rule in force.*

**The graphics output (owner 12-06 night: both targets in one bank, tested together).** The owner's definition: a
graphic is the decoration around text, a separator of text, or a logo. The background of text is not one (owner
12-07, reversing 12-06: the output is for protection, and a large flat area pinned to the screen is not wanted). What else needs
protecting is judged by whether it is laid on the screen or part of the scene.

| What | Graphics output |
|---|---|
| A piece of a text drawing's plate map that carries no letters: the lines of a frame around text, a line beside, under or between text; a logo in a corner of the picture (`model2.corner_zone`): its own visible ink (owner 12-07; the rest of its solid shape, the hull of that ink, is "no": the host only reads the output and fills nothing); wherever the drawing changed the picture by 18 levels or more | yes |
| A drawn pixel that changed the picture less (a faint or see-through part, a soft edge); letters, on a plate or off one, across another drawing's plate or logo or painted over a logo's own ink, and a mark that is a stroke of its text line (each thing has one owner: the text output owns letters and what is typed in their line; the first trained net left the letters out of every plate while they were asked "yes" there and 'ignore' elsewhere, so protection is the two outputs together); what a frame encloses (the eye reads frame and inside as one box; a break of under `synth2.GAP` pixels in its line or a side cut off by the picture's edge does not open it, where the plate itself runs off the picture and the box so closed is under `synth2.WALLED` of the picture; a slit narrower than that break between two lines); a wordmark is a logo to the eye, and so is a brand mark that reads as letters but has a filled body, a box, a frame, a ring, a shield or a picture (only the marks sorted by eye into the logo bank's `letter_marks.json`, 657 of 3,041 in train and 99 of 435 in test, are pasted as text); a corner logo 16 to 32 network pixels across (its whole solid shape); what is left of a plate or line under 16 network pixels across (a stub, or a patch of a faint one: never 'no'); a HUD frame (laid on the screen, but none of the four; owner: too large to learn); a mark outside the corners that stands beside text, or one across the corner zone's edge | ignore |
| A background that is itself drawn (the `flat` and `dense` domains: clip art and line drawings), off the graphics laid on it. A scene's own lines and shapes are not laid on it, as scene text is not text (owner 12-07; from 12-06 it was all "ignore", which left a fifth of the pictures without a "no") | no |
| A plate, box, card, title bar or sign board that letters are drawn on (a piece of the plate map with at least `synth2.BACK` of its drawing's letter ink on it), however clearly it shows; the background's own content; the look-alikes that are part of the picture (corner dots, scene lines: sparks, wires; the corner blobs are no longer drawn, owner 12-06: flat colour shapes read as stickers); a corner logo under 16 network pixels across (owner 12-06: a small logo is filtered out, not protected; the size rule is the logos' alone, a plate or a separator of text is a graphic at any size); a mark outside the corners that stands without text (owner 12-06: a logo sits in the four corners, one in the middle mostly needs no protection) | no |

At the network's size a pixel is "yes" when a line covers at least half of it (`synth2.GRAPHIC`); a pixel less
covered is "ignore". The bank keeps `deco`, `deco_ignore` and `deco_piece` (each "yes" piece's number, so the
training does not look for the pieces on the CPU each step). Real frames carry no labels for this output yet
(104 corner-logo boxes only).

Where the text comes from decides how it is labelled:

1. **Text the generator draws is overlay text by nature, so it is "yes"** (by its size and contrast). The generator
   therefore draws only what a person editing a video would add, the way they would add it: a sign or board is
   level or turned flat in the picture by up to 30 degrees, and few are in perspective (`full_synth.PERSPECTIVE`;
   owner 12-06: of the real frames' tilted overlay titles, about 6 of 2,843 text boxes, none is in perspective,
   and perspective is what marks a real sign), but no blur of its own, no worn paint, no lighting or grain matched to
   the picture, nothing hiding part of it. Text in a place or a look no editor would choose is not drawn: as a
   positive it would teach the network that scene text is overlay text. The focus rule and the rule for small
   isolated scene text have nothing left to apply to.
2. **Text a source picture already carries is judged piece by piece** (owner 12-06, the last ruling of the day;
   it withdraws the size-and-clarity ruling of the same afternoon, under which large, sharp scene text was "yes"
   from a glyph height of 24 network pixels): real overlay text "yes"; text that is clearly on an object in the
   scene "no", at any size; scene text that could pass for an overlay, and anything unclear, "ignore". The owner's
   test is what protection would do: a protected sign is pinned to one depth and pops out of its scene. This
   holds for the backgrounds of the synthetic data as well: 29 background pictures with large, clear signs left
   the pools for the real-frame set (source `bg-signs`, 18 plain negatives and 11 with "ignore" boxes), and one
   film frame with huge letters is dropped.
   **Open condition (owner 12-06):** a sign the generator draws in perspective stays "yes" only if there is clear
   evidence that the network can tell it from a real sign in a scene: after training, drawn signs are found and
   real scene signs (the `bg-signs` frames, the scene boxes of the real frames) stay unprotected. Without that
   evidence the generator draws its signs flat or mildly tilted only.
3. **Real frames follow 2.** A real text box's strokes come from a pre-label network trained on this rule (letters
   only); a box whose kind is unclear is "ignore" as a whole.

This reverses "no overlay-vs-scene decision" (section 2) in part. The reason for that line stands: the two are
often hard to tell apart, which is why every unclear case is "ignore" and only clearly scene text is "no". That
the network can learn the clear cases is to be shown by a 500-step run against a 500-step control, not assumed.

Label audit rulings (owner 12-04, after "stop and audit"; research/p1/audit_decisions.md):

- **Focus:** text out of focus is not protected. Blurry text inside a background picture is "no" (as labelled);
  the generator labels the scene text it draws by the blur it gave it (its defocus plus the picture's final blur):
  sharp "yes", past the blur cut-off "no", between the two cut-offs "ignore". The cut-offs are set by the owner on
  a sheet of one sign at several blurs. The text-free test keeps the pictures whose only text is blurry scene text.
- **Small, isolated scene text:** text on signs, objects, clip art and drawings that is small (start value: glyph
  height under 16 px at the network's size) and isolated (a unit at most 3.6 glyph heights long, owner 12-04 audit 3
  D3: three CJK glyphs measure 2.7-3.2 h by font; no other text in reach) is "no", like the "K" on a drawn grenade. Overlays keep the size and contrast rows. The owner sets the
  numbers on a sheet of the labels that flip.
- **Plates (badge rule):** a caption box, title plate, lower-third bar or sign card is one with its text when it
  reaches no farther than ~1.5 glyph heights past it; farther, it is "ignore". The same rule for every drawer.
  "Past it" is measured from the text block (the box of all its lines in their direction), so a frame around two
  uneven columns or a divider between a name and its columns is inside; a plate whose text is all "no" is "no".
- **Shape, not opacity:** inside a glyph that passes the contrast test the target is its shape (coverage, soft at
  anti-aliased edges), however see-through it is drawn; contrast alone decides whether faint text is asked.
- **Lines:** real text-and-line combinations rarely run far past the text, so the generator does not draw them: a
  line beside, under or at the ends of text is placed from the text's rendered bounds and protected fully. The
  long-line row applies to real frames only.
- **Icons:** the icon fonts keep no letter or digit glyphs (中, 英, あ, ABC, ①, Ⓐ, ❶, ☰ ...); brand marks are sorted
  by eye, wordmarks and readable-letter monograms are text. Clip art with clearly readable letters is left out, checked by eye (the text detector flags
  almost every drawing at 0.6, so it cannot pick them).

- **Synthetic:** the generator draws every element with its own alpha, so each element's size and measured contrast
  decide its row. Each text element gets a unit id by the geometric rule. The drawn look-alikes the banks hold
  (Openclipart crowds and foliage, hatching, skylines, coral, Quick, Draw! doodles, drawn film frames) stay
  negatives, now consistently. The tilted-text, scene-text and scene-graphic-word "not protected" rules, their
  `free` maps, `FAINT_MIN` and `RESTYLE`'s near-background colours as positives go away.
- **Real frames:** relabelled to the same table. Every piece of text in the frame is marked as a box or polygon
  (overlay and scene alike); its strokes come from the current model's ink at every angle (prelabel), checked by
  eye, and its units from the geometric rule. Inside a box a pixel the prelabel marks clearly is a stroke, and every
  other pixel is **ignore, never "no"**: the current model barely marks light brush titles on bright skies (round
  6), and a "no" there would train the new model to miss exactly those. Only pixels outside every box are "no".
  The 818 frames already carry the overlay boxes; scene text is added.
- **Separators** (owner 12-03): a short one is no "no" because it looks like 一, —, ー, | or an underline next to
  glyphs, and it must be protected because the pin works one row at a time: an unprotected `|` between stacked
  characters is pulled forward on rows with text and left at the scene's depth between them, so it zigzags. Its
  alpha is added to the text's element (not an element of its own, which the per-element loss would weight up
  many times) and it joins the rows or columns it separates into one unit. A long line is decided as a whole, so no
  label edge falls inside one uniform line.
- **Ignore** is counted per run and per test group, in pixels and in elements, and has a limit: a run or a
  relabelled set past it is flagged, so hard text cannot quietly move into "ignore" (owner 12-03). The limit counts
  text only (owner 12-03, after the P0 review): ignored text pixels over the text pixels asked or ignored; the
  ignored icons are reported beside it, not in it, since large icons in the sum would hide a rise in ignored text.

Audit 2 rulings (owner 12-04, one by one; research/p1/audit2.md D1-D8), which refine the rules above:

- **Focus by height (D1):** about 40% of the signs the generator draws take a defocus that is a share of their glyph
  height (0 to .35 h, in full-size pixels); the rest keep the light blur. Scene text is "yes" under a blur of .1 h
  (its defocus and the picture's final blur together), "no" from .2 h, "ignore" between.
- **Small band (D2):** small, isolated scene text is "no" under 12 px, "ignore" from 12 to 16 px, "yes" from 16 px,
  so a line does not flip between "no" and "yes" on the measure's noise.
- **Hollow titles (D3):** a title drawn as an outline with a see-through inside is labelled by its outline only;
  the inside keeps the scene's depth.
- **Marks and plates (badge rule, L3):** one reach for both, 1.5 glyph heights (for marks replaced by the icon
  rule, audit 4 D6). A joined mark or plate becomes part
  of its text's element (the same element id in the maps) and unit, and joins only text of its own drawing (audit 3
  S8). A joined plate or mark unites the texts of its drawing it lies within 1.5 glyph heights of: a separator
  makes the columns or rows it separates one unit (section 9, item 4; audit 3 S3). A plate or mark too thin or faint
  to measure is the drawing's leftover ink (above), which replaces the thin-plate case of 12-04.
- **Look-alikes kept away:** the "no" look-alikes drawn into a picture with text (blobs, corner dots, scene lines,
  the HUD frame) are drawn after the text and left out within 1.5 glyph heights of it, so a negative never touches
  a positive.
- **No icon rows drawn (owner 12-04):** the generator no longer draws rows and columns of one repeated icon or shape:
  labelled "ignore", they taught the model nothing either way. The "ignore" row of the table still holds for real
  frames.
- **Close layouts (D4):** on about 8% of the pictures with text (15% before the common mix), separate pieces of text
  are set just past the unit rule's gaps (rows 1.2-1.6 h apart, past the 0.9 h band) (readout pairs, a label over its value, menu rows, map labels), so merges
  are measured and trained.
- **Common mix (owner 12-04, after the sheets: hard cases came far more often than in real video):** filmed
  backgrounds 55% (were 40%), the drawn and graphic pools 45%; one of the two vertical recipe slots goes to
  subtitles; scene graphics, signs, tilted lines and close layouts about half as often; thin scene lines ("no") in
  15% of the pictures (were 35%). Measured on 400 items:
  pictures with only level overlay text on a filmed background 22% (were 14%), with scene text 14% (23%), with
  vertical text 11% (15%), with 3+ units 16% (22%). Tilted text (10 degrees and more) is still in about 17%: most of
  it is overlay titles drawn at an angle, notices beside logos, and slight caption tilts that grow on portrait
  pictures at the network's size.
- **More vertical text, some with separators (owner 12-04, after the common mix):** three vertical recipe slots of
  twenty (one each from subtitles and logos). A vertical item is a character card 25%, the bank's decorated columns
  20% (lines beside them or a frame), the bank's plain columns 20%, or drawn columns 35%. Of the drawn columns, 60%
  have separators: a mark between each column's pieces (张三·李四, ・, ｜), or two to four columns with a thin line in
  each gap between them, about as long as the columns. Those lines are plates of the drawing: until 12-06 the badge rule made
  them part of their text's element and unit; since then they are graphics, text "no". A drawn column is cut short to fit the picture and never ends in a
  separator. Measured on 400 items: vertical text in 20% of the pictures (was 11%), 6.5% with a line joined to
  vertical text; level overlay text alone on a filmed background still 20%.
- **Separators in level text (owner 12-05, after measuring):** on 300 fresh vertical items the 500-step pair found
  the lines between columns 68-74% (their pixels 85-87%) while the columns beside them were found 96%; the labels
  (90% "yes") and the training points (a line's share of its element's ink) were not the cause, and level text had
  no separators at all. 16% of the pictures with text now also get a drawing with separators, from a random stream of
  its own (a picture without one is unchanged): half of them drawn columns with a line in each gap between them (the
  vertical lines were in about 1.7% of the pictures before; owner 12-05: the vertical separators were the problem),
  the rest level text with rules between the rows of a list or menu, a title between two short rules on its middle
  line (── TITLE ──), an underline, or bars between items on one line. Each line is a plate of its drawing within the
  reach rule, so it is part of its text's element and unit. Half of these drawings get faint lines (20-45 levels
  from what lies under them) and half thick ones (.08-.16 of the glyph size), the lines missed most (contrast
  under 20 found 57%, 6 px or wider 71%). Measured at 2000 steps on seeds 27 and 28: separators found 92% and
  90% (73% and 72% without the drawings, 86% with 8% plain ones), blob shares within seed noise.
- **Line spacing (owner 12-04, audit 3 D1):** real leading is 0.3-0.7 h, so a single cut between lines splits or
  merges evenly spaced rows by their caps and descenders. Lines under 0.4 h apart are one unit, over 0.9 h apart
  separate, and between the two the labels do not ask: the units are read at both gaps, and a cell or link the two
  readings answer differently is ignored. evaluate2 counts no merge of two units one at 0.9 h.
- **Unit areas and ignored neighbours (audit 3 S6, S7):** a unit's area holds its strokes from the host's cut (0.149,
  not the element's 0.25), so no anti-aliased "yes" pixel lies outside every unit; a link to or from an ignored
  cell is 'ignore', so a unit next to an ignored line or icon is not taught to stop there.
- **Large plates ignored whole (owner 12-04, audit 3 D2):** a board or bar reaching past 1.5 h of its text stays
  "ignore" as a whole, up to 12% of a picture.

Audit 4 rulings (owner 12-04, one by one; research/p1/audit4.md D4-D8, F1-F7):

- **One small block, one size verdict (D4):** the text of one drawing whose glyph heights are within 1.5 px of the
  drawing's takes the drawing's size verdict, so the evenly spaced rows of a small credit block are not split
  between "yes" and "ignore" by how their rows merged.
- **Reach per side (D5):** a plate's reach is how far it extends past the text block along and across the line
  direction, the farthest of the four sides (a straight distance reached 1.41 times farther at the block's
  corners, so an evenly padded box was ignored whole).
- **Icon rule (D6):** a mark joins its text when it lies within 1.5 h of it and is no larger than 2 h each way;
  larger, it is "ignore" ('size'). Plates keep the reach rule. This replaces audit 2's one reach for both.
- **Badges (D8; reversed on 12-07 night, see "The one design": a mark's label is its raw shape):** a badge's knocked-out letters (holes inside one filled outline, with any ink islands inside them,
  such as the counter of an A) are strokes of it; a wordmark of separate letters keeps its counters. A logo's pill
  is a plate, not part of its mark (F5); behind a letterless icon it takes the icon's verdict.
- **Consistent labels (F1-F7):** a unit a group joined holds the hull between its pieces, so the host's links can
  form it; an element whose ink lies in two units is split by unit; a stroke the host keeps that lies past every
  unit (the final blur, faint ink) joins its nearest unit by the straight path to it; ignore never covers a stroke;
  an element of a drawing with a drawer's direction takes that direction; outlined multi-line text draws its fill
  with its outline's line spacing (Pillow adds the stroke width to every line's step). Each is a check of the label
  gate (section 7).
- **Host resize:** the network's picture and every map at its size are reduced as the host reduces its band
  (`elements.area_mean`: the plain mean of the floor-to-ceiling window, the host's CellMean), not by OpenCV's area
  weighting, which differed by 8+ levels on 4-9% of a 1080p picture.
- **Train/test split (D6):** every background pool, the film plates and the clip art are split 90/10 by picture,
  near-copies kept on one side, and near-copies of the text-free test pictures dropped from both
  (`split_pools.py`); the overlay and logo banks are split by font family and mark. The bank draws from "train",
  the synthetic test from "test".

### Changes of 12-07

After the 500-step rounds of 12-07 (research `p2/m`) the owner made three ideas of the error analysis the rule, and
dropped a fourth:

| Change | What it does |
|---|---|
| Bare pictures (`synth2.BARE`, .25; one in six by slot since the third pass below) | This share of the pictures is a drawn or rendered ground with nothing on it, a quarter of them a small copy repeated over the picture; not in the separator extra. The choice has its own random draws: the other pictures are unchanged |
| A logo's ink (`synth2`) | A corner logo's "yes" is its own ink; the rest of its solid shape is "no" (first "ignore" for the host to fill; owner 12-07 evening: the host only reads the output, a ring's inside keeps its depth). This replaces the solid "yes" of 12-06 |
| The edge input (`model2.Net(edge=True)`, always on in `train2.py`) | The last feature blocks also read each pixel's distance to the picture's edges, so the outputs know where a pixel is. A checkpoint from before it still loads, without the input |
| A drawn ground is "no" for the graphics | See the table above |

Dropped: one merged output (the text's, also holding lines, decorations and logos). At 500 steps it found 52-66% of
the lines and 44-61% of the decorations where two outputs on shared features found 96-98% and 95-97%.

Scoring (owner 12-07): a false pixel is a "no" pixel more than 2 px from any ink, as `evaluate2.py` counts it; the
ring a protected stroke adds around itself is not counted.

Line-art negatives (owner 12-07, `synth2.BARE_DOMAINS`): two thirds of the bare pictures are clip art and line
drawings (the `flat` and `dense` domains; one in five before, `flat` only), about 17% of all pictures. At 500 steps
(research `p2/m/dom5.log`, one seed, 30 pictures a domain) the text output's false pixels on `dense` grounds fell
from 13.5 to 8.5 per mille; `flat` (9.7 to 9.3), the other domains and the text found did not move beyond the
difference between two like runs (about 2.5 per mille on these domains).

After Gemini's review of 12-07 (`GEMINI_P2_REVIEW.md` in the main checkout; each claim checked in code or counted):

- A logo without a word on a pill or bar of its own: the piece under the mark is its background, "no" (it was
  "yes" in 3.5% of the pictures; the trained net traced plates' rims and small buttons).
- A corner logo's credit line is a drawing of its own (drawn into the mark's maps, a credit in another corner made
  the mark one "beside text").
- Corner logos sit in the corners of the picture inside black letterbox or pillarbox bars (`synth2._active`), and
  the corner zone of the labels is measured there. The host does nothing for it: it reads the graphics output,
  and the network sees the bars. Whether it learns this is measured (logos found on pictures with bars).
- `train2.graphic_loss` takes its hardest pixels 2 px or more from any graphic or "ignore" pixel.
- Counted and not changed: no plate piece with under a tenth of its drawing's letters in 400 pictures; 2 of 162
  line pieces under one network pixel thick, neither lost to "ignore" (so 4K hairlines are not in the bank).
- The research scores now follow `evaluate2.py` (`p2/m/score2.py`: the host's picture, a blob of 125 network
  pixels, the text output before and after the host's grouping). By them the old 8,000-step net has a false blob
  in 12% of the pictures (37% on clip art, 43% on dense line art), and the host's grouping halves the false
  pixels (0.80 to 0.42 per mille) but leaves the blobs (12.3 to 12.0%).

Second pass of 12-07 (the rest of Gemini's review and an audit of the evening's code):

- A plate piece that a whole letter is drawn on is the background of text however little of the drawing's ink it
  carries (the box of a short line beside a long one); so is the tile under a drawing's mark. A whole letter is
  told by its thickness, not its area: an outline or glow joins a word into one piece.
- `synth2.BORDERED` (.3) of the filled plates behind letters get a thin line of another colour along their rim,
  "no" with the plate: the graphics output traced plates' rims, and a framed plate's rim is locally a frame line.
- A tiled bare picture mirrors each copy (a plain repeat had a hard seam every copy); a bare picture is not
  blurred by the HUD draw; a badge's filled holes are "no" like the inside of a ring.
- Corner logos under black bars: margins and size by the picture inside the bars (by the whole picture's, large
  marks crossed the zone's edge and were "ignore"); the bars are found by the shorter of the two dark runs.
- `train2.graphic_loss`: its graphics per connected piece (a 1,500-pixel logo counted 37 times a 40-pixel line
  beside it), the stroke output's blob term on the plane, the hardest share counted on the far pixels alone.
- `train2.element_target`: a stroke's soft edge (opacity under half) takes half the margin. Pushed a whole margin
  above its share it came out 2 to 3 native pixels fat, the ring measured on 12-07.
- `model2.Net(logo='graphic-half')`, a trial: the graphics plane at half size from the features before the fine
  blocks, which stay the text's.
- Measured, not changed: between text and a graphic beside it 74-86% of the ground is "no" (the review expected
  almost none). The host's grouping with a confident seed cell (0.75, grown from 0.45) and a borrowed unit only
  within 2 native pixels removes little more than the plain grouping (false 0.60 to 0.55 per mille, blobs 15.0
  to 14.0% on the 8,000-step net; research `p2/m/hyst.py`).
- The research scores before this pass drew every test picture at 1920x1080 (`Pictures2(N, ...)` takes N as the
  batch that shares a shape). `p2/m/score3.py` draws every shape, 200 pictures of each drawn domain, and gives a
  sign test picture by picture.
- Still open from the review: the hardest-pixel share for the stroke margin and the unit cells; a fixed number
  of text pictures in every batch when the share of bare ones changes (text-free pictures are 40% of the bank);
  the graphics score and the larger test set inside `evaluate2.py`; hairlines of a 4K picture (a "yes" needs
  half a network pixel covered).

A bare picture has no look-alikes either (review 12-07: corner dots, scene lines and a HUD frame were still drawn on
it, and the frame is graphics "ignore").

Third pass of 12-07 (late; the owner lifted "the host only reads the output", so the host may apply the corner
zone; the rest of Gemini's review, each claim measured before a change):

- **Two graphics maps that do not depend on position** (`synth2._finish2`, beside the combined `graphic` map, which
  is unchanged bit for bit): `deco`, the lines, frames and decorations (a mark's ink "no", its faint parts
  "ignore"), and `mark`, every mark's ink wherever it stands, sized as a corner logo is. A logo in a corner, an icon
  beside a title and the icon of a scene graphic are the same shape and have the same label; the host keeps the
  found marks nine tenths of which lie in the corners of the active picture (inside black bars, which it has to
  find). The bank stores both pairs.
- **`model2` kind `graphic-two`**: two planes at half size from the features before the fine blocks, no
  edge-distance input anywhere (the same mark was "yes" near a corner and "no" a little further in, and the
  input told the text output where a pixel is). `train2.py --graphic graphic-two` trains them against `deco` and
  `mark`; `--no-text-edge` keeps the input out of the text output for the other kinds.
- **`train2.py --hard`**: half the mean of the hardest .2% of a picture's far pixels is added to the stroke
  margin, and of the hardest 1% of its "no" cells to the unit cells.
- **One picture in six is bare, by slot** (`synth2.BARE`, `BARE_BLOCK`; it was a quarter by a draw: with the "none"
  recipe 40% of the pictures had no text, and a batch's count of text pictures varied).
- **Tiled drawn grounds under text** (`synth2.TILED_TEXT`): 15% of the pictures with text on a drawn ground get
  the repeated ground only bare pictures had, so repeated line art is seen beside real text.
- **A glow's faint surround is graphics "no"** (`synth2.LETTER`): the letters' "ignore" starts at a quarter of
  their opacity. Nearly without effect on the generated pictures (844 network pixels in 60 pictures).
- **A pasted corner mark is shrunk to fit the corner zone** (audit: on a portrait picture 2 of 17 crossed its
  edge and were "ignore").
- Measured and left: the "yes" threshold of half a network pixel (of 880 separator lines 121 had no "yes" pixel,
  3 of them because of the threshold; the others were never a graphic at the picture's size, faint lines that
  are "ignore" by the contrast rule); the gap between a vertical card's columns and its lines (77% "no", 23%
  "ignore" within 8 network pixels of both).
- Not changed: the graphics term weighs ground and graphics evenly whatever the share of bare pictures. A logo
  recipe's strip can still lie on a black bar (the combined label is "no" there).
- Open: the graphics score and the larger test set inside `evaluate2.py` (its corner-logo figures read a
  two-plane net's marks plane); the host's bar detection and corner rule; a whole-desktop capture's own icons in
  the corners; patches of hatching inside a filmed picture.

After Gemini's second review of 12-07 (each claim checked in code or measured):

- **Bars.** The generator's bars were 6-15% of the height or 8-20% of the width, so a logo inside them still lay
  in the whole frame's corner zone and "logos found on pictures with bars" tested nothing. `full_synth._crop` now
  also draws an upright video in a wide frame (30-36% a side), `synth2._active` accepts side bars up to 40%, and
  a logo recipe's strip is laid inside the bars (`corner_strip`). The research scorer finds the bars on the
  picture itself (`score3.host_active`: a row or column whose 98th percentile is at most 16) instead of reading
  the generator's rectangle.
- **A mark's fine gaps are "ignore"**: the gaps of a logo's ink under about three network pixels across (a
  closing of the ink), which an output made at half size cannot follow. A ring's wide inside stays "no".
- **`graphic-two` weighs its two terms a half each**, as much together as the one graphics term of the other
  kinds.
- **`train2.py --count-blob`** (an arm): the stroke output's blob term counts the pixels over the cut in squares
  of 15, 27 and 41 network pixels and holds the fullest under 60. Measured on the term it replaces: a false curve
  of 363 pixels at twice the cut cost .14, hatching of 310 pixels .04; with the count 1.5 and 3.1, a 41-pixel
  stroke .04, a clean ground .005. The review's figure for the old term (.005) was too low, its point holds: the
  old term follows a window's mean opacity, the score counts pixels over the cut.
- Not done: the context's pooling replaced by strided convolutions; a gate on the full-size skip by the context
  (`--skip none` is run as an arm); the graphics term's pieces found on the CPU each step.

Measured and approved (owner, 12-07 night). 1,000 steps of 16 on an 8,000-item bank of these labels, seeds 27
and 28, 450 fresh test pictures of 13 shapes (`p2/m/score3.py`); the old design is `graphic-shared` with the
edge input, the new one `graphic-two` (the graphics branch at half size, no edge-distance input anywhere, the
decorations and the marks on two planes):

| seeds 27 / 28 | old design | `graphic-two` |
|---|---|---|
| text found | 96.5% / 96.2% | 96.6% / 96.7% |
| text false, per mille (grouped) | 2.41 / 2.65 | 2.56 / 2.38 |
| pictures with a false text blob | 34.8% / 36.3% | 31.3% / 32.5% |
| graphics found | 78.3% / 77.9% | 82.4% / 82.5% |
| separators found | 91.0% / 93.1% | 95.4% / 95.5% |
| other decorations found | 79.8% / 80.8% | 87.4% / 87.6% |
| graphics false, per mille | 0.250 / 0.194 | 0.294 / 0.292 |

- **Approved**: the `graphic-two` design, the stroke output without the edge-distance input, the label and data
  fixes of this section and of the third pass, and the scoring method. The host may apply the corner zone and
  find the black bars (the "host only reads the output" requirement is lifted).
- **Kept as options, not adopted** (seed 27 alone): `--count-blob` (weight .05: pictures with a false text blob
  31.3% to 8.7%, text found 96.6% to 88.1%; weight .01: no effect) and `--hard` (blob 31.3% to 8.2%, found 96.6%
  to 89.0%) both trade found text for fewer false pieces at this length; `--skip none` showed no difference.
- **Not measured yet**: a lone logo or icon as the text output's, with `graphic-deco` as the graphics output
  (below). `graphic-deco` gets no experiment of its own (owner: it is the same thing as that design's second
  output).

#### The one design (owner 12-07 night, after Gemini's two answers)

The owner asked why a logo is not found with the text, an emoji being so like one. Gemini's answer, checked
against the code: the merge trial of that morning (`TEXT_MASK_MERGE`, research only) failed for reasons of its
own, each now fixed.

| the trial's fault | now |
|---|---|
| the merged ink had no element, so the per-element term never saw it | a lone mark is an element like a word |
| it had no unit: the unit head was taught "no" on a logo the stroke output was taught "yes" on | the lone marks of one drawing are one unit of their own |
| one shape was "yes" in a corner and "no" in the middle | the same label wherever it stands; no position input |
| the lines and frames went into the stroke output too | they stay the lines output's |

The owner then asked for one clean base: this design alone, without the options and kinds the paragraphs above
name. `--logo`, `--graphic` and its kinds, `--lone`, `--hard`, `--count-blob`, `--count-weight`, `--skip none`,
`--no-text-edge`, the edge-distance input, the corner-zone labels and the bank's `graphic`, `mark` and
`lone_unit` maps are gone from the code; commit `d6feb1388` is the last that holds them (and the last that loads
the nets of the table above).

- **Output 1, compact signs**: letters, the icons and emoji in a text line (as before), and every mark that
  stands alone: a logo, an icon over a name, a graphic of the scene. A lone mark is sized as a glyph is: "yes" when the lone marks of
  its drawing together are at least `synth2.LONE_MIN` network pixels across (the glyph height's line, 8; an icon
  that joined its text line does not count) and it shows by `YES_C`; smaller or fainter it is "ignore", never "no".
  Until the night of 12-07 the line was 32 pixels (owner 12-06: a small logo is not protected); the owner took
  Gemini's point that the band between an icon in a text line and a logo was a grey zone. A pasted mark that holds
  letters (the logo bank's `text_marks.json`), a badge with a body too, is a unit with letters; only a mark
  without letters is wordless. Its unit bridges as
  text `LONE_H` network pixels high does, so a logo does not take the lines around it into its unit. A mark whose
  own line runs under a word beside it shares that word's unit.
- **A sixth plane on the unit head**, "this cell's unit holds no letters" (the bank's `wordless`: 1 in a unit of
  lone marks alone, 0 in a unit with letters, ignore elsewhere). The host keeps a unit with letters anywhere,
  and a wordless one only in the corners (`model2.corner_zone`) of the picture inside its black bars, which it
  finds itself (owner: the bars are the host's work).
- **Output 2, lines**: one plane made at half size from the features before the fine blocks and enlarged
  to the network's size, where its labels, loss and score are. "Yes" is a line, frame
  or decoration beside text; letters and marks are "ignore" in it (each thing has one owner); a plate or pill
  is "no" in both outputs. A pasted mark is labelled by its raw shape: the holes of a badge, its
  knocked-out letters, are not filled (owner 12-07 night, with Gemini, over the ruling of 12-04). Every target lies beside a unit of output 1, so the host can give a line
  its neighbour's plane and drop a line far from every unit.
- **The context's steps down are 3x3 convolutions of stride 2**, not average pooling (Gemini: pooling blurs
  the thin strokes the context is meant to tell from texture).
- **The blob terms count pixels** (`train2.count_blob`): the pixels of the far ground over the cut, counted
  softly in squares of 15, 27 and 41 network pixels and strips of 9 by 41 both ways; the four fullest windows of
  a shape are held under 60 pixels. This replaces the window-mean term with its 24 turned bands, for the stroke
  output and the lines output alike. The lines output also averages each "yes" piece on its own (the bank's
  `deco_piece`) and half its ground term is the hardest 0.5% of the far ground.

After Gemini's third review (12-07, late night; the owner: its advice is followed, and the four rules he put
to it are settled as it ruled):

- **A lone mark without letters** is "yes" from `WORDLESS_MIN` (12) network pixels across, one with letters
  from 8: a dot 8 pixels across has nothing to tell a pasted sign from a rivet of a drawn ground.
- **A solid mark's deep fill is "ignore"**: ink more than `MARK_RIM` (3) network pixels from every edge of the
  mark's ink. Its rim and the edges of its knocked-out letters stay "yes". A filled badge with letters cut out
  and a pill with letters painted on it look the same, and the pill is "no"; the fill between them is
  "ignore". The 3 pixels are network pixels each way, whatever the picture's shape, and the fill is counted
  with the ignored marks, not as ignored text (Gemini's fourth review).
- **A frame as large as the picture is "ignore" by its size**, whoever drew it: its box spans over
  `FRAME_SPAN` (.6) of the picture's width and of its height inside the black bars, or it encloses over
  `WALLED` of it. A HUD's frame stays "ignore" as before.
- **A graphic of the scene stays "yes"** while the generator draws it flat and unlit, as an overlay looks. A
  mark in perspective, lit or printed on an object is "no" like scene text (no such mark is generated).
- **The host keeps a wordless unit** in the corners, or within about 6 cells of a unit with letters (an icon
  over a name in the middle of the picture). Only the scorer does this so far (`p2/m/score5.py`).
- Label faults fixed: what a frame encloses is found on the frame alone, not on the backgrounds of text (a box
  near two edges of the picture closed and went "ignore"); a unit that letters reach by a cell of their ink is
  not wordless; where the stroke output is "yes" the lines are "ignore" at the network's size too; a logo of
  the bank that is plain bars is not pasted (15 of 3,041).
- **The count term** is zero under the cut: a pixel counts by a sigmoid .25 logits wide centred on the cut,
  less .05, never under 0. The form before was centred under the cut, so a clean ground at a third of the cut
  summed to 89 "pixels" in a 41x41 window, over the margin of 60: the term pushed the whole picture down, which
  is where the 8 points of found text went. Squares of 15, 27 and 41 are held under 60, and 24 turned bands of
  5x105 (every 5 pixels) under 55. Measured at any angle and place, before the weight: a straight 1-pixel line
  of 125 pixels costs .85 to 3.3, one of 40 pixels .14 to .31, a disc of 49 pixels .29, one of 149 pixels 5.6.
  The bands before (8 of 7x65 under 36) held a whole 49-pixel disc, so their margin overrode the squares' 60
  on compact pieces, and a 40-pixel line cost .76 (Gemini's fourth review). Its own numbers were 4x105 every
  10 pixels; measured, a tenth of the 125-pixel lines then fell between the bands (under 51 in any, one 21),
  so the band is 5 wide and set every 5.
  An empty plane costs 0. The weight is .04 (Gemini's start, not measured), raised from 0 over 250 steps.
- **The wordless term** weighs a wordless cell 7 times a cell with letters (they are 25 to 1).
- **The lines term** is weighed .4 in the total; its hardest share starts 3 pixels from a line (the plane is
  made at half size and enlarged, so a found line carries a quarter of its level 2 pixels away); a picture
  that asks nothing of it (a real frame) is left out of its mean.

The first baseline (12-08; `bank_c17`, 16,000 items; seeds 27 and 28, 2,000 steps of 24; `p2/m/score5.py` on
450 fresh synthetic pictures, figures as seed 27 / seed 28 at 2,000 steps, the domains weighed by the bank's
shares):

| | |
| --- | --- |
| text found, after grouping | 90.5% / 90.3% |
| false text, per mille | .45 / .44 |
| pictures with a false text blob | 12.0% / 11.5% (37 to 40% at 500 steps, 14 to 15% at 1,000) |
| lines found; pictures with a false line blob | 97.8% / 98.1%; 7.8% / 8.5% |
| lone marks found | 71.2% / 71.3% |
| by domain, text found | live 95%, 3d 95%, 2d 85%, dense 81%, flat 79% |
| by domain, pictures with a text blob | live 4-5%, 3d 10-12%, 2d 17-21%, flat 22-27%, dense 28-29% |

The audit of it (`p2/m/audit_c17.py` and the scripts beside it; `GEMINI_BASELINE_AUDIT.md` in the main checkout):

- **The two seeds fail on the same pictures** (false pixels per picture correlate .91; 63 of the 86 and 78
  pictures with a blob are the same): the faults are in the pictures and their labels, not in the draw.
- **70% of the false blobs lie on plain ground**, on small drawings of the ground that look as a pasted logo
  does; the lone marks are found worst in the same domains (flat 54%, 2d 52%).
- **Large text is the text that is missed**: of the text 48 network pixels high or more, 47% of the elements
  are found whole (86% of those of 24 to 48). By the drawer that made it (`audit_drawer.py`), over half of the
  missed pixels of such text are the characters beside a pasted brand mark and the wordmarks drawn as text
  (`_paste_mark`: 31 elements, 59% found); decorated titles are 4 elements.
- **A fifth of the blobs lie within 8 pixels of text.** They are not ink the labels dropped: of their 12,232
  pixels 21 are in any drawing's text or mark map (`audit_near.py`). On large glyphs the output fills the gaps
  between the strokes and runs past their edge.
- The host's corner rule removed 1.3 points of the pictures with a blob and cost 3 points of lone marks.

After Gemini's fifth answer (12-08, on that audit; each claim checked in code or measured). This was round c18;
its wordless weights, its size cap and its lone-drawing 'ignore' were replaced after the sixth answer, below:

- **The wordless plane is asked on every asked cell.** Outside the units a cell holds no letters; asked in the
  units alone, nothing told the plane that a drawing of the ground has none, and of the units' cells 25 hold
  letters to one that does not, so on a false unit it said "letters" and the corner rule let it pass. A cell of
  a wordless unit weighs 7, one of a lettered unit 5, the ground 1 (`train2.losses`). The labels are unchanged.
- **A lone compact drawing on a flat ground is "ignore"** in the text output (`synth2.lone_drawings`): on a
  drawn ground that is flat (70% within 12 levels of its commonest colour), a piece that stands free, 12 to 96
  network pixels on its shorter side and at most 480 on its longer, when there are at most 6 of them. Not on a
  filmed or rendered ground, not on a pattern of copies. Gemini's form (the whole ground at most three compact
  pieces) fired on none of 400 training pictures; this one fires on 24 of 56 flat pictures, 2 of 54 2d, 2 of 51
  dense, none of live and 3d. The wordless plane is asked there like anywhere off the units.
- **A large element weighs more**: from 512 pixels by the root of its size over 512, at most 4 (`A_LARGE`,
  `A_TOP`). A title of 15,000 pixels weighed as a word of 64.
- **A watermark's soft dark edge is part of its shape** (`synth.logo`): cut at .35, its skirt darkened the
  picture by up to 50 levels with no label.
- **The score by domain after the host's rule** is printed (`score5.py`): this is what the product shows.
- Not done, and why: *more decorated titles* (the missed large text is not theirs, see above); *drawn pixels the
  picture does not show labelled "ignore"* (21 pixels of the blobs near text lie on any).

The fifth answer's changes trained (round c18, 12-08; bank of 16,000, two seeds of 2,000 steps; the old net scored
on the same new test labels, seed 27 beside seed 27). New seed 27 / new seed 28 / old seed 27, mix:

- text found 94.3 / 94.2 / 90.4%; false .60 / .52 / .41 per mille; pictures with a text blob 18.4 / 14.1 / 11.6%;
- flat: found 88.3 / 88.4 / 79.2%, blob pictures 37 / 30 / 23%; dense: found 88.1 / 87.8 / 80.9%, blob 43 / 38 / 29%;
- lone marks found 82.0 / 82.3 / 72.0%; lone-mark cells called wordless 53.1 / 58.5 / 78.9%; letters called
  wordless 1.6 / 1.6 / 1.5%; lines found 97.4 / 98.2 / 97.8%, line-blob pictures 6.7 / 5.8 / 7.8%.

Reading: the three changes together moved the net toward 'yes': more text and marks found, more false pixels in
every domain (sign test, old fewer on 48-69 of 100 pictures per domain). The wordless plane got worse on lone
marks. The old net's blob pictures barely changed on the new labels, so the lone-drawing 'ignore' covers few of
them. Not known: which of the three changes does what (they were trained together), and whether the new net is
better or worse than the old at an equal false rate. The 4,000-step run was not made (owner).

After Gemini's sixth answer (12-08, on round c18; `GEMINI_C18_AUDIT.md`), each point checked first:

- **The cut swept** (32 to 128 on the grouped opacity's mean, each domain equal): at the first baseline's false
  rate (.61 per mille) round c18 found 88.4% for 87.0%, with 20.2% blob pictures for 17.4%. Mostly a shift toward
  'yes', not a gain.
- **The wordless term in three parts** (`train2.losses`, `WORDLESS_IN`, `WORDLESS_FLOOR`): the batch's mean over
  the wordless units' cells and its mean over the lettered units' cells counted alike, and the cells outside the
  units weighed by the cells plane's probability that they are in one. Round c18's one mean left the units a
  fiftieth of the term, lettered cells 12 to 1 after its weights (7 and 5 on 1 to 16). Gemini's floor for the
  outside cells, .02, would leave 50 tempted cells 12 to 1 under 30,000 others: .002.
- **The size weight's cap 2, and a ring in the margin term** (`A_TOP`, `RING`): half the term is the background
  within 12 pixels of an element, each pixel weighed as the heaviest element in reach.
- **The lone-drawing 'ignore' taken out of the labels.** It covered an eighth of the ground blobs.

Round c19 (those changes on the first baseline's bank; seeds 27 / 28, beside the first baseline's seed 27 on the
same pictures): text found 93.3 / 93.0% for 90.4%; false .35 / .39 per mille for .45; blob pictures 13.0 / 13.4%
for 12.0%, with the host rule 9.9 / 11.7% for 11.2%; lone-mark cells called wordless 85.1 / 85.4% for 78.9%;
letter cells called wordless 5.1 / 4.4% for 1.5% (worse; not explained). At an equal share of blob pictures (17%)
it finds 90.1% for 86.2%: a gain, not a shift. False blobs (seed 27, the audit's pictures): on the ground 116
(first baseline 173, round c18 253), near text 39 (58, 113). Vertical text is found as well as level text (95.3%
and 92.5%). Text 8 to 10 pixels high: 75% found, 31% of the elements not at all.

The seeds: over three rounds the two seeds differ by at most .2 points of text found, .08 per mille false,
4 points of blob pictures and 5 points of the wordless plane. From here one seed an arm; a difference under
1 point found, .1 per mille, 5 points of blob pictures or 6 of the wordless plane takes a second seed (owner 12-08).

The overfit test (`p2/m/ofit.py`; round c19's seed 27):

- On 3,000 pictures it was trained on, three passes, the net does as on pictures it never saw: 92.5% found,
  .34 per mille false, 10.0% blob pictures (test: 93.3%, .35, 13.0%). More pictures would not help; the errors are
  of fitting.
- Trained 1,500 steps more on its 192 worst pictures alone (53% of the wrong pixels of the 3,000): found 80.0 ->
  98.5%, elements whole 48.5 -> 99.4%, text under 10 pixels 52.8 -> 99.5%, contrast under 24 78.4 -> 98.8%,
  elements of 48 pixels and more whole 32.0 -> 99.6%, false 2.35 -> .05 per mille, blob pictures 46.9 -> 0%.
  Nothing is out of the net's reach at 960x544. It does not show that a clash of labels can be learned: 192
  pictures can be learned by heart.

Decided on that (owner 12-08), for round c20:

- **The characters under a corner mark are not drawn** (`synth2._paste_mark`; they were most of the missed text
  of 48 pixels and more, and no overlay looks so).
- **A lone compact drawing called a logo is accepted.** A map of them (a rule for compact pieces standing free on
  a flat ground) with a training switch to leave them out was written and taken out again unused: the rule
  covered 8 of round c19's 116 ground blobs, and about half of the 40 largest (by eye) are copies on a tiled
  ground, which must stay 'no' (a pattern protected whole).
- **Tiled grounds doubled** (`TILED_TEXT` .3, `BARE_TILED` .5): about a fifth of the pictures.
- **One seed to 4,000 steps**, scored at 2,000 and 4,000 beside round c19. Hard grounds mined with the trained net
  are for the round after.

Round c20 (seed 27; the new test pictures, so round c19's figures differ from those above). Round c19 / c20 at
2,000 steps / c20 at 4,000, mix, after grouping:

- text found 93.7 / 92.8 / 95.1%; false .35 / .28 / .28 per mille; blob pictures 11.1 / 9.8 / 8.2%; with the host
  rule 8.8 / 8.2 / 6.6% and false .25 / .23 / .23;
- flat: found 87.3 / 86.9 / 90.5%, blob pictures 25 / 18 / 20%; dense: found 89.1 / 87.4 / 90.2%, blob 31 / 23 /
  25%; 2d: found 88.2 / 86.3 / 90.5%, blob 16 / 15 / 18%; live: found 96.4 / 95.8 / 97.4%, blob 3 / 4 / 0%;
- lone marks found (host rule) 78.1 / 75.4 / 82.8%; lone-mark cells called wordless 98.3 / 97.2 / 92.8%; letter
  cells called wordless 4.6 / 3.8 / 3.4%;
- lines found 98.3 / 99.0 / 98.6%, line-blob pictures 6.4 / 13.7 / 4.0%.

Reading: the data (tiled grounds doubled, no characters under marks) cut the false pixels and the blob pictures
of the flat and dense pictures at 2,000 steps and cost a point of text found; the 2,000 more steps gave 2.3 points
of text found and no more false pixels (sign test, 4,000 against 2,000: no domain differs, p .08 to .73). The
checkpoint at 2,000 is at the full rate of a 4,000-step run, not a finished 2,000-step run (its line blobs, 13.7%,
show it). One seed. Not done: real frames.

Round c20's audit (4,000 steps beside round c19, the same 450 pictures):

- The cut swept: at round c19's share of blob pictures (14.6%, each domain equal) c20 finds 93.4% for 91.1%; at
  its false rate (.46 per mille) 93.4% for about 90.2%. A gain at every cut.
- Elements not found at all: text 5.2% for 7.4% (12 to 24 pixels high: 5% for 10%; 8 to 10 pixels: 20.7% for
  24.1%); text of 48 pixels and more found whole 78.0% for 74.0%; lone marks not found at all 18.6% for 19.6%,
  and at a contrast of 40 to 80 they are found at 40% (17 elements).
- False blobs: on the ground 106 for 153, near text 32 for 46, on a 'no' plate 9 for 12; pictures with one 68 for
  82. The 10 worst pictures hold 42% of the false pixels.
- The 40 largest ground blobs, by eye: copies of one piece on tiled grounds (a mirrored ornamental strip, a small
  building icon, a hatched rectangle, a round emblem: a few test pictures give most of them, one blob a copy),
  white houses of a painted landscape, the keycaps of a rendered keyboard, the outline of dark leaves.

- The count term at weight .05 and the hardest-pixel term each cut the pictures with a false text blob from 31%
  to 8-9% and the text found from 96.6% to 88-89% (1,000 steps, one seed); at weight .01 the count term did
  nothing. The base's weight (`train2.BLOB_WEIGHT`, .01) is a placeholder: its value needs a run of two seeds
  and at least 2,000 steps.
- A straight 1-pixel false line 125 pixels long puts at most 41 pixels in a square and 58 on a diagonal, under
  the 60 the count term allows: it is held by the per-pixel term alone, where the old turned bands caught it.
- On a clip-art ground a pasted logo ("yes") and a small drawing of the ground ("no") look alike. The measure
  is the false text pieces on the "2d" and "flat" grounds, read with the lone marks left out and after the
  host's corner rule (`p2/m/score5.py`).
- The strided context, the wordless plane and the lines output at this form have no figures yet.

Left for experiments or other work: the backbone's learning rate, a gate on the full-size skip by the context,
colour emoji in the generator (it draws none; the logo bank's marks are one-colour shapes), the sorting of
`letter_marks.json` by eye, the host's side (bar finding with a hold over time, the corner rule, the
line-beside-a-unit rule).

Open after the review of 12-07:

- `evaluate2.py` does not score the lines output or the wordless plane (its corner-logo figures went with the
  logo plane); the figures come from the research tools `p2/m/score3.py` to `score5.py`.
- Bare pictures are drawn in the test split too, so a quarter of the quick tier's 300 synthetic pictures hold no
  text; the tier must be packed again before its figures are compared with older ones.
- Everything of 12-07 was measured at 500 steps on 8,000-item banks with one seed.

## 5. Losses (they are the metrics) (history)

| Loss | What it asks | Its metric (section 6) |
|---|---|---|
| Stroke, per element | Each element's strokes covered, the element's loss normalised by its size with a floor (`1/max(size, A_min)`), so a small title counts as much as a big one but a speck does not count thousands of times more; the native head's samples are spread over the elements. | Element recall: share of elements with at least 90% of their stroke pixels protected. |
| False strokes, per picture | *Since 12-07 the windows count the pixels over the cut (`train2.count_blob`, "The one design" in section 4); the rest of this row is the term before.* The largest false blob in each picture is pushed under the cut: the predicted opacity on negative pixels is first averaged over blob-sized windows (a 500-pixel blob fills one, a stray pixel does not), then a soft maximum over the windows; plus the plain per-pixel term. The windows are a square and 24 thin bands (each 3 by 41 pixels, turned 7.5 degrees apart) laid so that every line position falls in one, so a thin false line at any angle counts as a compact blob does (audit F3, 6; the final audit of 12-05: four bands, level, upright and both diagonals, left lines at 15-40 degrees under the cut). Off the native points the opacity is taken as its bound, the larger of the lo and hi maps: the native pass takes hi = max(hi, lo), and nothing keeps lo under hi (12-05: held on hi alone, every false blob came from lo above it). | Blob share: share of pictures with a false blob of 500+ pixels. |
| Margin at the cut | Every network pixel of an element whose stroke target is at the cut above it: each native point of the element in that pixel, anti-aliased rims included, above its share of the cut, its own target opacity times the cut over the pixel's target, so the pixel's area mean passes when all its points do (owner 12-05: element recall counts every pixel at the cut, so the loss pushes them all; earlier the rims kept the plain loss so strokes would neither harden nor fill letter counters, which is now watched on the sheets; the final audit of 12-05: a fixed level left a 1 px stroke of a 4K picture, a quarter of its network pixel, at a mean of a third of the cut). Background 2 px or more from any ink (a stroke target over 5 of 255; ignored ink counts as ink) below it, by the bound above; each by a margin. Holding the bound from 2 px keeps every native pixel more than 2 px from ink, the ones the blob share counts, under the cut: a native pixel reads map cells up to 1 px from its network pixel (audit 6, 12-05). | Both of the above at the host's cut; closed counters (`closed3`) must not get worse (the `closed3` check is not built yet: until it is, counters are checked on the sheets). |
| Unit cells | Per cell: in a unit or not. | Unit recall: share of units found as exactly one component, judged on the cells that hold the unit's strokes (owner 12-04): a unit only names the plane its strokes take and protects no pixel itself, so the empty corners of its box ask nothing. |
| Links | Per pair of 8-connected neighbouring cells, at least one in a unit: same unit or not; a link between cells of two different units weighted up, as one wrong link merges them. | Merge rate (units sharing a component) and split rate (units over several components). Merges are split by drawing (owner 12-04): harmful when the component holds units of two drawings (their text can stand at two depths, and the host gives a unit one plane), harmless within one drawing (a menu's rows, a table's columns); a unit in a harmless merge counts as found in unit recall (owner 12-04). |

## 6. Evaluation

One harness (`evaluate2.py`), one frozen manifest, one JSON per checkpoint. The numbers are exactly the losses'
targets above, counted per element, per unit and per picture, at the host's cut, after the host's grouping rule
(section 8: a protected pixel in no unit is not protected), so element recall is what the host really protects:

| Tier | Time | Contents |
|---|---|---|
| quick | seconds | at least 400 text-free pictures (blob share), live-action films, photographs, textures and drawn pictures (2d-heldout, 2d-scene, dense, doodles) reported apart; 300 synthetic test pictures (element and unit metrics); 200 separator pictures, each drawn with separators (columns with lines between them, or level text with rules, dividers, underlines or bars; owner 12-05): the share of separator lines found (90% of a line's pixels), with the lines' and the glyphs' pixel recall shown; held-out real frames (element, unit, blob) join when P2 relabels them. Packed once into memory-mapped tensors and each picture at its own size; the networks run on the GPU (the native pass at each picture's own size, as the host: audit F1, 12-05), the grouping and blob counts on the CPU. |
| full | ~4 min | every test group, the live test (glyph recall, torn and missed, units), real titles, and the mask over time on real sequences (pixel flips, plane jumps) |

The text-free pictures were chosen free of overlay text only. Under the new job any sign, label or printed word in
them is a stroke, so they are re-checked by eye before they are frozen; a missed sign would count a correct model as
a false blob. Group size: with 120 pictures one picture moves blob share by 0.83 points, so three borderline
pictures alone would break the 2-point target; hence 400 or more.

In P1 (owner 12-04) the full tier is the quick tier plus a second live-film group: 227 crops of a live-action
travel vlog held out of all training (16:9, clear of its subtitles and channel mark, scene text re-checked by
eye), so a live-film picture moves blob share by 0.44 points instead of 3. The live test, the real titles and
the sequences were labelled for the old job (scene text "no"), so they join the full tier when P2 relabels
them.

Secondary only (shown, never decide): px/MP, live false pixels, mask overlap between runs.

Audit 2 (owner 12-04): the black frame is out of live films, and "live films all" (live films and live films 2)
is reported beside them (D5). The ignore limit is 6% of the text pixels, counted on text only: ignored plates and
icons are reported apart, and a run past the limit is flagged. Ignored ink is not background for the blob share.
Each packed tier part writes its manifest (code hash, sources), which the run key reads.

**Stability target** (the acceptance test of the system): two seeds of one recipe, ordinary kernels, within 2 points
on every blob share and on the separator lines found, 1 point on element and unit recall, 1 point on the harmful
merge and the split rates. Harmless
merges (one drawing's units) cost nothing, so the total and harmless merge rates are shown and never decide (owner
12-05); nor does the element coverage (the mean protected share of the elements), shown beside the recall because a
few elements near its 90% line decide it. A group whose step (one picture) is past its limit, such as the 34 pictures
of "live films", cannot show the target: it is reported "too small" and decides nothing ("live films all" does).
`exp.py` reports the target per arm.

**After P1 (owner 12-05, the review of the closing pair):** the recall over all synthetic elements hid a weak range,
the scores were totals only, and no real text was scored. The harness now also has:

- **Recall by bin:** element recall by the element's contrast (18-36, 36-60, 60 and more) and glyph height (8-12,
  12-20, 20 and more).
- **A low-contrast part:** 240 pictures of one plain line each, its colour 12-48 levels from what lies under it; the
  share of lines found (contrast 18 or more), and by contrast. `size_line.py` on the closing pair found plain 12 px
  text 32% at a measured contrast of 18-24, 45% at 24-36, 60% at 36-60. The "yes" line stays at 18 and the
  generator draws more such text first (owner 12-05); the line moves up only if 85% cannot be reached without more
  false blobs.
- **A real part:** the held-out labelled real frames (whole sources out of training). Overlay text is "yes" under
  the old labels and the new ones, so its recall counts now: the share of overlay cells holding a protected pixel,
  and the labelled lines hit and missed. False protection there waits for the relabel (scene text). The closing
  pair found 97-98% of the cells, lu27 94%.
- **Results per case:** each score also writes its counts per picture, element and line, and `exp.py` shows, beside
  the verdict, how many cases the arm has right and the control wrong, the reverse, and the sign test's p. The
  verdict's band was one picture wherever no runs differing only in their first weights existed.
- **Units a picture:** the predicted units per picture, mean and most, per part; real frames gave up to 54 for a
  plane table of 64.

*History: the logo plane below was removed on 12-07; a lone logo is the text output's.* Corner channel logos
without letters (owner 12-05): the closing pair protected the live test's logo anywhere from
0% to 99% by frame and seed, because "ignore" gives the output no target there. P2 tries a plane of their own
(`train2.py --logo`, `model2.Net(logo=True)`): one more output at the cells' grid, asked "is this a letterless icon
or logo" with the bank's `icon` map as its "yes". The stroke and unit outputs keep their
labels (the icons stay "ignore" there), so text does not have to share its output with logos. The score reports the
plane's recall on the synthetic test's corner icons and the share of text-free pictures where it fires in a corner
(`logo_recall`, `logo_false_share`). The arm is dropped if any text metric gets worse; how the host would use the
plane is decided after that. Three forms were measured on 12-06 (2,000 steps, one seed). Asked on every labelled
cell with a plain mean, the plane said "no" everywhere (recall 22%): icons are 0.03% of the pixels. Asked in the
corner zone only, with the icon pixels, the background and the hardest background each averaged on their own and
the distance to the picture's edges as an input, it found 91%, but false text blobs rose from 13.3% to 17.2%. The
form the code keeps reads the features without sending its gradient into them: text scores equal the control's,
recall is 82.5%, and it fires in a corner of 17% of the text-free pictures at a cut of 0.5. Other cuts and the
live test's logo frames are not measured, and the owner has not ruled on keeping it.

**Runs** (owner 12-07 night, taking Gemini's protocol over "one seed once two agree" and "500 steps to verify"): every comparison is two seeds of at least 2,000 steps of batch 24, scored at 500, 1,000 and 2,000; a batch of 24 holds 4 bare pictures and 20 others by the bank's slots (`synth2.BARE_BLOCK`), the same in every arm. A 500-step run only shows that the code runs.

**Decision rule** (owner 12-03, after P0's seed check): an arm runs on the control's seeds, and each run is set
against the control's run of the same seed, which saw the same training pictures. P0 found the pictures decide most
of what differs between seeds: the unfrozen pyramid's false-blob share moved 0.5 points between first weights on
pictures 27 and 6 points on pictures 28, but 3 to 9 points between the two picture streams. An arm is better (worse)
on a metric when it beats (loses to) the control in every pair by more than the noise band: the metric's step (one
picture, element or unit) or the largest spread between runs that differ only in their first weights, if larger.
It is adopted when it is better on its target and worse on no other metric (`exp.py`).

## 7. Workflow

- `exp.py <config>`: base recipe, arms (overrides), seeds. It waits while another python, ffmpeg or sunshine
  process holds the GPU, names runs uniquely (date-time-arm-seed), trains, scores, and writes one table with the
  verdicts and the adopt flag. Each run folder holds its config, the git commit and the run key: the hash of the
  code the trainer and evaluate2.py import, the bank's manifest and the tier's. A run with the same key in any
  experiment is reused, not run again; a noise band from runs of another code or tier is not used. The trainer
  writes a checkpoint every 500 steps (`--resume` goes on from one); scoring them as they land and stopping early
  are still done by hand (owner 12-03), not by `exp.py`.
- Screening: 500 steps per run. Final model: 2000 steps (owner 12-03), full tier, two seeds.
- Learning rate: warm-up (25 steps for every run length), constant, then a decay from half the steps (round c21;
  the last fifth before) (not
  today's cosine over each run's own length, `train.py`, which gives a 500-step run another path than a 2000-step
  one). A screen is the long run's prefix with its own short decay, so the two differ only in the decay.
- From the backbone only; no fine-tune chains. Speed: bf16 autocast, channels-last, real frames on the GPU (target
  2x today's 0.55 s/step, to be measured).
- A pre-rendered picture bank (owner 12-03): drawing pictures on the CPU holds training to ~0.5 s per step of 6 with
  the GPU ~8% busy, and a 500-step run then sees only 3000 pictures, few enough that which ones come last moves the
  result (P0). The generator renders a large bank once (pictures and labels at the network's size, by seed and
  index); runs read it, so they take larger batches (a run seeing four times the pictures in about the same time).
  The bank's seeds keep the pairing above: an arm and its control read the same pictures.
  Built in P1 (owner 12-04, `bank.py`): batches of 24, so a 500-step screen reads 12,000 pictures of a seed;
  each item also keeps 8,192 native pixels with what the native head reads there, so the native head trains
  from the start, at every source width, without the bank holding full-size pictures. A run reads a seed's bank in
  order and loops over it (D7: a 2000-step run reads a 12,000-item bank four times; the 500-step scores show any
  overfitting). Each seed folder has a manifest (n, code hash, sources, split); a bank is grown or resumed only by
  the same code and sources. A 12,000-item seed renders in about 17 minutes on 20 workers (31 before the 12-04
  speed-up).
- The label gate (owner 12-04, after audit 4): `label_gate.py` checks the generator's label invariants over 600
  items of each bank seed: every unit one piece of cells, the labels' own cells and links group into exactly their
  units, no kept stroke outside a unit or under ignore, no "yes" under the size or contrast line, no unit across
  two drawings, drawers' directions kept, no element across two units. A bank build runs it first and stops on a
  failure; each finding of a later audit becomes a check there, so an audit only needs to look for new kinds.
- No `MASK_*` switches; paths to outside data stay `TEXT_MASK_*`.

## 8. Host (new contract) (history)

- Network input: the band and the frame's squeeze, (544 / H) / (960 / W) (section 3).
- Network output: stroke bounds and features (one set), the unit cells and links, the wordless plane and the
  lines plane.
- Wordless units (12-07): a unit half of whose cells the wordless plane marks is kept only when nine tenths of
  its cells lie in the corners (`model2.corner_zone`) of the picture inside its black bars. The host finds the
  bars on the frame (dark rows and columns from the edges, held over time). Not built.
- Lines (12-07): a pixel of the lines plane takes the plane of the nearest unit; a line far from every unit is
  dropped. Not built.
- Native pass: as today with one small head; writes the stroke opacity and the matte.
- Grouping pass: connected components over the 136x240 cells in a unit, joined by their links (label propagation in
  a compute shader; its time measured). A protected pixel takes its cell's unit; if its cell is in no unit, it takes
  the unit of the nearest of its 3x3 neighbouring cells that is in one, so a serif reaching a pixel or two into the
  next cell is not cut off along the cell grid (a cell is 8x8 pixels at 1080p, 16x16 at 4K). A protected pixel with
  no unit in that neighbourhood, or in a unit past the plane table's size (e.g. 64, a sentinel of its own), joins
  no unit: it is not protected and keeps the scene's depth (owner 12-03). The count of such pixels is reported.
- Plane pass: today's count and resolve (`text_plane_rule.hlsl`) per unit instead of once; each unit's plane follows
  its goal with the contract's time constant. Units are matched to the previous observation's by pixel overlap
  (the last matte keeps each pixel's unit): a unit most of whose pixels lay in earlier units, counted over all of
  them, inherits the plane of the earlier unit it overlaps most and follows its own goal from there, so a line that
  splits, or fragments that merge (three thirds into one), do not jump. A unit with no such predecessors takes its
  plane at once. The text game's helper mask is one unit.
- The pin: today one plane clamps the scene field near the text, with a margin growing 0.5 px per px away from it
  (`ui_pin_band_shared.hlsl`). Two units whose planes differ by d px cannot both hold closer than about 2d + 2 px.
  There the **nearer plane wins** (owner 12-03): the field is bound by every unit's plane and margin, and where the
  bounds cross the nearer unit's bound holds. The slope stays at 0.5, so the draw's 11-step inverse stays exact;
  the farther unit's edge is pulled slightly forward.
- The draw stays as it is: `shared_pin_main_ps` samples every pixel through the pinned field
  (`SharedPinSourceUV`), so per-unit planes reach the picture only through the pin's bounds, and a farther unit in a
  clash eases off at the 0.5 slope instead of tearing. Only the coverage diagnostic (`shared_pin_coverage_ps`, which
  today shifts by the one `plane`) reads the per-unit plane table.
- Owners to update when built: [Host SBS pipeline](../../docs/host-sbs.md#text-mask), the Depth Coordinate V2 contract,
  `HostSbsTextMaskGpuTest`.

## 9. Settled (owner 12-03)

1. **Text only.** Glyphs, wordmarks and marks next to text are strokes; every other drawing is "no", and letterless
   standalone icons and logos are "ignore" (section 4). This replaces the earlier "every drawing is strokes": the
   generator's drawn look-alikes and the drawn test groups are negatives again, drawings keep their depth relief, and
   no drawing needs a stroke label or a look test.
2. **Units by a geometric rule.** Strokes are one unit when they are bridged by a fixed rule on the glyph height h:
   along a line, gaps up to about 1.8 h; between lines, gaps up to about 0.5 h with the lines overlapping. "Along"
   and "between" follow each line's own direction, not the screen's: down a vertical CJK column, along a tilted
   sign. A caption's lines, a sign's lines and a logo with its word fall out of it; items set farther apart (menu
   entries, map labels, HUD readouts) are separate units. The same function labels synthetic and real pictures
   (the generator knows each line's direction; a real box gives it by its long side, or the labeller marks it);
   its constants are fixed in P0 with a sample sheet of units for the owner that includes vertical columns, signs
   tilted 30-60°, widely spaced titles and side-by-side HUD items. This replaces "lines that read together", which
   needs reading. **Signed off by the owner 12-03 at 1.8 h along and 0.5 h between lines** (sheet: HP and MP
   readouts apart, `x3` apart from `250 G`, a small label over its value apart, caption lines 0.5 h apart joined).
   Owner 12-04 (audit 3 D1): one across gap, 0.4 h, for elements and units; lines over 0.9 h apart are separate,
   and between 0.4 and 0.9 h the labels do not ask (section 4, line spacing).
   The generator keeps separate text objects out of each other's reach (half the along gap around each), so two
   objects never join by being stacked on or beside each other; real frames rarely do it.
3. **Grouping by cell links** (section 3), replacing centre + offset: no centre heatmap, no offsets, no unit cap in
   the network.
4. **A frame or badge and the text inside it are one unit**: a mark next to text is a stroke of the text's unit.
   (Reversed 12-06, section 4: frames, plates and lines are text "no".) So was a short separator or underline; a line running far past its text is "ignore" as a whole (section 4). A
   filled badge is a stroke as a whole (owner 12-03), so it moves with its text. Owner 12-04: the same rule for
   every box, plate and card in every drawer; the generator draws no line far past its text and protects the
   lines it draws with text fully.
5. **Lost strokes keep the scene's depth, and the nearer plane wins a clash** (section 8).
6. **"Ignore" has a limit**, and the size and contrast thresholds and the backbone's glyph-vs-line-art separation
   are measured in P0 before they are relied on. The limit (owner 12-03): ignored text pixels at most 6% of the
   text pixels (stroke plus ignored text) over the synthetic test, icons reported apart. The packed quick tier
   gives 0.31% for text; with icons in the sum it would be 7.4%, 6.5 points of them standalone icons.
7. **The label audit's rulings** (owner 12-04, section 4): text out of focus is not protected (a focus rule with
   an ignore band), shadow and glow are part of the glyph, the target is a glyph's shape not its opacity, rows of
   repeated icons or shapes are "ignore", icon fonts keep no letters, wordmarks are text.

## 10. Plan (history)

| Phase | Work | Done when |
|---|---|---|
| P0 | `evaluate2.py` with the quick tier and the new metrics (the full tier moved to P1, owner 12-03); the text-free pictures re-checked for signs and labels; `exp.py`; speed check; the generator labels by the table of section 4 (measured size and contrast) and emits unit ids by the geometric rule; separators folded into their text's element; the share of real text under 8 px measured and `size_line.py` ready (the size and contrast lines are set in P1, section 4); the backbone check (a stroke head on the frozen backbone, 500 steps, blob share on the drawn test groups: if drawings still fire, drawing negatives are weighted up or the context stage comes in); the ignore counts and their limit; a sample sheet of units for the owner. | Quick tier in seconds; the ignore limit measured; the backbone check decides the context stage and the backbone's training (section 3); the owner signs off the unit sheet. |
| P1 | New model and losses; the full tier of `evaluate2.py`, with more distinct live-film frames (34 in the quick tier once repeats were removed); the picture bank (section 7); train 500-step seed pairs, the first arm the stroke decoder without the picture skip; then the size and contrast lines set on the first pair that meets its targets (section 4). | The pair meets the stability target on the synthetic test, and element recall is at least today's; the lines are set. |
| P2 | First (owner 12-05, after the review of P1's closing pair): the evaluation additions of section 6, a noise pair for the verdicts' band, then longer training on a larger bank, more low-contrast text (`synth2.LOW`) and a logo plane, each one arm. Then real frames relabelled (scene text added; units by the rule); real frames in training. | One run meets "P2 acceptance" below. |
| P3 | Host: grouping, per-unit planes and the pin rule; export; 2000-step final pair; package; GPU test. | Live test: glyph recall and unit grouping at least today's; the owner's live check. |

**P2 acceptance** (owner 12-05; replaces "the pair meets the stability target": experiments run on one seed, and a
difference counts when it is outside the band of three runs that differ only in their first weights, judged
picture by picture). One run, with real frames in training, against the run without them:

| Area | Criterion |
|---|---|
| Real held-out frames, overlay text | Cells found at least 97%, lines missed at most 1% |
| Real held-out frames, scene text (relabelled) | Found more than the run without real frames, by the paired test |
| Real held-out frames, false protection (relabelled) | Less than the run without real frames, by the paired test |
| False blobs, all text-free pictures | Under 8% (12.2-12.4% at 2000 steps on 12-05) |
| False blobs, live films | At or under lu27's 3.5% (6.9-9.2%) |
| Synthetic text | Element recall, unit recall and not below the 12-05 band (93.8-94.9, 95.4-96.8). "Separators found" (90.1-91.9 then) is no target since 12-06: lines are graphics, and for the text output lower is better |
| Ignored text in the relabelled set | Under the ignore limit of section 4 |

Before P3 starts, apart from this: the mask over time for the new model (ink flicker, units that split, merge or
change identity between frames) and the network and grouping pass timed in TensorRT.

### Real frames, c17 against c20 (12-08)

The 256 held-out real frames (7 sources; the redesign's training reads no real frame, so all are unseen) and the 927
text-free pictures, one seed each. Labels are rough boxes: the sheets decide, the numbers only rank.

| | c17 | c20 |
|---|---|---|
| overlay cells protected | 93.9% | 94.8% |
| labelled lines hit (80% of their cells) | 93.4% | 95.4% |
| labelled lines missed (under 20%) | 1.7% | 2.2% |
| protected outside the labels | .84‰ | .63‰ |
| frames with a blob outside the labels | 21.9% | 15.6% |
| text-free: blob pictures | 8.3% | 7.3% |
| text-free: false pixels | .57‰ | .78‰ (drawn 2d 1.41 -> 2.34‰) |

What the sheets show: subtitles and big titles are whole in both; the misses are the small print of a portrait
slide shrunk to the network's size (the one source at 82%) and half-transparent corner watermarks; most of the
protection outside the labels is scene text (a boarding pass's print, brush characters on a flag, a phone screen),
which the labels do not hold; c20 adds a few patches on drawn hands and hair.

### Gemini's eighth answer, checked on real frames (12-08)

`p2/m/real_host.py`, `yi_test.py` (logs beside them), c17 and c20, no retraining:

- **The host's corner rule was missing from the real-frame and text-free scores.** With it (c20): real frames with
  a blob outside the labels 16.0% -> 6.6%, text-free blob pictures 7.4% -> 3.8% (drawn 2d 14.1% -> 8.1%); text found
  unchanged. c17 gains less (21.9% -> 12.5%, 8.6% -> 7.6%): its wordless plane was weaker.
- **A portrait frame fed upright** (960 high, 544 wide: as many pixels, squeeze about 1) instead of squeezed: on the
  32 portrait frames c20's lines hit 80% -> 100%, cells 81.5% -> 95.2%, no blob after the host rule. The network was
  never trained at that shape. So the portrait source's misses were the squeeze, not small print alone.
- **The character 一 is taken for a line.** Plain subtitles holding 一 on text-free film pictures (240 pictures, per
  character): 一 loses 7-20% of its occurrences outright (other characters 0-1.4%), its ink is 69-82% protected
  (others 98.5-99.9%), and the lines output calls it a line 78-97% of the time. c17, c19 and c20 are alike, so the
  ring margin of c19 did not cause it (Gemini's guess); the labels did: `_level_rules`' 'divider' and the bank's
  'time' decoration draw a dash about one glyph long on the text's middle line, a glyph gap away, often in the text's
  colour, labelled 'no'.
- Not true as told: that half the portrait source's misses were whole normal subtitles (they are found but for 一).

### Round c21: what it changes (12-08)

Owner's rulings after Gemini's eighth answer, and Gemini's ninth answer on the audit (`GEMINI_C21_AUDIT.md`):

- **Seven network shapes, nothing squeezed much.** A picture is read at the one of `elements.SHAPES` nearest its
  own width to height (`net_size`): 544x960 (9:16), 608x832 (3:4), 704x704, 832x608 (4:3), 960x544, 1088x448 (21:9),
  1344x384 (32:9), columns x rows. One set of weights. Every side is a multiple of 32 (the backbone halves five
  times; multiples of 16 failed) and no shape has more pixels than 960x544. The squeeze is at most 1.10 in the bank
  and about 1.22 between two shapes; the model still takes it. The bank's manifest lists each item's shape, a batch
  holds one shape (`train2.batches`: each shape's items wait in a line, in the stream's order), the tiers keep any
  shape in the level picture's array (`evaluate2._fold`). Shares in the bank: 16:9 62%, 9:16 13%, 3:4 7%, 1:1 5%,
  4:3 5%, 21:9 5%, 32:9 3%. **The host still feeds 960x544 squeezed: a c21 net is out of its training range on any
  stream that is not 16:9 until the host feeds these shapes.**
- **A short stroke beside text is text.** The owner: both outputs are protected, they were split because lines and
  letters look different, and a short dash looks like a stroke of 一. A line shorter than `DASH` = 2 glyph heights
  (2.4 since round c22, below)
  (dividers' short dashes, bars between items, a time card's dashes and end bars, the stroke under or beside a
  character card's name, an underline under one or two characters) is 'yes' in the text output and 'ignore' in the
  lines output; longer ones stay lines. No underline is drawn between 1.6 and 2.3 glyph heights, long dividers are
  2.2-3.5, so little sits at the boundary.
- **Portrait pictures** get normal subtitles half the time (they had only 'short' ones).
- **See-through names and titles:** 38% of the 'credit' and 'title' pastes at opacity x .30-.75. `LOW` stays off.
- **Grounds:** bare-picture domains 2d x2, 3d, flat x2, dense x2; the tiled share halved for 2d; grounds c20 put a
  blob on (mined by domain, read by eye, `TEXT_MASK_HARD_GROUNDS`) are drawn with chance min(30%, 1% a listed ground).
- **The alike planes** (Gemini's self-similarity layer): the coarsest features projected to 24, unit length; per
  cell the best likeness to any cell more than 2 away and the log of how much is alike; joined with zero-initialised
  weights, so the start is unchanged. The likeness (B x N x N) is worked out 4 pictures at a time under
  `checkpoint`: kept whole it cost 1 GiB and the run ran out of memory.
- **Weights and rates:** wordless term .35 lone / .45 letters / .20 off, the fringe of a unit out of 'off'; lone
  marks weigh 1.5 times; the backbone at 3e-4, the decay from half the steps.
- **Memory with seven shapes:** the card's kept blocks of one shape fit no other, so they are let go when the shape
  changes, and a step that still finds no room is done again from the same random state. A step takes .93 s (.5 s
  with one shape).
- **Measured and dropped:** a detail channel (the native brightness range inside each network pixel). On 216 real
  frames at about 1080p it tells overlay cells from 'no' cells worse than the small picture's own local range (AUC
  .922 against .965; .810 against .829 on the cells c20 missed) and adds nothing to it. Not known at 4K.

### Round c21: results (12-08)

One seed. Trained at batch 20 for 4,800 steps (the same 96,000 pictures as 24 x 4,000): at batch 24 the card filled
with seven shapes and the run stopped as too slow. Both nets are fed at the seven shapes and scored with the host's
corner rule (`score6.py` on 450 drawn pictures, `real_host2.py`, `yi_test2.py`; logs
`score_c21.log`, `real_host_c21.log`, `yi_test_c21.log`). The drawn pictures' labels follow c21's dash rule.

| | c20 | c21 |
|---|---|---|
| Drawn, mix, host rule: letters found | 95.1% | 96.3% |
| false, per mille | .25 | .17 |
| blob pictures | 7.9% | 5.8% |
| lone marks found | 81.2% | 83.6% |
| Lines output: false per mille / blob pictures | .077 / 5.1% | .042 / 2.9% |
| Text-free pictures, host rule: false per mille / blob pictures | .38 / 3.8% | .21 / 2.2% |
| of them drawn 2d | 1.07 / 8.5% | .60 / 5.2% |
| Real frames, host rule: cells | 95.6% | 95.6% |
| lines hit / part / missed | 97.1 / 2.2 / .7% | 96.8 / 2.7 / .5% |
| outside the labels, per mille / blob frames | .45 / 6.2% | .42 / 6.6% |
| 一 (122, wide): lost by the text output / called a line | 10.7% / 90% | 3.3% / 9% |
| 一: protected by either output / lost by both | 96.3% / 1.6% | 95.4% / 1.6% |

- Fewer false pixels picture by picture on 2d (44 against 26, p = .04) and dense (45 against 26, p = .03); live, 3d
  and flat are not told apart.
- By shape (host rule, letters found c20 -> c21): 9:16 92.1 -> 94.3%, 3:4 96.2 -> 96.9%, 1:1 89.3 -> 89.6%, 4:3 93.0
  -> 94.6%, 16:9 94.2 -> 94.7%, 21:9 97.2 -> 97.4%, 32:9 91.9 -> 94.5% (6 to 64 pictures a shape but 16:9's 280).
- The real frames are level within a line or a frame of 256: no gain there. Before the host rule c21 has more blob
  frames (18.8% against 11.3%); the rule drops them as wordless units.
- 一 moved to the text output as ruled, and the lines output no longer fires on letters (20% -> 0% of ordinary
  characters); what the two outputs protect together did not change.

### Round c22: what it changes (12-08)

Owner's rulings on c21's real-frame errors, the audit before the render, and Gemini's review of the plan
(`GEMINI_C22_PLAN.md`):

- **Only clearly readable text is 'yes'.** Text or decoration too faint to read at the picture's native size is
  'ignore' (`elements.ring_contrast` applies `faint`); readability is judged at native resolution, never on a
  shrunken sheet.
- **The dash boundary is 2.4 glyph heights** (`DASH`), and a band around it (`DASH_BAND`) is 'ignore' in both
  outputs; the rule holds for the bank's 'time' and 'deco' pastes and the cards too, and a vertical separator shorter
  than the band's upper end is not drawn.
- **Big scene characters behind a corner logo are not drawn** (owner 12-08).
- **See-through watermarks are not handled** (owner 12-08: they move, so two frames do not tell them from the
  picture). The generator draws none; a hardly visible one in a real frame is 'ignore'.
- **Glitch titles** (`synth2._glitch`): a quarter of the bank's 'title', 'short' and 'opening' pastes without a
  plate have the red channel shifted one way and green and blue the other by 3-10% of the glyph size (2 px at
  least), and up to three bands torn sideways by up to .15 of the size. Both shifted copies are 'yes'. The real
  frames' glitch titles were the boxes no net read a stroke in.
- **Real frames in training.** All 20 labelled videos (848 frames; the owner downloads new ones for the test), so
  the real part of section 6 has no held-out frame until those are labelled. `real_bank4.py` (research folder)
  builds the bank from the boxes and the nets' ink; three faults Gemini found in it are fixed: the wordless plane
  asks 'not wordless' on a text unit (it was 'ignore' everywhere), the ignore collar around a box stops at 2.5 glyph
  heights (it flooded along connected ink), a stroke's label is its ink's own opacity with the soft rim (it was a
  hard cut). Scene text on an object is 'no', never 'ignore'. Seven boxes of glitch titles got their strokes from a
  colour search (`real_fill.py`); a brush-like glyph on a red ground in one video stays 'ignore'.
- **Mixing** (`train2.batches`, `train2.Mixed`): `--real-n` 3 of a batch's 20 are real frames of the batch's shape,
  for a shape with at least 30 frames (16:9 and 9:16 here; 18 frames of other shapes are not read). Each frame is
  read some twenty times a round; each reading has its own gain (1 +- .12) and offset (+- 12 levels), the picture
  and its native colours alike.
- **A fault of the round:** the run began twice reading drawn pictures for the real items (`mixed_source`, with its
  test since). With every picture of one shape it would have trained without a real frame and said nothing.

### Round c22: results (12-08)

One seed, batch 20, 4,800 steps, as c21. The drawn pictures are new (`score6_pics_v3`: this round's labels), so
c20's and c21's figures differ from the table above. Logs `score_c22.log`, `real_host_c22_v3.log`,
`real_fit_c22.log`.

| | c20 | c21 | c22 |
|---|---|---|---|
| Drawn, mix, host rule: letters found | 89.9% | 91.1% | 90.7% |
| false, per mille | .25 | .17 | .20 |
| blob pictures | 8.0% | 5.7% | 7.5% |
| lone marks found | 80.8% | 83.2% | 83.7% |
| Lines output: false per mille / blob pictures | .053 / 3.9% | .028 / 1.8% | .023 / 1.4% |
| Text-free pictures, host rule: false per mille / blob pictures | .38 / 3.8% | .21 / 2.2% | .28 / 3.0% |
| of them drawn 2d | | .60 / 5.2% | .83 / 8.1% |
| Real frames c22 trained on (256, the earlier test videos): cells | 95.7% | 95.7% | 98.5% |
| stroke pixels protected, those 256 / the other 592 | 88.5 / 75.1% | 89.8 / 65.7% | 99.2 / 99.7% |
| false per mille in 'no', those 256 / the other 592 | .28 / 1.70 | .29 / 1.62 | .06 / .05 |
| blob frames, those 256 / the other 592 | 4.3 / 28.4% | 5.1 / 27.2% | .4 / .7% |

- **c22 learned its real frames; nothing here says it reads new ones better.** Every real frame scored is in its
  training set. The rows only show that the labels can be learned and the net has the room.
- **On pictures it has not seen it is level with c21 or a little worse**, inside what two seeds of one setting
  differ by: no gain from the real frames is shown, and no certain loss. The drawn 2d text-free pictures are where
  it is worse (three of twenty items a batch are no longer drawn; not tested).
- **Host variants on the 592 frames c20 and c21 never saw** (`real_fit.py`): keeping a weak stroke (opacity 16)
  joined to a strong one (50) inside a unit lifts elements protected whole from 58 to 80% (c20) and 62 to 80%
  (c21), for a third more false pixels (1.70 to 2.34 per mille, c20). The wordless gate for corner units (mean
  cells .75) changes almost nothing.
- Not counted apart: what the glitch titles and the seven filled boxes did. Open: labelled frames of new videos,
  the host rule in `evaluate2`, the host's seven shapes.

### Simplification of 9 December 2026: no link planes, no squeeze input

Rounds c23 and c24 are not yet written up here; their record is `GEMINI_C24_RESULTS.md` at the repository's
root (held-out videos at native size, the false protection by video).

Two parts of sections 3, 4 and 8 are gone:

- **The four link planes.** The host's units are the 8-connected pieces of the cells in a unit. With every link
  of round c24's net taken as joined, the protection on the 333 held-out frames was the same (strokes 98.27%,
  elements whole 92.3%, false pixels 52,787 against 51,603), and the units fell from 3,574 to 1,005: lines one
  under another are one unit now. With them went the link targets, the second reading of the units with lines up
  to 0.9 glyph heights apart joined, and its 'ignore' band.
- **The squeeze input.** A picture is read at the one of the seven shapes nearest its own, so it is squeezed by
  13% at most. The check on the held-out frames says little by itself (16:9 and 9:16 frames, a squeeze of 1).

Trial s1 trained c24's recipe on c24's bank without the links term and the squeeze input: held-out videos
strokes 98.8% against 98.3%, elements whole 92.2% against 92.3%, missed 1.1% both, false 0.33 against 0.34 per
thousand; unseen drawn pictures letters found 91.6% against 91.0%, false 0.26 against 0.33 per thousand;
text-free pictures with a blob 1.8% against 1.9%. One seed.

s1 also took the blob count out of the lines' term, and the lines' plane got worse (false 0.068 against 0.034
per thousand, pictures with a blob 4.7% against 2.2%): the count stays.

A checkpoint of before this day is still read (`model2.load` leaves its link planes and squeeze vector out).
Banks and tiers of before hold maps nobody reads now. Not done: the unit metrics of `evaluate2.py` still count
merges, which mean less now that lines join; a per-group rule in the host would have to split such a unit itself.
