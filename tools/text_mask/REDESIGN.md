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
band 3x544x960 (area mean, as the host; no coordinate planes)
  -> PP-OCRv6 small stem + neck (kept: text prior; the time is in it), trained at 1.2e-4
  -> context: a three-scale pyramid at 136x240, 68x120 and 34x60 (two 3x3 convs each), joined at 136x240,
     fed to both outputs
  -> fine decoder: bilinear upsampling, stem and band joined, at 544x960
outputs
  stroke:  lo, hi, 6 features at 544x960  -> host's native pass + small head -> stroke opacity per pixel
  unit:    at 136x240, per 4x4 cell: in a unit; linked to its right, lower, lower-right and lower-left
           neighbours (5 planes; with the links of the cells above and to the left, all 8 neighbours)
```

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
rule holds at every source resolution); contrast is measured in display RGB at that size, never taken from the
authored opacity. In the generator it is the 90th percentile, over the element's footprint, of the largest channel
difference between the picture with the element and the clean background, so a thin or outlined glyph whose mean
colour is near the background still counts as clear. Real frames have no clean background: there it is the
stroke's 90th-percentile difference to a 4-pixel ring around it. The thresholds are start values; they are fixed on
the first P1 seed pair that meets its recall and false-blob targets (owner 12-03, after the P0 review): today's
model is no ruler for them, its row and column gate hides plain text (it finds 20% of plain 12 px lines).
`size_line.py` on that pair, plain text apart from outlined, puts each line where plain text falls below 85%
element recall, before P2 relabels the real frames.

The measures are in `elements.py` (with `test_elements.py`). An element is about one line: pieces joined within
1.8 h along the drawing's line direction (a letter-spaced title stays one) and 0.6 h across (a glyph's parts and
accents). Its direction is the angle whose rows across it are sharpest, searched near its main axis, level and
vertical (the main axis alone is skewed by lines of unequal length and diagonal for two columns side by side). Its
h is the median line height over 32-pixel stretches, each read with its neighbours so a large CJK glyph's stroke
bands do not count as lines. Ink is alpha >= 0.25 at the network's size, where a 1-pixel stroke of a 1920
picture is 0.5. A word of x-height only in a block whose lines are 4 px or taller is "ignore", not "no", so one
block never mixes the two; drawn pixels too faint or thin to belong to any element are "ignore".

| Element | Stroke target |
|---|---|
| Glyphs and wordmarks, any angle, overlay or scene, height >= 8 px and contrast >= 18/255 | yes (its alpha) |
| A mark, frame, underline or separator next to text (within ~1.5 glyph heights) that reaches no farther than that, in the same size and contrast | yes, part of the text's element and unit |
| A line that runs farther than ~1.5 glyph heights past its text (full-width rules, card and panel borders, column dividers across the picture) | ignore, the whole line |
| Glyphs 4-8 px high, or contrast 6-18/255 | ignore |
| Letterless standalone icons and logos (a play button, a star, a brand mark without its word) | ignore |
| Glyphs under 4 px or contrast under 6/255 | no |
| Drawings, line art, clip art, doodles, animation, hatching, skylines, crowds, foliage, textures, photographs | no |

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

## 5. Losses (they are the metrics)

| Loss | What it asks | Its metric (section 6) |
|---|---|---|
| Stroke, per element | Each element's strokes covered, the element's loss normalised by its size with a floor (`1/max(size, A_min)`), so a small title counts as much as a big one but a speck does not count thousands of times more; the native head's samples are spread over the elements. | Element recall: share of elements with at least 90% of their stroke pixels protected. |
| False strokes, per picture | The largest false blob in each picture is pushed under the cut: the predicted opacity on negative pixels is first averaged over blob-sized windows (a 500-pixel blob fills one, a stray pixel does not), then a soft maximum over the windows; plus the plain per-pixel term. | Blob share: share of pictures with a false blob of 500+ pixels. |
| Margin at the cut | Stroke interiors above the cut and background at least 2 px from any ink below it, each by a margin; antialiased edge pixels keep the plain loss, so strokes neither harden nor fill letter counters. | Both of the above at the host's cut; closed counters (`closed3`) must not get worse. |
| Unit cells | Per cell: in a unit or not. | Unit recall: share of units found as exactly one component. |
| Links | Per pair of 8-connected neighbouring cells, at least one in a unit: same unit or not; a link between two units weighted up, as one wrong link merges them. | Merge rate (units sharing a component) and split rate (units over several components). |

## 6. Evaluation

One harness (`evaluate2.py`), one frozen manifest, one JSON per checkpoint. The numbers are exactly the losses'
targets above, counted per element, per unit and per picture, at the host's cut, after the host's grouping rule
(section 8: a protected pixel in no unit is not protected), so element recall is what the host really protects:

| Tier | Time | Contents |
|---|---|---|
| quick | seconds | at least 400 text-free pictures (blob share), live-action films, photographs, textures and drawn pictures (2d-heldout, 2d-scene, dense, doodles) reported apart; 300 synthetic test pictures (element and unit metrics); held-out real frames (element, unit, blob). Packed once into memory-mapped tensors, scored on the GPU. |
| full | ~4 min | every test group, the live test (glyph recall, torn and missed, units), real titles, and the mask over time on real sequences (pixel flips, plane jumps) |

The text-free pictures were chosen free of overlay text only. Under the new job any sign, label or printed word in
them is a stroke, so they are re-checked by eye before they are frozen; a missed sign would count a correct model as
a false blob. Group size: with 120 pictures one picture moves blob share by 0.83 points, so three borderline
pictures alone would break the 2-point target; hence 400 or more.

Secondary only (shown, never decide): px/MP, live false pixels, mask overlap between runs.

**Stability target** (the acceptance test of the system): two seeds of one recipe, ordinary kernels, within 2 points
on every blob share, 1 point on element and unit recall, 1 point on merge and split rates.

**Decision rule** (owner 12-03, after P0's seed check): an arm runs on the control's seeds, and each run is set
against the control's run of the same seed, which saw the same training pictures. P0 found the pictures decide most
of what differs between seeds: the unfrozen pyramid's false-blob share moved 0.5 points between first weights on
pictures 27 and 6 points on pictures 28, but 3 to 9 points between the two picture streams. An arm is better (worse)
on a metric when it beats (loses to) the control in every pair by more than the noise band: the metric's step (one
picture, element or unit) or the largest spread between runs that differ only in their first weights, if larger.
It is adopted when it is better on its target and worse on no other metric (`exp.py`).

## 7. Workflow

- `exp.py <config>`: base recipe, arms (overrides), seeds. It checks for leftover processes, names runs uniquely
  (date-time-arm-seed), trains, scores the quick tier every 500 steps, stops a run early when a metric falls past a
  floor, and writes one table. Each run folder holds its config, the git commit and a hash of uncommitted changes.
- Screening: 500 steps per run. Final model: 2000 steps (owner 12-03), full tier, two seeds.
- Learning rate: warm-up, constant, then a short decay (not today's cosine over each run's own length,
  `train.py`, which gives a 500-step run another path than a 2000-step one). A screen is the long run's prefix
  with its own short decay, so the two differ only in the decay.
- From the backbone only; no fine-tune chains. Speed: bf16 autocast, channels-last, real frames on the GPU (target
  2x today's 0.55 s/step, to be measured).
- A pre-rendered picture bank (owner 12-03): drawing pictures on the CPU holds training to ~0.5 s per step of 6 with
  the GPU ~8% busy, and a 500-step run then sees only 3000 pictures, few enough that which ones come last moves the
  result (P0). The generator renders a large bank once (pictures and labels at the network's size, by seed and
  index); runs read it, so they take larger batches (a run seeing four times the pictures in about the same time).
  The bank's seeds keep the pairing above: an arm and its control read the same pictures.
- No `MASK_*` switches; paths to outside data stay `TEXT_MASK_*`.

## 8. Host (new contract)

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
   The generator keeps separate text objects out of each other's reach (half the along gap around each), so two
   objects never join by being stacked on or beside each other; real frames rarely do it.
3. **Grouping by cell links** (section 3), replacing centre + offset: no centre heatmap, no offsets, no unit cap in
   the network.
4. **A frame or badge and the text inside it are one unit**: a mark next to text is a stroke of the text's unit.
   So is a short separator or underline; a line running far past its text is "ignore" as a whole (section 4). A
   filled badge is a stroke as a whole (owner 12-03), so it moves with its text.
5. **Lost strokes keep the scene's depth, and the nearer plane wins a clash** (section 8).
6. **"Ignore" has a limit**, and the size and contrast thresholds and the backbone's glyph-vs-line-art separation
   are measured in P0 before they are relied on. The limit (owner 12-03): ignored text pixels at most 6% of the
   text pixels (stroke plus ignored text) over the synthetic test, icons reported apart. The packed quick tier
   gives 0.31% for text; with icons in the sum it would be 7.4%, 6.5 points of them standalone icons.

## 10. Plan

| Phase | Work | Done when |
|---|---|---|
| P0 | `evaluate2.py` with the quick tier and the new metrics (the full tier moved to P1, owner 12-03); the text-free pictures re-checked for signs and labels; `exp.py`; speed check; the generator labels by the table of section 4 (measured size and contrast) and emits unit ids by the geometric rule; separators folded into their text's element; the share of real text under 8 px measured and `size_line.py` ready (the size and contrast lines are set in P1, section 4); the backbone check (a stroke head on the frozen backbone, 500 steps, blob share on the drawn test groups: if drawings still fire, drawing negatives are weighted up or the context stage comes in); the ignore counts and their limit; a sample sheet of units for the owner. | Quick tier in seconds; the ignore limit measured; the backbone check decides the context stage and the backbone's training (section 3); the owner signs off the unit sheet. |
| P1 | New model and losses; the full tier of `evaluate2.py`, with more distinct live-film frames (34 in the quick tier once repeats were removed); the picture bank (section 7); train 500-step seed pairs, the first arm the stroke decoder without the picture skip; then the size and contrast lines set on the first pair that meets its targets (section 4). | The pair meets the stability target on the synthetic test, and element recall is at least today's; the lines are set. |
| P2 | Real frames relabelled (scene text added; units by the rule); real frames in training. | Pair meets the target on the real held-out frames too. |
| P3 | Host: grouping, per-unit planes and the pin rule; export; 2000-step final pair; package; GPU test. | Live test: glyph recall and unit grouping at least today's; the owner's live check. |
