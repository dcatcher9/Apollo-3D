# Text mask: training system redesign (proposal, 3 December 2026)

Goal (owner, 12-03): a stable training system to iterate quickly on, and a model whose job is simple enough to be
learned the same way every time. Every boundary the network must draw is one it can see: a "yes" and a "no" never
look alike in the picture, and what is unclear is "ignore" (owner 12-03, after two outside reviews).

## 1. The new job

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

## 3. Model (new contract)

```
band 3x544x960 (area mean, as the host; no coordinate planes) and the picture's squeeze (one number)
  -> PP-OCRv6 small stem + neck (kept: text prior; the time is in it), trained at 1.2e-4
  -> log(squeeze) times a learned 48-vector added to the neck
  -> context: a three-scale pyramid at 136x240, 68x120 and 34x60 (two 3x3 convs each), joined at 136x240,
     fed to both outputs
  -> fine decoder: bilinear upsampling, stem and band joined, at 544x960
outputs
  stroke:  lo, hi, 6 features at 544x960  -> host's native pass + small head -> stroke opacity per pixel
  unit:    at 136x240, per 4x4 cell: in a unit; linked to its right, lower, lower-right and lower-left
           neighbours (5 planes; with the links of the cells above and to the left, all 8 neighbours)
```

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
  each gap between them, about as long as the columns. Those lines are plates of the drawing, so the badge rule makes
  them part of their text's element and unit. A drawn column is cut short to fit the picture and never ends in a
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
  cell is not asked, so a unit next to an ignored line or icon is not taught to stop there.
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
- **Badges (D8):** a badge's knocked-out letters (holes inside one filled outline, with any ink islands inside them,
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

## 5. Losses (they are the metrics)

| Loss | What it asks | Its metric (section 6) |
|---|---|---|
| Stroke, per element | Each element's strokes covered, the element's loss normalised by its size with a floor (`1/max(size, A_min)`), so a small title counts as much as a big one but a speck does not count thousands of times more; the native head's samples are spread over the elements. | Element recall: share of elements with at least 90% of their stroke pixels protected. |
| False strokes, per picture | The largest false blob in each picture is pushed under the cut: the predicted opacity on negative pixels is first averaged over blob-sized windows (a 500-pixel blob fills one, a stray pixel does not), then a soft maximum over the windows; plus the plain per-pixel term. The windows are a square and 24 thin bands (each 3 by 41 pixels, turned 7.5 degrees apart) laid so that every line position falls in one, so a thin false line at any angle counts as a compact blob does (audit F3, 6; the final audit of 12-05: four bands, level, upright and both diagonals, left lines at 15-40 degrees under the cut). Off the native points the opacity is taken as its bound, the larger of the lo and hi maps: the native pass takes hi = max(hi, lo), and nothing keeps lo under hi (12-05: held on hi alone, every false blob came from lo above it). | Blob share: share of pictures with a false blob of 500+ pixels. |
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
- Learning rate: warm-up (25 steps for every run length), constant, then a short decay over the last fifth (not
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

## 8. Host (new contract)

- Network input: the band and the frame's squeeze, (544 / H) / (960 / W) (section 3).
- Network output: stroke bounds and features (one set), and the unit cells and links.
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
   So is a short separator or underline; a line running far past its text is "ignore" as a whole (section 4). A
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

## 10. Plan

| Phase | Work | Done when |
|---|---|---|
| P0 | `evaluate2.py` with the quick tier and the new metrics (the full tier moved to P1, owner 12-03); the text-free pictures re-checked for signs and labels; `exp.py`; speed check; the generator labels by the table of section 4 (measured size and contrast) and emits unit ids by the geometric rule; separators folded into their text's element; the share of real text under 8 px measured and `size_line.py` ready (the size and contrast lines are set in P1, section 4); the backbone check (a stroke head on the frozen backbone, 500 steps, blob share on the drawn test groups: if drawings still fire, drawing negatives are weighted up or the context stage comes in); the ignore counts and their limit; a sample sheet of units for the owner. | Quick tier in seconds; the ignore limit measured; the backbone check decides the context stage and the backbone's training (section 3); the owner signs off the unit sheet. |
| P1 | New model and losses; the full tier of `evaluate2.py`, with more distinct live-film frames (34 in the quick tier once repeats were removed); the picture bank (section 7); train 500-step seed pairs, the first arm the stroke decoder without the picture skip; then the size and contrast lines set on the first pair that meets its targets (section 4). | The pair meets the stability target on the synthetic test, and element recall is at least today's; the lines are set. |
| P2 | Real frames relabelled (scene text added; units by the rule); real frames in training. | Pair meets the target on the real held-out frames too. |
| P3 | Host: grouping, per-unit planes and the pin rule; export; 2000-step final pair; package; GPU test. | Live test: glyph recall and unit grouping at least today's; the owner's live check. |
