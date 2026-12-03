# Text mask: training system redesign (proposal, 3 December 2026)

Goal (owner, 12-03): a stable training system to iterate quickly on, and a model whose job is simple enough to be
learned the same way every time.

## 1. The new job

The network finds text and groups it by its flow; the host gives every group its own depth plane.

- **Strokes.** The network marks every stroke of text and logos, at any angle, whether it is a subtitle, a title, a
  sign or a label in the scene, and every drawing's strokes (line art, doodles, icons; owner 12-03).
- **Groups.** It groups strokes that read together and must move together: a caption block, a title, a column, a
  sign's text, a logo with its word. A group is a "unit".
- **Planes.** The host computes one plane per group from the depth map under that group's masked pixels (today's
  plane rule, applied per group instead of once for all text), and follows each group's plane over time.
- **No overlay-vs-scene decision.** It is too hard to learn reliably (owner 12-03), and depth cannot make it either:
  measured on 818 real frames, overlay and other ink groups have the same depth contrast to their surroundings (AUC
  0.45-0.59; `research/live-round-20261202/depth_groups.py`). The per-group plane makes the distinction unnecessary:
  a sign's text sits at the sign's depth, a subtitle in front of the scene under it.

What this removes: the level-line region gate, the column region, the logo area and corner zone, tilted text and
scene text as negatives, rules about which text is "overlay", and the label conflicts between them. A false group now
flattens a small patch at its own depth instead of pulling it to the subtitle plane, so an error costs less.

## 2. Lessons from the old system, and the rule each sets

| # | What we struggled with | Root cause (measured) | Rule |
|---|---|---|---|
| L1 | Runs of one seed differed as much as seeds did. | GPU kernels are not deterministic; the model amplified the tiny differences (L2, L3). Deterministic mode would hide it, not fix it (owner: not relied on). | Robust by design; stability tested with two seeds on ordinary kernels against a fixed target. |
| L2 | Small differences flipped whole blocks on drawings. | A product of separately trained factors; the region was trained per cell but used as a window maximum (round 9). | Train the exact output the host uses. No hard max/min the loss does not see. |
| L3 | After the gate fix, ink decided half of what still differed. | Ink was not trained on drawings, the region not on free text: untrained outputs. | Every output pixel has a target, or a counted, small "ignore". |
| L4 | Label conflicts (scene-graphic words positive here, negative there) and rulings spread over generator code. | The overlay-vs-scene policy itself. | Gone with the decision. What is a stroke and what is a unit is one small table. |
| L5 | Real labels trained only the region; real frames could not correct the final mask. | Two label spaces. | One label space: strokes and units, for synthetic and real frames alike. |
| L6 | Logo trimming at inference only; two scalings in training, one in the host. | Train/inference mismatch. | Training does what the host does. |
| L7 | The packaged model is the end of a 9-round fine-tune chain. | Candidates were fine-tunes. | Every candidate from the backbone, one recipe. |
| L8 | Headline px/MP, live false pixels, small groups: 31-164% apart between runs of one recipe. | Means dominated by the largest blob, near-empty groups, 15-picture samples. | Metrics = the training goal, per element and per picture (section 6). |
| L9 | 75 minutes before an answer; env switches; 60+ scripts; name collisions; leftovers. | No experiment driver. | One config, one command, one table, tracked every 500 steps. |
| L10 | Recall fell late in training while false pixels fell. | Plain BCE, fixed cut, no balance. | Losses with a margin at the cut on both sides; recall and false strokes both gate a change. |

## 3. Model (new contract)

```
band 3x544x960 (area mean, as the host; no coordinate planes)
  -> PP-OCRv6 small stem + neck (kept: text prior; the time is in it)
  -> context: two stride-2 stages 136x240 -> 68x120 -> 34x60, a few 3x3 convs there, upsampled and
     joined back at 136x240 (receptive field: the whole picture)
  -> fine decoder: bilinear upsampling, stem and band joined, at 544x960
outputs
  stroke:  lo, hi, 6 features at 544x960  -> host's native pass + small head -> stroke opacity per pixel
  centre:  unit-centre heatmap at 136x240 (one peak per unit)
  offset:  2 planes at 136x240: from each cell to its unit's centre, in cells
```

- **No coordinate input.** Strokes, centres and offsets are all relative; with no overlay-vs-scene decision
  there is no position rule to learn, and extra input channels would break the pretrained first layer.
- **Whole-picture context.** A full-width subtitle spans ~180 of 240 cells; a cell at its end must see its
  centre ~90 cells away, or long lines split into units with different planes. At 34x60 a few convs reach the
  whole picture for little time.
- **Bilinear upsampling** as the base: a learned upsampling (conv + pixel shuffle) can oscillate 2x2 early,
  which widens `hi - lo` and so the number of pixels the native head must run on. It is an arm, not the base.

- One stroke output (text, logos and drawings alike); the native pass and its small head stay as they are, with one
  head instead of two.
- Grouping as in panoptic segmentation: the host takes the centre peaks (non-maximum suppression, a capped number of
  units), sends every protected pixel to the centre its cell's offset points at, and so labels every protected pixel
  with a unit. Works for tilted, curved and vertical text; no boxes.
- Cost: the backbone is unchanged; the logo decoder and the region heads go; centre and offset are two small heads.
  Measured before packaging against today's 0.497 ms decoder.

## 4. Labels

- **Synthetic:** the generator already draws every element with its own alpha. Each element gets a unit id (the unit
  is the block that reads together: the generator places lines into captions, titles, columns and sign blocks, and
  knows which belong together; a drawn object is one unit). Stroke target = the alpha of every text, logo and drawing
  element; negatives = the background, including the look-alike textures (foliage, crowds, hatching, coral, skylines)
  the banks already hold.
  The tilted-text, scene-text and scene-graphic-word "not protected" rules and their `free` maps go away.
- **Real frames:** relabelled to the same space. Every text block in the frame becomes a unit (overlay and scene
  alike), drawn as a box or polygon; the strokes inside come from the current model's ink at every angle (prelabel),
  checked by eye. The 818 frames already carry the overlay units; scene text is added.
  Inside a unit's polygon a pixel the prelabel marks clearly is a stroke, and every other pixel is **ignore,
  never "no"**: the current model barely marks light brush titles on bright skies (round 6), and a "no" there
  would train the new model to miss exactly those. Only pixels outside every unit are "no". Centre and offset
  are supervised from the polygon as usual.
- **Ignore:** where a labeller cannot tell, and the unmarked pixels inside a real unit; counted per run.

## 5. Losses (they are the metrics)

| Loss | What it asks | Its metric (section 6) |
|---|---|---|
| Stroke, per element | Each element's strokes covered, the element's loss normalised by its size with a floor (`1/max(size, A_min)`), so a small title counts as much as a big one but a speck or a dot does not count thousands of times more; the native head's samples are spread over the elements. | Element recall: share of elements with at least 90% of their stroke pixels protected. |
| False strokes, per picture | The largest false blob in each picture is pushed under the cut: the predicted opacity on negative pixels is first averaged over blob-sized windows (a 500-pixel blob fills one, a stray pixel does not), then a soft maximum over the windows; plus the plain per-pixel term. | Blob share: share of pictures with a false blob of 500+ pixels. |
| Margin at the cut | Stroke interiors above the cut and background at least 2 px from any ink below it, each by a margin; antialiased edge pixels keep the plain loss, so strokes neither harden nor fill letter counters. | Both of the above at the host's cut; closed counters (`closed3`) must not get worse. |
| Centre | Focal loss on the centre heatmap (one Gaussian peak per unit). | Unit recall: share of units found as exactly one group. |
| Offset | L1 from each stroke cell to its unit's centre. | Merge and split rates: units sharing a group; units split over groups. |

## 6. Evaluation

One harness (`evaluate2.py`), one frozen manifest, one JSON per checkpoint. The numbers are exactly the losses'
targets above, counted per element, per unit and per picture, at the host's cut:

| Tier | Time | Contents |
|---|---|---|
| quick | seconds | at least 400 pictures of live-action films, photographs and textures without text or drawings (blob share); 300 synthetic test pictures (element and unit metrics); held-out real frames (element, unit, blob). Packed once into memory-mapped tensors, scored on the GPU. |
| full | ~4 min | every test group, the live test (glyph recall, torn and missed, units), real titles, and the mask over time on real sequences (pixel flips, plane jumps) |

The negative pictures were chosen free of overlay text only. Under the new job any sign, logo, printed shirt or
icon in them is a stroke, so they are re-checked by eye before they are frozen; a missed sign would count a
correct model as a false blob. Group size: with 120 pictures one picture moves blob share by 0.83 points, so
three borderline pictures alone would break the 2-point target; hence 400 or more.

Secondary only (shown, never decide): px/MP, live false pixels, mask overlap between runs.

**Stability target** (the acceptance test of the system): two seeds of one recipe, ordinary kernels, within 2 points
on every blob share, 1 point on element and unit recall, 1 point on merge and split rates.

**Decision rule:** an arm runs on two seeds; it is better if both runs beat both control runs on a metric, or its mean
beats the control's by more than twice the control pair's spread, and no other metric gets worse beyond its spread.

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
- No `MASK_*` switches; paths to outside data stay `TEXT_MASK_*`.

## 8. Host (new contract)

- Network output: stroke bounds and features (one set), centre heatmap, offset.
- Native pass: as today with one small head; writes the stroke opacity and the matte.
- Grouping pass: centre peaks (capped, e.g. 32 units), each protected pixel's unit from its cell's offset. A pixel
  whose offset lands farther than a few cells from every kept peak (its peak missed or over the cap) joins no unit:
  it is not protected and keeps the scene's depth (owner 12-03), so a lost stroke is never pulled to a distant
  unit's plane.
- Plane pass: today's count and resolve (`text_plane_rule.hlsl`) per unit instead of once; each unit's plane follows
  its goal with the contract's time constant. Units are matched to the previous observation's by pixel overlap
  (the last matte keeps each pixel's unit): a unit most of whose pixels lay in an earlier unit inherits that unit's
  plane and follows its own goal from there, so a line that splits or merges for a frame or two does not jump. A
  unit with no such predecessor takes its plane at once. The text game's helper mask is one unit.
- The pin: today one plane clamps the scene field near the text, with a margin growing 0.5 px per px away from it
  (`ui_pin_band_shared.hlsl`). Two units whose planes differ by d px cannot both hold closer than about 2d + 2 px.
  There the **nearer plane wins** (owner 12-03): the field is bound by every unit's plane and margin, and where the
  bounds cross the nearer unit's bound holds. The slope stays at 0.5, so the draw's 11-step inverse stays exact;
  the farther unit's edge is pulled slightly forward.
- The draw: a protected pixel is drawn at its unit's plane (today one `plane` shifts all protected pixels,
  `host_sbs_shared_ui_warp.hlsl`), read from a small per-unit plane table.
- Owners to update when built: [Host SBS pipeline](../../docs/host-sbs.md#text-mask), the Depth Coordinate V2 contract,
  `HostSbsTextMaskGpuTest`.

## 9. Settled (owner 12-03)

1. **Every drawing is strokes.** Line art, doodles and icons are marked and grouped like text, and each group is
   flattened at its own depth. Consequences:
   - Unit = one drawn object (a doodle, a clip-art figure, an icon; an icon with its word is one unit).
   - The text-free drawing test groups (2d-heldout, 2d-scene, dense, doodles) are no longer false-positive tests.
     Blob share is measured on pictures without text or drawings: live-action films, photographs, textures.
   - Drawn backgrounds cut from animated films (`plates-drawn/` film frames) carry strokes nobody has labelled. In
     training they either get stroke labels (line-art extraction checked by eye) or are dropped as backgrounds; the
     generator's own drawings have exact alpha and stay.
   - A drawn frame can hold many units: the host's unit cap and its handling of small neighbouring units must cover
     animation, measured on drawn frames in P3.
   - Risk: a drawing's outlines are flattened 2 px in front of the depth under them while its fills keep their
     relief, which may look like floating wireframes. A look test in P0 decides it before any drawing is
     relabelled (owner 12-03).
2. **One unit per text block.** Lines that read together and sit together are one unit: a 1-2 line caption, a title
   with its subtitle, a sign's paragraph, a logo with its word. Separate items (menu entries, map labels, HUD readouts)
   are one unit each.
3. **A frame or badge and the text inside it are one unit** (owner 12-03), like a logo with its word: they share a
   centre, which one centre heatmap cannot split.
4. **Lost strokes keep the scene's depth, and the nearer plane wins a clash** (owner 12-03; section 8).

## 10. Plan

| Phase | Work | Done when |
|---|---|---|
| P0 | `evaluate2.py` with the quick and full tiers and the new metrics; the negative pictures re-checked for signs, logos and icons; `exp.py`; speed check; generator emits unit ids and all-text stroke targets; a sample sheet of units for the owner. The drawing look test: line-art masks of 2-3 animated clips through the helper-mask path, rendered as SBS pictures for the owner. | Quick tier in seconds; the owner signs off the unit sheet and the drawing look test. |
| P1 | New model and losses; train 500-step seed pairs. | The pair meets the stability target on the synthetic test, and element recall is at least today's. |
| P2 | Real frames relabelled (scene text added as units); real frames in training. | Pair meets the target on the real held-out frames too. |
| P3 | Host: grouping and per-unit planes; export; 2000-step final pair; package; GPU test. | Live test: glyph recall and unit grouping at least today's; the owner's live check. |
