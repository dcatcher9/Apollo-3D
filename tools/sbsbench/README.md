# sbsbench

`sbsbench` measures the real Host SBS V2 estimator and renderer. It scores exact matched source,
depth, warp-map, and SBS artifacts; it does not substitute a hand-maintained CPU renderer for the
production path.

The normative renderer contract lives in [Host SBS pipeline](../../docs/host-sbs.md). This folder
owns evaluation commands and evidence formats, organized as follows:

| Guide | Owns |
|---|---|
| [Dump and replay format](DUMP_FORMAT.md) | Dump 3D files, provenance, schemas, and exact V2 replay |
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

Run commands from the repository root. The previous clean V2 core references predate the current
geometry contract and remain in Git history rather than serving as stale gate inputs. Start this
migration with an authenticated comparison run:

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
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label pop-1p0 `
  --extra --pop-strength 1.0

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
evidence. A run bound to a control with `--report-control` also ends on that comparison's
decision in `decision.json`: `tradeoff`, `reject_primary` and `reject_hard` exit `1`, and
`reject_evidence` and `reject_run_gate` exit `2`.

Every estimator clip receives an authenticated source-observation timeline. An explicit
`--extra --observation-timeline <timeline>` overrides the authored prepared-source cadence;
its frame count must match every selected clip. Otherwise `meta.json`'s `fps` declares the
cadence, or the evaluator explicitly authors 30 Hz when it is absent. Neither path uses wall time
or inference speed. These authored stimuli do not recover original video timing or qualify
long-form temporal behavior. Native raw/field replay uses its own existing timing contract.
Host SBS has one adaptive zero/scale and subtitle UI-plane pipeline; the former experiment/mode
selectors are rejected before launch.

## Text mask qualification

Ordinary `run_eval.py` metric images use only authenticated Base and pass no subtitle flag. They
do not qualify the live subtitle route. This file-fed qualification is the only harness check of
that route. It runs the real estimator, the text protection (mask and plane), the shared UI
warp and its draw recorder on fixed sources. Run the harness directly:

```powershell
cmake-build-relwithdebinfo/sunshine.exe <conf> --sbs-bench `
  --frames <frames-dir> --out <out-dir> --observation-timeline <timeline> `
  --text-mask-qualification
```

Build first and retain the build/test DLL `PATH` documented in [AGENTS.md](../../AGENTS.md).
Inputs must be 1..64 immutable SDR PNGs. The run requires an explicit observation timeline,
ordinary evaluation artifacts and `--output-every 1`. It rejects replay inputs. `<out-dir>` must not already contain a `text-mask` directory.

The qualification runs the live configuration of Host 3D and Convert Video and writes manifest
schema 9. There is no variant flag.

The run writes `text_mask_qualification.json` atomically, with role
`file-fed-actual-completed-text-mask`. It binds the executable, the copied
`text-mask/observation.timeline`, the mask network's ONNX digest and the cutoff. Each frame record binds its exact source snapshot, observation
clock, transaction token, identity and condition words, the branch (`active`:
a pixel is held at the plane; `empty`: the mask is this observation's and holds nothing), the
step record, and the shared-warp draw record (shape, draw serial and the rows with a pinned
pixel). A frame is accepted only when the identity the draw read says the matte of this
observation was made (words 2 and 23) and the step record says the mask network ran for it.
Per-frame evidence lives under `text-mask/frame_<id>/`:

| File | Content |
|---|---|
| `sbs.png` | The actual selected stereo output |
| `selected.u32` | The literal matte bound at t3, little-endian R32_UINT, native band. 0 is unprotected, 1 is text and 2 is line-only protection. |
| `alpha8.u32` | The mask's opacity, 0 to 255, native band |
| `step.u32` | The step record: word 0 is 1 when the mask network ran for this observation |

The matte carries the protection. There are no separate line or rectangle records.
Every selected source must have a PNG extension and decode as PNG. Output IDs use the
numeric suffix after the last underscore, or the zero-based position padded to five digits.
They must be unique within a run, including collisions between those two naming schemes.
Two observations may contain identical pixels if they have distinct IDs.
Check the plane bindings, digests, value ranges and cutoff against an actual run with
`& $SbsbenchPython tests/integration/check_text_mask_qualification.py <out-dir>`.
Pass multiple output directories and `--require-line` to require at least one line-only
pixel across those fixtures.

This file-fed full-source check establishes renderer wiring and provenance. It does
not establish live capture eligibility, window-region behavior, visual quality or live timing.
No maintained script scores these masks against authored truth.

## Subtitle diagnostics

### Adaptive infer/reuse A/B without a headset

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
The default gate requires at least one actual reuse and proves that every reuse retained the
preceding fused `refined_depth` and `final_parallax_<frame-id>.f32` bit-exactly, while its text
identity is the observation of its own frame. Native geometry replay authenticates the paired source
snapshot hash but receives no source texture, color mode or HDR scale. Every reuse keeps the depth and
the final field; the text of a frame is observed on either branch, as a current text mask or an
abstention. The runner derives
GPU history-owner age from frame identity and the exact source-observation timeline, not processing
speed or a host baseline delta. Reuse preserves the actual infer owner. Every infer raw field must
match the same-frame force control.

Request policy schema `7` lets the near-identical detector decide depth reuse; text does not take
part in that decision and never forces inference.
Elapsed source time and hold count never force inference; each candidate still compares against the
actual last infer owner. Legal work values are `0`/`1`/`2`; old policy `5` and independent due values
`8`/`16` are rejected. Exact unchanged DDup reuse submits no root, even after the current color reused
older analysis, but the offline replay supplies no DDup proof or live idle-tail coverage.
The default gate still requires actual reuse. `--allow-zero-reuse` remains an explicit option
for a comparison whose footage does not qualify; there is no frame-rate-based exemption. Missing,
extra, wrong-sized or misidentified artifacts fail closed. Long holds retain the same byte-exact
raw depth and final field checks. These invariants use no image-tuned thresholds or
headset judgment.

The report measures final-field step and jerk for both force control and adaptive treatment. Every
serial harness stage from `sbs_perf.json` is also aligned by name/sample count and reported with mean and
p95 control-to-treatment deltas; nested GPU stages are kept separate and are never summed.
Optional `--max-scene-residual-delta-p95` and `--max-subtitle-residual-delta-p95` bounds can turn
the report's downsampled image diagnostics into clip-specific CI gates.

This replay deliberately supplies no Desktop Duplication damage history, live window authority,
retained-source idle delivery, or encode-deadline scheduling. Those remain live admission inputs.
Request formation, bounded nonblocking completion receipts, known actual-owner lineage, estimator, conditioner, renderer and
GPU trace are the same
production code, so the offline path does not maintain a second infer/reuse state machine.
The runner uses private replay harness schemas 31 (force oracle) and 30 (conditional treatment),
plus metadata schema 4, leaving formal `run_eval.py` schema 22 and its baseline evidence untouched.
Formal old-code/new-code reports use `--report-allow-executable-diff` (or the report launcher's
`--allow-executable-diff`) for the binary and HLSL difference. Each run still authenticates its source,
model/preprocess identity, scored artifacts and numeric remeasurement under the same metric, label
and numeric-runtime contracts. This does not authorize reading old Dump 3D or adaptive-replay
schemas with current validators; retain their original evaluator snapshot for independent replay.

Host SBS V2 has no model/profile selector. Production and the maintained benchmark harness use the
single authenticated DAV2 Small + frozen ZipDepth convex 2x composite specified by
[the Host SBS production contract](../../docs/host-sbs.md#authenticated-production-contract).
The supported treatments are intentionally narrow and are listed by `run_eval.py --help`;
unrecognized historical options fail argument parsing.

### Current subtitle authority

The current dump reader accepts the text protection records of the
[text mask](../../docs/host-sbs.md#text-mask) as live subtitle authority: the 32-word identity
and the band. [Dump and replay format](DUMP_FORMAT.md)
owns their layout. Retired packages, including those of the line-and-rectangle chain, are not
accepted as live or replay authority.
The generated coordinate contract owns the current schema numbers. Text groups and their targets
are made anew for every frame and carry nothing into the next; a reuse keeps
the depth and observes its own frame's text. These rules do not by themselves qualify live timing, glyph recall or comfort.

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

See [Dump and replay format](DUMP_FORMAT.md) before generating or interpreting preview PNGs. The
reader accepts only the current dump schema; older experimental captures are
intentionally unsupported. An active package authenticates
the identity and the band for the completed frame. `v2_final_parallax.f32` is the one scene
field, authenticated once as both the final field and the warp input; text is never written into
it. An inactive package uses the one canonical `none` descriptor.

Which pixels are protected and how the plane is placed are defined in the
[Host SBS owner contract](../../docs/host-sbs.md#text-mask). The mask is not
semantic text identification. Current quality requires actual full-glyph, negative and live checks.

Current window-region packages preserve the complete authorized source rectangle at any
aspect ratio. `depth_input_region.json` schema 4 records the centered integer content rectangle in
the fixed DAV2 tensor and its edge-replicated excluded padding. Quantitative consumers must use
that content width for limiter and UI-plane steps; treating the whole tensor as real source pixels
is rejected.

The current schema packages no scalar/heat preview PNGs or redundant per-field shape sidecars. Generate a
verified diagnostic view from any retained authenticated `.f32` artifact outside the package:

```powershell
& $SbsbenchPython tools/sbsbench/generate_dump_previews.py `
  E:/ApolloDev/sbs_dump/dump_2026... v2_final_parallax.f32 `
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
- `strip` inverts the two maps at source centers, takes half the left-minus-right position
  difference, and projects horizontal foreground strips with opposite signs. A single visible
  eye supplies the shift near the frame boundary. Missing shifts use horizontal interpolation.
- `forward` carries the shift four source pixels inside each strip out to its edge. Runs of
  nine pixels or fewer translate at the midpoint shift. This tests sensitivity to the depth
  ramp around silhouettes. It can change apparent depth and flatten genuine narrow detail.

The projected strips interpolate premultiplied color and opacity, cover fractional pixel spans
at both ends and resolve overlapping spans nearest first. Transparent gaps show the chosen plate.
The experiment inherits the native conditioned disparity scale. It does not reconstruct hidden
parts of the foreground or test a replacement for the GPU field producer. This is a CPU preview,
with no runtime timing or native regression verdict. Compare moving contours as well as stills.
A smaller left/right width difference is useful for a symmetric test object, but does not by
itself establish correct geometry for a real subject.

To compare with the GPU field before the spatial limiters, capture fresh evidence and include
`--candidate` in the gallery command. It implies `--forward`. The initial view remains the
conditioned forward projection with edge correction.

```powershell
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label foreground-fields `
  --clips hide_and_reveal thin_and_group_motion --extra --capture-candidate
$run = "cmake-build-relwithdebinfo/sbs_eval/foreground-fields"
$out = Join-Path $env:TEMP "foreground-fields"
& $SbsbenchPython tools/sbsbench/person_background.py --clip-dir "$run/hide_and_reveal" `
  "$run/thin_and_group_motion" --background "C:/path/to/scene.jpg" --out $out --seed-depth 0.75 --candidate
```

The optional harness flag requires ordinary full-frame estimator evaluation at output cadence
one. It writes `candidate_<frame-id>.f32` from the same mapped R32_FLOAT texture used for the
structure PNG. The optional `candidate_capture` object in the hashed clip contract records schema
1, source `v2_candidate_parallax`, units `source-u`, dtype `float32-le`, size [width, height] and
a SHA-256 per exact filename suffix. The preview checks these before using the samples. The
normalized structure PNG alone cannot recover the signed displacement. Budget an additional
four bytes per field texel per frame and exclude these diagnostic runs from timing comparisons.

The three extra views share the same source matte and the estimator's camera, gain and signed
displacement bound. They sample the candidate at source centers and multiply by eye width.
`candidate` projects directly. `candidate_edge` applies the same four-pixel inset as `forward`.
`guarded` also applies a horizontal upper envelope to that inset field within each nontransparent
run, using the contract slope per source pixel. A transparent pixel or new row resets it.
A one-pixel or larger change in per-eye shift between neighbors can reverse or collapse their
order in one eye. The guard prevents this inside a run. Neither the guard nor the inset
restores hidden foreground, separates objects already merged in the mask or enforces vertical
continuity. These extra layers are offline diagnostics and never select a production renderer.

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
