# Metrics, gates, and baselines

This document owns automatic metric semantics and qualification. Dataset provenance lives in
[Datasets](DATASETS.md); exact artifact authority lives in
[Dump 3D format](DUMP_FORMAT.md).

## Decision model

The evaluator deliberately has no scalar quality score. Correlated metrics must not cancel each
other, and more stereo volume cannot buy permission for rivalry, topology failure, or missing
content.

Every entry in [thresholds.json](thresholds.json) has one scope and one role:

| Field | Meaning |
|---|---|
| `scope: style` | Describes visible stereo volume; never an unbounded reward |
| `scope: perceptual` | Candidate viewing-risk evidence; experimental until headset-qualified |
| `scope: conformance` | Exact renderer and transport contract evidence |
| `scope: gt-only` | Requires authenticated depth/disparity or authored-region reference |
| `scope: temporal-only` | Requires a sequence and does not become a single-frame model label |
| `role: hard` | Non-tradeable fail-closed constraint |
| `role: primary` | Independent quality axis used in a decision |
| `role: diagnostic` | Supports interpretation but cannot decide alone |

The current compact policy exposes 47 metrics across ten hard constraints, nine primary measures
and 28 diagnostics. There are no qualified training labels. A metric must explicitly declare both a
training label and `label_status: qualified`; all current perceptual candidates remain
experimental, so label export abstains.

Unavailable or insufficient evidence is `n/a`, never zero. A hard constraint with evidence cannot
be averaged away.

## Exact correspondence basis

The harness writes for each output pixel the place of the source that it shows, its column and its
row, both 0 to 1 over the source. A column beyond `[0,1]` lies beside the picture, where the draw
repeats the picture's edge. Per-eye clamp, fold, and Jacobian diagnostics keep these columns.
Stereo and comfort metrics invert both maps onto common source columns, output row by output row,
and measure actual `x_right - x_left` only on unique, mutually visible, in-range, forward-covered
correspondences. What belongs to such a place in the source, its depth or a text mask, is read at
the row that the maps name. Output-Jacobian weighting prevents a collapsed or expanded interval
from voting like ordinary area.

The existing `exact_*` disparity metrics use a 5120x2160 reference aspect. The
[depth setting](../../docs/host-sbs.md#depth-setting) is a percentage of the picture's own width:
5 % there are 3.75 % here for a 16:9 picture. Neither is a retinal angle. Headset FOV, display
geometry, and user calibration are required before a percentage can become a claim about comfort.

## Near and middle distances

Start with the shape of the subject, then look at how the same surface moves and settles.
The [focused runs](README.md#near-and-middle-distance-comparisons) exercise both a known
round shape and people with registered sensor depth. Compare both eyes on matching frames.
For a visual review keep the same disparity scale across variants and time. Inspect the
interior as well as the boundary. A strong silhouette can hide a flat face.

| Primary measure | Interpretation | Initial tolerance |
|---|---|---|
| `near_mid_order_pct` | Share of local depth orders preserved, higher is better | 1 percentage point |
| `near_mid_relief_error_pct` | Error in relative curvature, lower is better | 2 percentage points |
| `near_mid_relief_pct` | Amount of correctly directed curvature actually delivered, loss only | Larger of 15% of control or 0.002% of eye width |
| `near_mid_motion_p95` | Disparity change on moving points, lower is better | Larger of 10% of control or 0.01% of eye width |
| `near_mid_stop_p95` | Disparity change during the first three stationary transitions, lower is better | Same as motion |

The tolerances are provisional engineering choices. They have no headset calibration. A loss
of absolute relief counts as a cost even if reducing disparity made the moving image steadier.
Increasing absolute relief earns no win by itself. When shape and stability disagree, keep the
tradeoff visible. The existing transport, geometry and image-integrity checks still apply.

### What is measured

Recover each reference pixel center independently in both final host UV maps, before color
filtering, video encoding, client processing and headset display. For each eye, invert source
U along each output row. Follow V down that path and interpolate output X at the fractional
row that reaches the reference V. This gives both eyes the same source point even when their
output rows differ. Nearer is positive and disparity is `100 * (x_left - x_right) / eye_width`.
Require a single monotone run in each inversion. Reject uncovered samples, missing rows,
ambiguous overlaps and gaps. An isolated valid sample at a border or beside a gap
cannot provide an inverse, but a match to it invalidates a competing inverse on
either axis. The separate vertical misalignment check still measures the
difference between eyes on common output rows.

Use reference disparity or reciprocal metric depth, respecting the validity mask. Measure the
nearer two thirds of the reference P1–P99 range. The selection depends on scene geometry.
It does not segment people or assign distances in meters. Only declared depth ground truth
or a rendered depth fixture with required flow enables shape comparisons.

### Surface shape

Normalize reference nearness and measured disparity separately by their scene P1–P99 spans.
Use horizontal and vertical chords with radii of 1/60, 1/30, 1/15 and 1/8 of the shorter
dimension. Require continuous support throughout each chord. Break at an adjacent reference
jump of at least 4% of scene range. Require the center to differ from the mean of its endpoints
by at least 1% of reference range. This excludes planes and uniform slopes.

For each chord, compare the center with the endpoint that differs more in the reference.
Correct order earns one vote and a tie earns half. With reference rise `r` and measured
rise `d`, the relative error is `100 * abs(d - r) / max(abs(d), abs(r))`. Flattening
scores 100% error and a full reversal of equal strength scores 200%. A constant output on
a curved reference remains measurable. For absolute relief, average
`clip(sign(r) * d, 0, abs(r))` and multiply by the measured disparity span in eye-width
percent. This caps the contribution of overshoot. Clip results average eligible frames.

### Moving surfaces and recovery

Motion requires reference depth and authenticated previous-to-current flow. Sample current
disparity and reference nearness bilinearly at the fractional destination of each previous
pixel. Require an in-bounds point with valid values at every contributing tap. Use the nearest
pixel, with ties toward the higher index, only to check ownership and carry the recovery
window. Reject taps with missing or multiple owners. Reject a reference nearness spread of
4% or more across the footprint and an interpolated change above 1%, both relative to the
previous reference range. These checks isolate lateral motion at almost constant depth.
Real movement toward the camera needs separate visual review. The Bonn captures have no
ground-truth flow.

Every nonzero reference vector contributes to motion, including subpixel translations.
Follow each mover independently for up to three consecutive transitions at exactly zero flow.
Initial stillness and unrelated stationary backgrounds do not count as settling. Take P95
of absolute disparity change across points for each transition, then P95 of those values
across the clip. Keep `near_mid_motion` and `near_mid_stop` in the frame records. Count
`fresh` depth states after the first frame in `near_mid_reset_count`. Include the affected
transitions and inspect their frame IDs separately.
The scored artifact digest and measurement cache both cover `v2_state_*.json`.
Recapture both sides if the old run recorded hashes without those state files.

Require 256 chords per frame or 256 tracks per transition. The reported support count is
the peak across the clip. A/B and baseline checks also compare the exact eligible frame IDs.
Both sides unsupported gives no score. Losing frames on one side blocks a comparison.
Inspect changes in support within eligible frames as well. The frame check does not ensure
identical sets of individual points across renders. The relief images use the intersection
of the two valid disparity masks.

### Flat speed probe

The 24-frame synthetic `fast_motion` clip tests a translating flat block. In paired reports,
allow a diagnostic abstention only for insufficient `exact_polarity_ok` support on this
verified source (`clip_set_sha1` entry `502edfd9695d`). Require valid visible spread on
every frame in both runs and a maximum of 0.01% in the reference aspect. The report records
each affected side in `diagnostic_abstentions`. Missing measurements still block comparison.
Any supported treatment reversal remains a hard failure. No other check or clip is exempt.

## Spatial style and risk metrics

| Metric | Meaning | Preferred direction |
|---|---|---|
| `exact_visible_pop_spread_pct` | Source-structure-supported p0.5–p99.5 exact disparity spread | Higher, after all safety axes pass |
| `exact_negative_disparity_pct`, `exact_positive_disparity_pct` | How far the scene comes out of the screen, and how far it goes back behind it: Jacobian-weighted p99.9 of the signed disparity | Follow the depth setting |
| `exact_over_3pct_area_pct` | Mutually visible area with more than 3% disparity | Follows the depth setting |
| `exact_common_shift_p95_pct` | How far beside its own place both eyes together show the picture | Lower |
| `exact_mapping_stretch_pct` | Repeated/low-Jacobian source mapping | Lower |
| `exact_mapping_fold_pct` | Reversed coordinate steps | Lower |
| `warp_cross_row_shear_severity_pct` | Unsupported displacement change between adjacent rows | Lower |
| `experimental_stereo_window_crossed_burden_pct` | Crossed disparity actually cut by a lateral stereo window | Lower |
| `interocular_phase_orientation_burden_pct` | Registered equal-detail phase/orientation disagreement | Lower |
| `interocular_exposure_rivalry_burden_pct` | Source-relative exposure disagreement between eyes | Lower |
| `interocular_color_gain_rivalry_burden_pct` | Source-relative opponent-color disagreement | Lower |
| `exact_disparity_plateau_far_pct`, `exact_disparity_plateau_near_pct` | Rendered share pinned to an endpoint | Lower when real depth was lost |
| `exact_disparity_plateau_far_depth_span_pct`, `exact_disparity_plateau_near_depth_span_pct` | Depth range swallowed by each plateau | Lower |

`exact_visible_pop_spread_pct` can increase when disparity clips into endpoint plateaus; always read
it with the plateau fraction and swallowed-depth-span metrics. The span is a share of the range of
`base_parallax_*.f32`, the scene's shift that the depth formula makes. It cannot see relief that is
already flat there or in the network's depth; compare `raw_*.f32` when attributing upstream
flattening.

The [placement solve](../../docs/host-sbs.md#placement-from-missing-coverage) moves both eyes
together to cover gaps that stereo projection exposes at outlines. This can change local size
and shear. Common shift measures how far this moves the picture from its original position.
It can stay near zero even at high disparity on an uninterrupted surface.

The cross-row shear metric complements stretch/fold: stretch and fold inspect horizontal mapping
inside one row, while shear detects a whole row jumping sideways. It excludes source-supported
horizontal boundaries and remains diagnostic pending broader headset qualification.

Disocclusion bad-fill remains a standalone falsifier. Mono input cannot authenticate newly exposed
background, so an automatic score could punish plausible fill or reward copied foreground. It is
not in the compact gate or training-label export.

## Renderer and state conformance

Before anything is measured, `run_eval.py` holds every picture to the rules of the
[Dump 3D format](DUMP_FORMAT.md#fields): the limits of the depth fields, the state record with the
setting and the time it was made for, and the map of the draw, which has to follow from the fields
to 0.02 pixels of the source. A picture that breaks one of them ends the run with exit code `2`.
The formula itself is not calculated a second time.

| Metric | Contract |
|---|---|
| `exact_binocular_support_pct` | At least 80% mutually visible unique-source support |
| `source_coverage_pct` | At least 99% supported interior reproduction within 4/255 luma |
| `image_integrity_pct` | At least 80% exact mapped-source texture integrity |
| `source_coverage_worst_patch_bad_pct` | At most 20% bad area in the worst local patch |
| `image_integrity_worst_patch_bad_pct` | At most 25% bad texture in the worst patch |
| `exact_beyond_setting_pct` | What passes the setting's two ends uses at most 100% of its allowance |
| `exact_polarity_ok` | Correct global warp ordering |
| `exact_local_polarity_component_pct` | Local polarity diagnostic |
| `vmisalign_p99_pct` | At most 0.1% texture-supported vertical mismatch |

Each end of the setting has its own allowance, so that the room that only near things need cannot
hide a fault at the far end. Nothing lies farther than Behind says: there the allowance is 0.02
pixels of one eye, for rounding, and a single matched point beyond it fails. A share of the area would
hide a small spot. With 0 and 0 the picture is flat, and the same holds to either side.

The depth formula has no near end, what comes nearer only gains less and less. So in front all but the
nearest thousandth of the area may pass In front by `0.22 B + 0.25 min(B, 1)` percent of the picture's
width, where `B` is In front and Behind together. It grows with `B` because everything the formula
does grows with it, and the second part is there because shapes are rounder at a shallow setting.
In 24 real pictures the nearest things used up to 87% of it, at a setting of 2, and nothing at 12,
where the depth has slowed down; what needs more than all of it is a fault. `B` is the
sum because the scene has the same shape however the setting is shared out. So with 0 in front and
something behind, the very nearest things may still stand slightly in front of the screen.

Source conformance checks the rendered colour against the centre and the
[additional scene samples](README.md#scene-colour-evidence) recorded by the GPU.
The centre alone defines the projected location. A correct blend can still show
the wrong depth or disparity.

Vertical alignment uses exact per-eye source-map references on overlapping texture tiles. Each
tile first ranks all finite, nondegenerate vertical NCC candidates, then applies the existing
`3/255` reference-texture floor to the winner. A winner below that floor makes the tile abstain;
it cannot be replaced by a more textured row with lower correlation. This prevents output
quantization near the texture floor from turning a nearly exact zero-offset match into a false
vertical displacement. The rows that the two maps name for one and the same place may differ as
well; the p99 of that difference is added.

## Temporal metrics

| Metric | Meaning | Preferred direction |
|---|---|---|
| `static_jitter_p95` | Worse-eye source-conditioned change on source-static support | Lower |
| `flow_temporal_p95` | Flow-compensated SBS residual after signed source change is removed | Lower |
| `depth_gt_lag_f1_p95` | Advantage of previous-frame GT boundaries over current GT | Lower |

`static_jitter_p95` uses the authenticated original content rectangle. Center padding never
supplies static evidence. The motion margin scales with original content width. Both eyes on
both frames must sample static content at a retained output pixel. The denominator is the fitted
unwarped content area. A transition below 10% support abstains. Clip `static_support` records
the maximum transition support, so an eligible transition survives adjacent camera moves.

The scorer samples the signed source change through each eye's **previous** exact warp map
and sample lists, holding all locations and weights fixed across both source frames.
At cubic samples it reconstructs and clamps each source image in RGB before taking
their signed luma difference. Clamping the difference itself would change that signal.
The common support still comes from the two frames' geometric centres. A change in the
renderer’s blend remains measurable. Static nonzero disparity therefore
preserves reproduced source noise without subtracting genuine motion of the warp. It takes the
worse eye's p95 absolute residual in 8-bit luma steps, then p95 over eligible transitions. A
standalone sequence without maps can only diagnose unwarped images. Canonical runs require maps.
The report uses the same native residuals and displays the intersection of both runs' masks.

The evaluator schema in `results.json` binds the meaning of the metrics and the prepared geometry
to the evidence. Results of another schema keep their meaning under their own evaluator sources.
Run both legs again for a comparison, and do not relabel old runs.

`flow_temporal_p95` requires authenticated flow and photometric support. SEA-RAFT is an optional,
separately versioned diagnostic rather than canonical truth.

## Ground-truth depth metrics

| Metric | Meaning | Preferred direction |
|---|---|---|
| `depth_gt_affine_nrmse_pct` | Robust positive-affine aligned error over valid GT | Lower |
| `depth_gt_edge_f1` | One-pixel-tolerance depth-boundary F1 | Higher |
| `depth_gt_edge_support_pct` | Share of valid pixels supporting the boundary F1 | Evidence context |
| `depth_gt_polarity_ok` | Sign of prediction-to-GT fit | Must pass |

The affine fit rejects negative scale and requires at least 5% valid support. Edge F1 gates only
when `depth_gt_edge_support_pct >= 1.0`; below that it remains diagnostic because tiny weak-gradient
changes can flip binary membership without meaningful geometry movement.

## Ground-truth subtitle metrics

Subtitle metrics consume explicit source-coordinate masks from
`gt_subtitle_region/frame_<id>.png` when `meta.json` declares
`required_gt_subtitle_region: true`. Those masks are loose regions and may contain any number of
disjoint rectangles for simultaneous notes, dialogue, or multilingual stacks. A same-size mask
exists for every source frame; no visible subtitle is represented by an empty mask. The scorer never
detects text to create metric truth.

The subtitle clips additionally declare `required_gt_subtitle_tight_mask: true` or
`required_gt_subtitle_sanitizer_oracle: true` and authenticate a same-frame
`gt_subtitle_overlay_mask`. This binary mask contains only the visible glyph plus outline; character
gaps and surrounding rectangle space remain ordinary scene geometry. A clip that declares neither is
measured over the loose region alone and gives no glyph-local evidence. Tight glyph visibility is
hard; the soft-plane score is a diagnostic.

| Metric | Meaning | Preferred direction |
|---|---|---|
| `subtitle_glyph_sample_visibility_pct` | Mutually valid canonical-sample survival over the tight glyph mask | Hard minimum 95% |
| `subtitle_glyph_soft_plane_inlier_pct` | Worst vertical glyph band's output-area-weighted fraction within five binocular eye pixels of its weighted-median disparity | Diagnostic; no warning or gate |
| `subtitle_plane_abs_disparity_pct` | Absolute fitted subtitle disparity in reference-aspect disparity percent | Diagnostic |
| `subtitle_region_output_area_coverage_pct` | Rendered output-area coverage over the loose region | Diagnostic |
| `subtitle_glyph_output_area_coverage_pct` | Rendered output-area coverage over tight glyph support | Diagnostic |
| `subtitle_region_binocular_support_pct` | The smaller of loose-region sample visibility and output-area coverage | Diagnostic |
| `subtitle_constant_plane_rms_error_pct` | RMS residual about one plane fitted to all text of a frame | Diagnostic |
| `subtitle_disparity_variance_pct2` | Disparity variance over all text of a frame: the tight mask, or the loose region without one | Diagnostic |
| `subtitle_sharpness_preservation_pct` | Worse-eye registered post-warp/pre-warp horizontal-gradient energy ratio | Higher; 100% preserves source energy |

Canonical visibility and rendered output area are deliberately separate. A local soft transition can
compress a glyph edge while retaining every valid source correspondence, so output-area compression
must remain visible without turning that expected behavior into a false hard failure. Invalid exact
map samples do not vote, and the clip aggregate keeps the minimum visibility over non-empty frames.

The soft-plane diagnostic makes no assumption about subtitle line count. It projects tight-mask row
occupancy into the 434-row reference domain, joins nearby occupied rows into bands, and scores every
remaining connected vertical band independently. Each band fits an output-area-weighted median
disparity within five binocular eye pixels. Using binocular eye-pixel units and then converting
through the reference-aspect disparity function keeps the score resolution independent; taking the
worst band prevents a large dialogue row from hiding a damaged shorter row.

The pictures that `run_eval.py` scores show the scene alone, without the
[letters](../../docs/host-sbs.md#letters) that a stream lays over it. All subtitle metrics therefore
say how text that is part of the picture follows the scene's depth. A cue over a depth edge, such as
the near table leg behind cue D in `subtitle_cjk_highres_transitions`, scores a low soft plane by
construction. They qualify neither the letters, which the
[text mask qualification](README.md#text-mask-qualification) draws and checks, nor the
[text mask](../text_mask/README.md), which has its own scoring. The soft-plane score reports every
authored band, including the top note in `subtitle_top_bottom_disjoint`.

Disparity is derived from exact mutually visible inverse-warp correspondences, not image matching,
and is resolution-normalized.
Sharpness registers each rendered eye back to the canonical source grid and uses only authenticated
tight glyph pairs when tight authority is required.

At least 16 mutually visible loose-region samples and 16 mutually visible tight glyph samples are
required. Every independently scored glyph band also requires 16 samples. Sharpness additionally
needs 16 supported horizontal pairs and mean source-gradient energy of one 8-bit code step squared.
Missing, unauthenticated, empty, or textureless evidence is `n/a`, never zero. The source identity
hash covers both masks, their metadata requirements, and strict `subtitle_transition_contract`
semantics.

## Evidence floors

Evidence minima are part of the contract:

- signed disparity tails, and what they are compared with, require 1,024 mutually visible samples;
- visible volume and local polarity require 256 samples;
- cross-row shear requires 512 qualified pixels;
- texture integrity requires at least 0.1% independently textured support; and
- vertical alignment requires at least 2% overlapping texture-tile support.
- each non-empty tight subtitle mask must retain at least 95% mutually visible canonical glyph
  samples; loose- and tight-region output-area coverage remains diagnostic;
- each tight vertical glyph band requires 16 supported samples for the soft-plane diagnostic; and
- subtitle geometry and sharpness require at least 16 mutually visible samples (and 16 horizontal
  pairs for sharpness); empty authored masks abstain from glyph geometry.

These are conservative screening floors, not statistical-independence proofs. Lower support
abstains.

## Baselines and controlled A/Bs

No baseline is committed yet. Use `--comparison-only` for authenticated matched A/Bs. A committed
baseline represents the canonical production configuration and must bind the clip hash, evaluator
schema, metric/threshold contract, the shaders of the depth formula and the draw, stepping
semantics, model, and runtime provenance. Every scored clip requires a committed baseline.

Use `compare_runs.py` rather than hand-averaging. It intersects finite evidence from identical
clips and exposes category splits. A report permits a changed executable, model, or configuration
only with the corresponding explicit `--report-allow-*` flag.

`rescore_run.py` can refresh only an explicitly comparison-only run from preserved authenticated
artifacts:

```powershell
& $SbsbenchPython tools/sbsbench/rescore_run.py `
  cmake-build-relwithdebinfo/sbs_eval/<comparison-run> `
  --in-place
```

It cannot update committed baseline verdicts. Use `run_eval.py` for baseline publication.

Performance evidence comes from D3D11 GPU timestamps around the real stages. GPU harnesses remain
serial; CPU scoring may run in parallel under the shared pixel budget. A running second host marks
GPU contention and disables the performance gate.

## Required validation

The maintained unit-test entry point is:

```powershell
& $SbsbenchPython -m unittest discover -s tools/sbsbench -p "test_*.py"
```

Run each standalone validator affected by a metric change:

```powershell
& $SbsbenchPython tools/sbsbench/validate_real_stereo_window_metric.py `
  --suite both --strict --output <window.json>

& $SbsbenchPython tools/sbsbench/validate_disocclusion_topology_real_sources.py `
  --suite both --strict --output <topology.json>

& $SbsbenchPython tools/sbsbench/validate_interocular_phase_chroma.py --output <phase.json>

& $SbsbenchPython tools/sbsbench/validate_interocular_photometric_rivalry.py `
  --run <current-run> --output <photometric.json>
```

Controlled corruption ladders must include benign controls, preserve abstention/support counts,
and remain unable to auto-promote a label. Passing a synthetic unit test or validator is necessary,
not sufficient: source-content false positives and headset-correlated inspection still decide
qualification.

Optional learned diagnostics are governed separately by [Optional oracles](ORACLES.md) and never
enter automatic gates or labels.
