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
band 3x544x960 (area mean, as the host) + 2 coordinate planes
  -> PP-OCRv6 small stem + neck (kept: text prior; the time is in it)
  -> context: a few dilated 3x3 convs at 136x240 (receptive field ~ a third of the picture)
  -> fine decoder: learned upsampling (conv + pixel shuffle), stem and band joined, at 544x960
outputs
  stroke:  lo, hi, 6 features at 544x960  -> host's native pass + small head -> stroke opacity per pixel
  centre:  unit-centre heatmap at 136x240 (one peak per unit)
  offset:  2 planes at 136x240: from each cell to its unit's centre
```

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
- **Ignore:** only where a labeller cannot tell; counted per run, kept under 2% of pixels.

## 5. Losses (they are the metrics)

| Loss | What it asks | Its metric (section 6) |
|---|---|---|
| Stroke, per element | Each element's strokes covered, the element's loss normalised by its size, so a small title counts as much as a big one. | Element recall: share of elements with at least 90% of their stroke pixels protected. |
| False strokes, per picture | The largest false blob in each picture is pushed under the cut (a soft maximum over the picture's negative pixels), plus the plain per-pixel term. | Blob share: share of pictures with a false blob of 500+ pixels. |
| Margin at the cut | Positives above 38/255 and negatives below it by a margin. | Both of the above at the host's cut. |
| Centre | Focal loss on the centre heatmap (one Gaussian peak per unit). | Unit recall: share of units found as exactly one group. |
| Offset | L1 from each stroke cell to its unit's centre. | Merge and split rates: units sharing a group; units split over groups. |

## 6. Evaluation

One harness (`evaluate2.py`), one frozen manifest, one JSON per checkpoint. The numbers are exactly the losses'
targets above, counted per element, per unit and per picture, at the host's cut:

| Tier | Time | Contents |
|---|---|---|
| quick | ~1 min | 120 pictures each of live-action films, photographs and textures without text or drawings (blob share); 300 synthetic test pictures (element and unit metrics); held-out real frames (element, unit, blob) |
| full | ~4 min | every test group, the live test (glyph recall, torn and missed, units), real titles |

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
- From the backbone only; no fine-tune chains. Speed: bf16 autocast, channels-last, real frames on the GPU (target
  2x today's 0.55 s/step, to be measured).
- No `MASK_*` switches; paths to outside data stay `TEXT_MASK_*`.

## 8. Host (new contract)

- Network output: stroke bounds and features (one set), centre heatmap, offset.
- Native pass: as today with one small head; writes the stroke opacity and the matte.
- Grouping pass: centre peaks (capped, e.g. 32 units), each protected pixel's unit from its cell's offset.
- Plane pass: today's count and resolve (`text_plane_rule.hlsl`) per unit instead of once; each unit's plane follows
  its goal with the contract's time constant. Units are matched to the previous observation's by centre distance and
  overlap, so a plane follows its text; a new unit takes its plane at once.
- The draw: a protected pixel is drawn at its unit's plane.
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
2. **One unit per text block.** Lines that read together and sit together are one unit: a 1-2 line caption, a title
   with its subtitle, a sign's paragraph, a logo with its word. Separate items (menu entries, map labels, HUD readouts)
   are one unit each.

## 10. Plan

| Phase | Work | Done when |
|---|---|---|
| P0 | `evaluate2.py` with the quick and full tiers and the new metrics; `exp.py`; speed check; generator emits unit ids and all-text stroke targets; a sample sheet of units for the owner. | Quick tier <= 1 min; the owner signs off the unit sheet. |
| P1 | New model and losses; train 500-step seed pairs. | The pair meets the stability target on the synthetic test, and element recall is at least today's. |
| P2 | Real frames relabelled (scene text added as units); real frames in training. | Pair meets the target on the real held-out frames too. |
| P3 | Host: grouping and per-unit planes; export; 2000-step final pair; package; GPU test. | Live test: glyph recall and unit grouping at least today's; the owner's live check. |
