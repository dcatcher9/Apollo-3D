# sbsbench

`sbsbench` measures the real Host SBS V2 estimator and renderer. It scores exact matched source,
depth, warp-map, and SBS artifacts; it does not substitute a hand-maintained CPU renderer for the
production path.

The normative renderer contract lives in [Host SBS pipeline](../../docs/host-sbs.md). This folder
owns evaluation commands and evidence formats, organized as follows:

| Guide | Owns |
|---|---|
| [Dump 3D format](DUMP_FORMAT.md) | Dump 3D files, provenance and schemas |
| [Datasets](DATASETS.md) | Core fixtures, public extended suite, metadata, and reference sidecars |
| [Metrics and gates](METRICS.md) | Metric meanings, baseline policy, validators, and evidence floors |
| [Optional oracles](ORACLES.md) | FLIP, RAFT-Stereo, SEA-RAFT, and iSQoE diagnostics |

The native harness and offline manager/worker share typed diagnostic and whole-clip wire codecs.
Current production conversion is the causal one-pass
pipeline owned by [Offline Host 3D conversion](../../docs/whole-clip-sbs-pipeline.md). Fixed-schema
JSON is published atomically, duplicate keys and unknown fields fail closed on read, and raster
dimensions are checked before byte-count arithmetic or GPU allocation. The Python evaluators
consume those current documents without a second native-contract compatibility translator.
The harness scores a directory of PNG or JPEG frames; it has no file-following or conversion
mode. Production conversion's raw frame transport is owned by the linked conversion document.

## Required evaluation loop

Run commands from the repository root. No [baseline](METRICS.md#baselines-and-controlled-abs) is
committed yet, so start with an authenticated comparison run:

```powershell
$SbsbenchPython = "C:\absolute\path\to\the\validated\python.exe"
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label control
```

Select that interpreter once and use the exact same executable for control, treatment, scoring,
report generation, comparisons, and related tests. Record its fingerprint before the control and
verify the exact same output before the treatment and report:

```powershell
& $SbsbenchPython -c "import sys, numpy, PIL, onnx; print(sys.executable); print(sys.version); print('numpy', numpy.__version__); print('Pillow', PIL.__version__); print('onnx', onnx.__version__)"
```

Never switch between bare `python`, `py`, a bundled tool runtime, or another virtual environment
inside one evidence chain. A numeric-runtime mismatch invalidates the pair: rerun both sides with
one interpreter. Do not edit provenance or use an allow flag to waive the mismatch.
`--report-allow-executable-diff` applies only to the Sunshine executable; it does not authorize a
Python or numeric-runtime difference.

Useful variants are:

```powershell
# Fresh matched A/B without the committed-baseline verdict
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label control
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label treatment `
  --report-control cmake-build-relwithdebinfo/sbs_eval/control `
  --report-allow-executable-diff

# One supported geometry or execution treatment
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label front-3p0 `
  --extra --depth-front 3.0

# Prepared public suite
& $SbsbenchPython tools/sbsbench/run_eval.py --suite extended --comparison-only --label public-control

# Publish an inspected V2 baseline from accepted production defaults only
& $SbsbenchPython tools/sbsbench/run_eval.py --update-baselines
```

Use distinct, non-overlapping control and treatment directories. The runner checks the control
before building or cleaning up any treatment artifacts. Reports and their `decision.json` must
stay outside the control directory. Equal contents in independent runs are valid.

`--update-baselines` rejects `--extra`; first move an accepted setting into production defaults.
The process exit code is the verdict: `0` pass, `1` regression, and `2` invalid or incomplete
evidence, such as a picture whose depth fields, state record or map break
[their rules](METRICS.md#renderer-and-state-conformance). A run bound to a control with
`--report-control` also ends on that comparison's decision in `decision.json`: `tradeoff`,
`reject_primary` and `reject_hard` exit `1`, and `reject_evidence` and `reject_run_gate` exit `2`.

Every estimator clip receives an authenticated source-observation timeline. An explicit
`--extra --observation-timeline <timeline>` overrides the authored prepared-source cadence;
its frame count must match every selected clip. Otherwise `meta.json`'s `fps` declares the
cadence, or the evaluator explicitly authors 30 Hz when it is absent. Neither path uses wall time
or inference speed. These authored stimuli do not recover original video timing or qualify
long-form temporal behavior.

## Scene colour evidence

Formal runs use evaluator schema 42, harness schema 26 and map shape schema 3.
`warp_map_<id>.f32` gives the centre coordinates for geometry. For a scene draw,
`warp_taps_<id>.bin` records the additional samples and reconstruction weights.
Keep it beside the map, even when every list is empty. The GPU evaluates the same
sampling functions as the scene draw, outside the measured passes. The evaluator
checks frame identity, dimensions, counts, order, ranges and file size. A missing
companion invalidates current evidence. Rerun both sides when changing schemas.

The little-endian header `<4sIIQ10I` holds the magic `TAP2`, packed width, height,
frame ID and ten record counts. Each `<I3f` record contains the zero-based row-major
pixel index across the packed eyes, normalized source U and V, and a positive
weight. Within a list the indices strictly increase.

| Lists | Source samples, in wire order |
|---|---|
| 0, 1 | Left and right portions of the centre row |
| 2 | Soft-edge sample blended last |
| 3–5 | Upper row centre, left and right portions |
| 6–8 | Lower row centre, left and right portions |
| 9 | [Magnified interior reconstruction](../../docs/host-sbs.md#colour-in-magnified-interiors) at the original centre |

Begin with a bilinear sample at the geometric centre. Each contribution in lists
0, 1 and 3–9 includes its final coverage and filter weights. List 9 reconstructs
the centre with a 4×4 cardinal cubic kernel clamped per channel to the central
2×2 range. It can share a pixel with linear taps. For every contribution add
its weighted difference from the **original** bilinear centre. The combined
weight of lists 0, 1 and 3–9 can be at most one. Apply list 2 to the resulting
colour. All samples come from the original source. Check the rendered SBS frame
for visible texture, highlights and edges even when reconstruction passes.
Earlier TAP1 evidence omitted the two-row filter and cubic reconstruction and
cannot qualify these draws.

Use `--results-root <directory>` to put the labelled run on a volume with space
for these artifacts. The build location and verification stay the same.

## Near and middle distance comparisons

Start with the shape inside a person or object. Compare depth order and surface relief in the
matched left and right views, then check how closely the depth follows the moving subject and
how quickly it settles. Use the [stop and return fixture](DATASETS.md#near-and-middle-distances)
for controlled motion. Check the same questions on real people in a separate
[`extended-v4` run](DATASETS.md#public-extended-suite). The Bonn clips have registered depth
for shape checks. Their motion and stops need visual review because they lack flow truth.

After an evaluator or fixture change, rerun both renderer versions with the same updated metric
code, thresholds, clips and settings. Use the [same validated interpreter](#required-evaluation-loop)
and verify its fingerprint before each stage. Start a fresh pair of labels for each comparison.
If the two Bonn clips are not prepared locally, prepare them once.

```powershell
& $SbsbenchPython tools/sbsbench/prepare_public_datasets.py --clips bonn_person_walk bonn_person_close
```

Run both controls from the control repository root with the default build directory.

```powershell
$pair = Get-Date -Format 'yyyyMMdd-HHmmss'
$controlRoot = Join-Path $PWD 'cmake-build-relwithdebinfo/sbs_eval'
$coreClips = 'near_mid_stop_return', 'hide_and_reveal', 'static_grain_flicker'
$bonnClips = 'bonn_person_walk', 'bonn_person_close'
& $SbsbenchPython tools/sbsbench/run_eval.py --suite core --comparison-only `
  --label "core-$pair-control" --clips $coreClips
& $SbsbenchPython tools/sbsbench/run_eval.py --suite extended --comparison-only `
  --label "bonn-$pair-control" --clips $bonnClips
```

Once both controls complete, use the treatment repository root in the same PowerShell session.
Keep the controls intact. Each treatment below produces its own report and `decision.json`.

```powershell
& $SbsbenchPython tools/sbsbench/run_eval.py --suite core --comparison-only `
  --label "core-$pair-treatment" --report-control "$controlRoot/core-$pair-control" `
  --report-allow-executable-diff --clips $coreClips
& $SbsbenchPython tools/sbsbench/run_eval.py --suite extended --comparison-only `
  --label "bonn-$pair-treatment" --report-control "$controlRoot/bonn-$pair-control" `
  --report-allow-executable-diff --clips $bonnClips
```

The near/middle report reconstructs each eye separately at the same fractional source
coordinates. Its disparity panels share a scale across versions and frames. The relief
panels use a fixed directional light and 4× slope gain. Blue excludes missing matches
and, for relief, any derivative lacking shared neighbours. The panels describe the
final UV lookup before colour reconstruction. They cannot show a line introduced by
colour filtering. Inspect the rendered eyes alongside them. Near/middle scores now use
the same per-eye subpixel inversion as these images. The motion metric samples at the
fractional flow destination and counts subpixel movement as motion. Use a matching metric
fingerprint for both runs. Remeasure both sides before comparing archived captures.

Read `near_mid_order_pct` (higher) and `near_mid_relief_error_pct` (lower) together. A strong
silhouette can hide a flat face. Check whether the absolute relief (`near_mid_relief_pct`)
fell while drift decreased. Compare `near_mid_motion_p95` and `near_mid_stop_p95` separately
where there is flow support, and note any depth-history resets. Inspect corresponding frames with
the same disparity scale, including the first three transitions after stopping. A missing score
does not mean zero error. These focused runs cover the named clips only. Keep the broader
[regression checks](METRICS.md) and record whether a headset review was performed.

## Text mask qualification

The metric images of `run_eval.py` show the scene alone, without letters, and it passes no text
option. This file-fed qualification is the harness's check of the way a stream takes: the real
estimator, the [text mask](../../docs/host-sbs.md#text-mask), the
[letters](../../docs/host-sbs.md#letters) and the shared draw, on fixed sources. Run the harness
directly:

```powershell
cmake-build-relwithdebinfo/sunshine.exe <conf> --sbs-bench `
  --frames <frames-dir> --out <out-dir> --observation-timeline <timeline> `
  --text-mask-qualification
```

Build first and retain the build/test DLL `PATH` documented in [AGENTS.md](../../AGENTS.md).
Inputs must be 1..64 immutable SDR PNGs. The run requires an explicit observation timeline,
ordinary evaluation artifacts and `--output-every 1`, and excludes the device-conditional replay.
`<out-dir>` must not already contain a `text-mask` directory.

The qualification runs the live configuration of Host 3D and Convert Video. It writes
`text_mask_qualification.json` (schema 12) atomically, with role
`file-fed-actual-completed-text-mask`. The file binds the executable, the copied
`text-mask/observation.timeline`, the mask network's ONNX digest and the cutoff. Each frame record
binds its exact source snapshot, observation clock, transaction token, the 32 words of the
[text identity](DUMP_FORMAT.md#text) and the step record.

Each frame is drawn a second time, with its letters. `branch` is `active` when it has some and
`empty` when no text was found. The harness ends with an error unless

- the draw had this observation's fields and letters bound, the identity says that its mask and its
  scene can be used, and the step record says that the mask network ran for it;
- nothing differs from the picture of the scene alone where no letter and no hole behind a letter
  reaches;
- letters show the picture's own pixels, and holes what was put there, to three 8-bit codes; and
- what was taken out of the picture was marked by the mask and stands in both eyes again.

`picture_check` in the record counts these pixels and names the largest differences. The evidence
lives under `text-mask/frame_<id>/`:

| File | Content |
|---|---|
| `sbs.png` | The stereo picture with its letters |
| `selected.u32` | The mask that the letters were made from, little-endian R32_UINT at the picture's size: 0 no text, 1 text, 2 a line or decoration alone |
| `alpha8.u32` | The mask's opacity, 0 to 255, in the same layout |
| `step.u32` | The step record: word 0 is 1 when the mask network ran for this observation |
| `letter_map.u32`, `letter_ink.u8`, `letter_behind.bin`, `letter_shifts.f32` | What the letters were drawn from, in the format of a [dump's draw](DUMP_FORMAT.md#actual-scene-draw-observation) |

`--text-groups` adds `groups.u32` and `coverage.u32` for each frame and `text_groups.json`, which
[Host SBS](../../docs/host-sbs.md#text-mask) describes.

Every selected source must have a PNG extension and decode as PNG. Output IDs use the
numeric suffix after the last underscore, or the zero-based position padded to five digits.
They must be unique within a run, including collisions between those two naming schemes.
Two observations may contain identical pixels if they have distinct IDs.
Check the bindings, digests, value ranges and cutoff of the two mask files against an actual run
with `& $SbsbenchPython tests/integration/check_text_mask_qualification.py <out-dir>`.
Pass multiple output directories and `--require-line` to require at least one line-only
pixel across those fixtures.

This file-fed full-source check establishes renderer wiring, provenance and that the letters are
the picture's own. It does not establish live capture eligibility, window-region behavior, visual
quality or live timing. No maintained script scores these masks against authored truth.

## Adaptive infer/reuse A/B without a headset

Use the maintained adaptive replay when a bug may depend on DAV2's private device decision. One
command decodes every video once to lossless PNGs, feeds that exact corpus first to a force-infer
control and then to the shared production conditional transaction policy, authenticates the full
GPU trace, and writes JSON plus HTML comparison reports:

```powershell
& $SbsbenchPython tools/sbsbench/run_adaptive_replay.py `
  "C:\captures\first.mp4" "C:\captures\second.mp4"
```

For videos, `--max-frames` bounds both PNG extraction and the decoded presentation timestamps
read from FFprobe. Stream time base is queried separately. The source is still hashed in full
before and after extraction. Both replay legs authenticate the staged corpus and timeline.

Prepared `frame_*.png` directories are also accepted. The numerically ordered selected subset is
staged once under canonical one-based IDs, then hashed before and after both runs. The runner
first requires and verifies the current `sunshine` target, then binds the executable, config,
runtime shader tree, production composite
engine/ONNX, text mask engine/contract ONNX, and generated coordinate contract across both serial legs.
The default gate requires at least one actual reuse and proves that every reuse kept the network's
depth of the frame before and all that the draw reads of it bit for bit: `raw_*.f32`,
`base_parallax_*.f32`, `eye_shifts_*.f32`, `shown_rows_*.f32` and the state record `v2_state_*.json`.
Every infer raw depth must match the same-frame force control. In both runs every picture's fields,
record and map keep [their rules](METRICS.md#renderer-and-state-conformance). The text of a frame is
observed on either branch, as a current text mask or an abstention. The runner derives
GPU history-owner age from frame identity and the exact source-observation timeline, not processing
speed or a host baseline delta. Reuse preserves the actual infer owner.

Request policy schema `7` lets the near-identical detector decide depth reuse; text does not take
part in that decision and never forces inference.
Elapsed source time and hold count never force inference; each candidate still compares against the
actual last infer owner. Legal work values are `0`/`1`/`2`. Exact unchanged DDup reuse submits no
root, even after the current color reused older analysis, but the offline replay supplies no DDup
proof or live idle-tail coverage.
The default gate still requires actual reuse. `--allow-zero-reuse` remains an explicit option
for a comparison whose footage does not qualify; there is no frame-rate-based exemption. Missing,
extra, wrong-sized or misidentified artifacts fail closed. Long holds pass the same byte-exact
checks. These invariants use no image-tuned thresholds or headset judgment.

The report measures step and jerk of the scene's shift, `base_parallax_*.f32`, for both force
control and adaptive treatment. Every serial harness stage from `sbs_perf.json` is also aligned by
name/sample count and reported with mean and p95 control-to-treatment deltas; nested GPU stages are
kept separate and are never summed.
Optional `--max-scene-residual-delta-p95` and `--max-subtitle-residual-delta-p95` bounds can turn
the report's downsampled image diagnostics into clip-specific CI gates.

This replay deliberately supplies no Desktop Duplication damage history, live window authority,
retained-source idle delivery, or encode-deadline scheduling. Those remain live admission inputs.
Request formation, bounded nonblocking completion receipts, known actual-owner lineage, estimator,
depth formula, renderer and GPU trace are the same production code, so the offline path does not
maintain a second infer/reuse state machine.
The runner uses private replay harness schemas 34 (force control) and 33 (conditional treatment),
plus metadata schema 5. Formal runs use the separate harness schema 26.
Formal old-code/new-code reports use `--report-allow-executable-diff` (or the report launcher's
`--allow-executable-diff`) for the binary and HLSL difference. Each run still authenticates its source,
model/preprocess identity, scored artifacts and numeric remeasurement under the same metric, label
and numeric-runtime contracts. This does not authorize reading old Dump 3D or adaptive-replay
schemas with current validators; retain their original evaluator snapshot for independent replay.

Host SBS V2 has no model/profile selector. Production and the maintained benchmark harness use the
single authenticated DAV2 Small + frozen ZipDepth convex 2x composite specified by
[the Host SBS production contract](../../docs/host-sbs.md#authenticated-production-contract).
The supported treatments are intentionally narrow and are listed by `run_eval.py --help`; any other
option fails argument parsing.

## Reports and comparisons

When a treatment was not run with `--report-control`, generate a report separately:

```powershell
& $SbsbenchPython tools/sbsbench/generate_report.py <control-run> <treatment-run> <report.html>
& $SbsbenchPython tools/sbsbench/compare_runs.py <control-run> <treatment-run>
```

Do not average two `results.json` files manually. `compare_runs.py` first authenticates matching
clip and evaluator provenance, intersects applicable finite evidence, and reports results by
declared `content_type`. Synthetic probes and unclassified clips never masquerade as a decisive
general-content mean.

`run_eval.py` runs TensorRT/D3D11 harnesses serially so concurrent GPU work cannot contaminate
timings. It then scores clips with ordered CPU workers (`--jobs N`, default up to eight) under one
shared 24-megapixel image-working-set budget. Use `--jobs 1` for the serial reference. The HTML
entry point accepts `--scoring-jobs N`.

The runner records the executable, runtime shader tree, TensorRT engine, ONNX model, preprocessing
closure, clip evidence, configuration, and GPU-contention state. After rebuilding `sunshine.exe`
or editing a runtime HLSL file, the engine manifest can be intentionally stale; use `--allow-build`
once for the untimed preflight. Close other `sunshine.exe` instances before collecting performance
evidence or updating baselines.

## Dump scoring

While Host SBS is active, **Dump 3D** creates one atomic matched-frame directory. Score a group of
captures directly with:

```powershell
& $SbsbenchPython tools/sbsbench/sbsbench.py `
  --glob "E:/ApolloDev/sbs_dump/dump_2026*" `
  --json base.json

& $SbsbenchPython tools/sbsbench/sbsbench.py `
  --glob "E:/ApolloDev/sbs_dump/dump_NEW*" `
  --baseline base.json
```

Each pixel of `sbs.png` is compared with the place of `source.png` that the package's
[map](DUMP_FORMAT.md#map-of-the-draw) names for it, so the result says how whole the picture is and
not how good its depth is. Pixels with a part of a letter are left out. The little background that
is guessed beside letters counts, and Focus draws a picture of its own that cannot be compared this
way. For a package without a map something alike is searched to the side, and even a faultless
picture then stays far below 100%. A package whose map has another schema is skipped.

See [Dump 3D format](DUMP_FORMAT.md) before generating or interpreting preview PNGs. Its reader
accepts only the current dump schema. `base_parallax.f32` is the scene's own shift; the draw reads
`eye_shifts.f32` and `shown_rows.f32`. Text is written into none of them.

Which pixels are text and how their letters are drawn is defined in the
[Host SBS owner contract](../../docs/host-sbs.md#text-mask). The mask is not
semantic text identification. Current quality requires actual full-glyph, negative and live checks.

A window keeps its proportions in the field, with padding around it. Quantitative consumers must
take the picture's cells from `tensor_content_rect_px` in `depth_input_region.json`; the padding is
no part of the source.

A package has no pictures of its fields. Make them outside of it, from a package that passes every
check. The network's `model_input.f32` and `raw_depth.f32`, and `base_parallax.f32`,
`eye_shifts.f32` and `shown_rows.f32` can be shown:

```powershell
& $SbsbenchPython tools/sbsbench/generate_dump_previews.py `
  E:/ApolloDev/sbs_dump/dump_2026... base_parallax.f32 `
  --output-dir E:/ApolloDev/sbs_dump_previews/dump_2026...
```

## Foreground replacement experiment

`person_background.py` builds a local, interactive gallery from completed, full-resolution SDR
estimator captures. Use a short continuous shot per clip and a new output path outside both input
trees. The default uses SciPy and the existing depth model. From the root, with the evaluation runtime
selected as above, run

```powershell
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label foreground --clips c525 hide_and_reveal
$run = "cmake-build-relwithdebinfo/sbs_eval/foreground"
$out = Join-Path $env:TEMP "foreground-preview"
& $SbsbenchPython tools/sbsbench/person_background.py --clip-dir "$run/c525" "$run/hide_and_reveal" `
  --out $out
& $SbsbenchPython -m http.server 8769 --bind 127.0.0.1 --directory $out
```

Open [the local preview](http://localhost:8769/). Without a background or other options,
the gallery exports just one transparent foreground per frame. It uses connected depth
with a seed of 0.75 and the existing native backward warp. Both eyes are packed into
`surface_*.png`. The checkerboard is only a preview. Saving a single eye or the pair
preserves the PNG alpha channel.

Add `--focus` to preview the headset interaction locally. Toggle Focus to compare with the
original SBS frame, or select black, transparency or ambient light. Ambient light is a 32×18
color grid from the current source background. The estimate excludes declared padding, the
foreground and its rim. It averages slowly across frames, resets on a large color change and
holds the last grid if the subject covers the shot. Both eyes use the same dimmed light grid.
Only the light has history. A transparent export carries the original backward-warped matte.
This browser prototype does not change the Android XR controls or transmit alpha to the headset.

Add `--background "C:/path/to/scene.jpg" --disparity 12` to the gallery command for the
optional replacement and comparison controls. Switch between the original, depth and cutout
views, adjust the depth threshold, or select another local background. Save the current frame in
left, right or packed SBS view. The background is a center-cropped still on one plane. Disparity
is its right-minus-left pixel separation, default zero. Playback is for slow inspection.

Depth mode samples authenticated fused raw depth at the native inverse map coordinates of the
original SBS frame. The preview slider uses a fixed range per clip from sampled P01 to P99, with
a smooth transition spanning 6% of the range. Higher thresholds retain nearer surfaces. The
gallery stores 8-bit display values with zero reserved for unavailable depth. This offline scale
uses future frames. It does not change the live renderer, scoring or depth contract.
Nearby floor, scenery and foreground props may all survive. Fine boundaries may carry original
background color and the existing eye warp can still stretch silhouettes.

With a background, add `--seed-depth 0.75` to compare a connected foreground against the slider. This
diagnostic needs SciPy in the same interpreter and no segmentation model. It samples the raw
fused depth at source pixel centers, excludes declared preparation padding and scales the current
picture by its P01 and P99. A 5×5 near patch above the row's lower quartile seeds a surface.
Four-way connectivity permits gradual changes within an object but stops at abrupt depth jumps.
The two eyes sample the same premultiplied source layer through their native inverse maps.
`surface_*.png` stores packed RGBA. The seed level is fixed during generation. The interactive
threshold applies only to the separate per-clip depth view.

Inspect thin subjects, people filling most of a row, and overlapping objects. A thin isolated
object may lack a seed. A smooth bridge in the depth estimate can join separate objects, and the
decision can switch between frames. This experiment does not change the native disparity field.

Add `--forward` alongside `--seed-depth 0.75` to export two more packed RGBA layers. Switch
between the three connected-depth views on the same frame. All use the same source matte.

- `surface` samples the captured inverse maps directly.
- `strip` moves horizontal foreground strips by the scene's own shift at each source pixel,
  `base_parallax_*.f32`, to the right in the left eye and to the left in the right eye. It leaves
  out the shared horizontal and vertical displacement used to cover exposed gaps.
- `forward` carries the shift four source pixels inside each strip out to its edge. Runs of
  nine pixels or fewer translate at the midpoint shift. This tests sensitivity to the depth
  ramp around silhouettes. It can change apparent depth and flatten genuine narrow detail.

The projected strips interpolate premultiplied color and opacity, cover fractional pixel spans
at both ends and resolve overlapping spans nearest first. Transparent gaps show the chosen plate.
The strips stand at the depth of the run's own setting. The experiment does not reconstruct hidden
parts of the foreground or test a replacement for the native depth formula. This is a CPU preview,
with no runtime timing or native regression verdict. Compare moving contours as well as stills.
A smaller left/right width difference is useful for a symmetric test object, but does not by
itself establish correct geometry for a real subject.

For a human-only comparison, add `--model C:/path/to/rvm_mobilenetv3_fp32.onnx` to the gallery
command. Use [Robust Video Matting v1.0.0](https://github.com/PeterL1n/RobustVideoMatting/releases/tag/v1.0.0)
and ONNX Runtime in the same interpreter. The script checks the model digest and runs one recurrent
CPU sequence per clip. Both eyes use the same source matte and foreground color. This saves
packed `person_*.png` RGBA layers and, with a background, `sbs_*.png` example composites.

## Whole-clip conversion boundary

Sunshine 3D's Web UI conversion is a native job manager and isolated native worker. `sbsbench`
does not implement a second scene-planning or media pipeline. The production workflow and its
opt-in native smoke test are documented in
[Offline Host 3D conversion](../../docs/whole-clip-sbs-pipeline.md).

## Tests

Run the maintained Python suite with:

```powershell
& $SbsbenchPython -m unittest discover -s tools/sbsbench -p "test_*.py"
```

Metric changes also require their applicable authenticated corruption validators and headset
inspection. The exact commands and qualification rules live in [Metrics and gates](METRICS.md).
