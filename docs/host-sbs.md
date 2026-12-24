# Host SBS pipeline

This document is the canonical design and runtime contract for Sunshine 3D's host-side mono-to-SBS
conversion. Host SBS has one geometry implementation: Depth Coordinate V2. An invalid or
unauthenticated V2 frame renders flat SBS; there is no alternate renderer.

Client SBS is a separate Moonlight 3D pipeline and does not share these constants. Offline
conversion uses the same V2 geometry and is described in
[Offline Host 3D conversion](whole-clip-sbs-pipeline.md).

Streamed **Game 3D** receives a [ReShade stereo source](reshade-sbs.md) separately from **Host AI 3D**.
Game 3D starts with normal mono encoding and enters exact full SBS only after source readiness
and a confirmed stream transition. Once packed, its unavailable-source fallback duplicates the
current desktop without resizing the stream. The `local_ar_mode` setting selects this source only
for locally connected AR glasses; streamed Host AI 3D always uses Sunshine's AI pipeline. Sunshine
owns the normal-size virtual display and final presentation or encoding. The ReShade handoff has
its own source, resource and color contract; the V2 contracts below continue to govern
Sunshine-generated geometry.

[Local shutter-monitor presentation](sbs-local-monitor.md) selects Host 3D or Game 3D explicitly.
Host 3D always uses this AI converter, independently of the local-AR `local_ar_mode` setting; Game 3D
uses the existing Game 3D stereo-source path. Its final adapter unpacks the resulting matched SBS
pair into alternating physical-monitor eye images without changing the geometry contract.

## Pipeline

Live streaming, offline conversion and estimator evaluation use one adaptive geometry and
subtitle-plane pipeline, including continuous ROI embedding.

```mermaid
flowchart LR
    CAPTURE["Matched source frame"]
    REGION["Chromium video or foreground-client observation"]
    MATCH["Priority and exact matched-frame region selection"]
    DOMAIN["Full frame or exact client/content/video ROI"]
    PREPROCESS["HDR/SDR model preprocessing"]
    DAV2["Authenticated DAV2 Small + frozen ZipDepth convex 2x"]
    MASKNET["Text mask network (whole picture, nearest trained shape)"]
    TEXTPLANE["Current matte and observation identity"]
    CAMERA["Foreground-adjusted zero and robust amplitude"]
    CURVE["Linear relative-depth coordinate"]
    CONTAINER["Independent signed displacement bound"]
    VERTICAL["75/25 vertical envelope share"]
    ROW["Horizontal majorant"]
    PLANE["Group P05/P95 and slope-limited per-eye grid"]
    INVERSE["At-most-11-step exact-settle inverse"]
    COLOR["One native linear-color sample"]
    ENCODE["Packed SBS and NVENC"]

    CAPTURE --> MATCH --> DOMAIN --> PREPROCESS --> DAV2
    REGION -. optional authority .-> MATCH
    DAV2 --> CAMERA --> CURVE --> CONTAINER --> VERTICAL --> ROW --> PLANE --> INVERSE
    CAPTURE -. current-ready infer work .-> MASKNET --> TEXTPLANE
    GAME["Game 3D helper coverage"] --> TEXTPLANE
    TEXTPLANE --> PLANE
    CAPTURE --> COLOR
    INVERSE --> COLOR --> ENCODE
```

Host 3D, Game 3D text games and Convert Video use one scene renderer. Live Game 3D can
separate [visible game text](#game-text-layers) around that renderer. The text network
or game helper supplies a matte. The GPU validates the matte against the current source,
groups its ink on the depth grid, and computes signed displacement quantiles under each
group. The [group pass](#text-mask) writes a draw-local pair of eye fields. The ordinary
inverse then samples the original source colour, including on the P010 MRT route.

The producer's Base, eye companion and ParallaxState stay immutable. Depth reuse observes
new text against the retained depth. Repeating an already packed frame runs no new draw.
An unavailable or unauthorized matte leaves the scene intact. Invalid depth still renders
flat. Group IDs, quantiles and conditioned eye fields carry no authority into the next frame.

`pass_t` in `src/platform/windows/host_sbs_pipeline.h` owns shader preparation, constants
and group storage per converter. Capture, presentation, encoding, file I/O and timing stay
with their callers. ReShade games that export a finished stereo pair bypass this pass.

## Authenticated production contract

The generated Depth Coordinate contract is the machine-readable authority. The current identity is
schema 152/tag `0x3744F729`, canonical SHA-256
`75f65b8c05682fda5f933b867afd93131286e1f03d1e7acf89c8463f0586cc96`. It binds the
complete policy below, including all subtitle field/ROI semantics. The generated named closure
groups in `tools/sbsbench/contracts/host-sbs-shader-closures-v1.json` are the shared C++, Python,
JSON, and documentation authority for every ordered shader set. Only the groups that bind stored
provenance keep a checked-in source pin, listed below: model calibration binds `preprocess`, the
contract and its dumps bind `parallax_v2_producer`, and the evaluator's renderer contract and
baselines bind `parallax_v2_live_renderer`. Editing one of their sources fails the build until
`generate_depth_coordinate_v2_contract.py --refresh-shader-identity` re-pins it. Every other
group's closure is derived from its sources at build time into `host_sbs_shader_build_identity.h`,
and Python readers compute it from the same sources, so editing those shaders changes no
checked-in file. The runtime still authenticates each installed source closure before it uses a
group. The optional `parallax_v2_p010_y` group remains fail-open to the canonical RGB-to-P010
path; diagnostic groups remain dump-only.

<!-- BEGIN GENERATED HOST SBS SHADER CLOSURES -->
<!-- Generated by tools/sbsbench/generate_host_sbs_shader_manifest.py. -->
| Closure group | Ordered roots | Source-closure SHA-256 |
| --- | ---: | --- |
| `preprocess` | 2 | `e3c2d621aa2d66c6a663680d4b348b69647c0598b0ce77083eecda6f4340bfe3` |
| `parallax_v2_producer` | 19 | `924a2026fdae912cd6733f629bf790145e6c7a029758e3e2913b87ecc02b9bd2` |
| `parallax_v2_live_renderer` | 2 | `2540435a165bf464d4a97359f0b0a2e688fbbb44a9f79578bce20fce37571301` |
<!-- END GENERATED HOST SBS SHADER CLOSURES -->

The contract admits the following production calibration:

| Property | Production value |
|---|---|
| Calibrated depth estimator | Depth Anything V2 Small FP16 |
| Calibrated model key | `depth_anything_v2_fp16` |
| Production composite | `prod_dav2_zipdepth_c2x_high_opset18` |
| Internal DAV2 output shapes | 12 landscape shapes, their portrait transposes and one square in [Authenticated resolution fitting](#authenticated-resolution-fitting). The [Q1920 hybrid](host-sbs-prod-zipdepth-convex2x.md#q1920) resizes the fused image to a patch-aligned 0.6875× ViT input. |
| Fused public/analysis/live shapes | Exactly twice each internal width and height |
| Raw coordinate scale | `2.0` DAV2 units |
| Gain per pop unit | `0.00375` source U |
| Direct parallax container | `0.04` source U per eye |
| Maximum horizontal slope | `0.5` |
| Maximum vertical shear | `2.0` |
| Vertical upper-envelope share | `0.75` |
| Convergence translation | exactly `0` |

The embedded DAV2 bytes and calibration, composite ONNX bytes, ZipDepth checkpoint, engine recipe,
preprocessing profile and shader closure, internal/public tensor relation, ordered producer closure,
state checksum, and renderer closure must also authenticate. The fused engine has one FP32 high-grid
input and one FP32 high-grid output. A bilinear resize supplies the internal DAV2 input and
the coarse DAV2 output never crosses the engine boundary. The same high output owns normalization,
temporal history, camera state, geometry conditioning, and publication. Live
Host SBS using Sunshine depth, production Web UI conversion, and the maintained benchmark harness require this pinned
composite. A missing, non-regular, unreadable, or hash-mismatched asset fails flat; no raw DAV2
runtime is selected. There is no supported Host SBS model selector.

### Adaptive geometry and subtitle plane

The adaptive policy is the sole production Host SBS pipeline. There is no geometry experiment
switch, scene-latched camera, nonlinear depth curve, or alternative subtitle plane. The serialized
`joint_plane_mode` word retains the fixed value `3` as an authenticated policy identifier; it is
not a configuration selector. Other values fail closed. Game 3D keeps its native depth policy.

The pipeline uses a Host-specific relative-depth adapter. Every finite real-content DAV2 value,
including edge foreground and signed values, contributes to the arithmetic mean and ordinary
min/max/variance statistics. A GPU histogram uses 256 bins over that same finite raw range;
P05 is the lower edge of its crossing bin and P95 is the upper edge of its crossing bin. These are
bounded-resolution histogram estimates, not exact sorted percentiles. Histogram population must
equal the valid real-content population. Empty, nonfinite, collapsed, malformed or incomplete
statistics render the current frame flat while an established camera holds; unavailable percentile
authority is canonical zero and cannot be replaced with extrema.

The producer shares the raw-depth traversal with the private normalization histogram. A 32-byte
analysis-domain record carries the validated tensor extent and real-content rectangle to both
scans, the map, and depth diagnostics. An invalid bound source excludes every tensor cell. Raw
coordinate replay supplies the full extent as content and uses the same scans and map.
The two populations remain independent: geometry uses the signed finite FrameStats range and
P05/P95 bounds above; normalization retains its nonnegative validity, unsigned float-bit extrema
(including signed zero), P02/P98 policy, and its existing floored-range bin arithmetic. Each group
overwrites both sets of partial bins. The existing quantile resolve publishes the geometry tail
and overwrites the normalization histogram before the unchanged range EMA consumes it. The
separate normalization-histogram traversal is retired. Sharing the scan does not merge statistical
authority or normalize geometry into `[0,1]`.

The camera observes two targets from the same statistics. Higher depth values are nearer.

```text
half_span   = (P95 - P05) / 2
midpoint    = P05 + half_span
correction  = clamp(0.5 * (mean(raw) - midpoint), 0, 0.25 * half_span)
zero_target = mean(raw) - correction
floor_ratio = clamp(1 + (2 - pop_strength) * 0.25, 0.625, 1.125)
minimum_D   = raw_coordinate_scale * floor_ratio
D_target    = max(half_span, minimum_D)
k_target    = 1 / D_target
```

When a near subject grows to fill most of the frame, the mean can follow it toward the
viewer. Above the robust midpoint, the zero target follows half of that excess until
the correction reaches one eighth of the P05–P95 span. Below the midpoint it stays at
the mean. For example, with surfaces at 0 and 8 and near coverage rising from 50% to
75%, the target moves from 4 to 5 instead of 6. The divisor stays at 4. This is a
distribution heuristic. It does not track objects, and changes in percentile membership
can move the midpoint. The cap uses the observed span even in shallow scenes.

The authenticated model's `raw_coordinate_scale` is currently `2.0`. This gives
`minimum_D = 3.0 - 0.5 * pop_strength` across the pad. At strengths 1.5, 2.0 and 3.5
the floor is 2.25, 2.0 and 1.25 respectively. The observed half-span takes over above
each floor. Evaluator strengths outside the pad range keep the nearest endpoint floor.
The floor is the existing model-specific artistic amplitude reference, not a measured noise floor
or a conversion to physical inverse distance. It prevents tiny positive contrast from automatically
earning full stereo strength. No normalized `[0,1]` depth texture is needed. This adapter does not
establish a universal physical calibration between DAV2 values and Game 3D device/camera depth.

A horizontal pad change applies the new target divisor immediately if the change in the
floor affects this observation. An invalid observation retains the last applied floor
ratio in the sealed camera until the next usable observation. Further pad edits compare
the latest request with that original ratio. A vertical-only change leaves this logic alone.

Each fresh valid observation sets `zero = zero_target` immediately. Adding the same offset to
every raw depth therefore moves zero by the same amount on that frame. A composition change
can also move zero in a single frame, shifting objects that stayed at the same raw depth.

The first valid source-time observation initializes inverse scale immediately. Later
fresh valid observations use `alpha=1-exp(-dt/0.5)` and
`k_new=k*exp(clamp(alpha*(log(k_target)-log(k)), -log(2)*dt, +log(2)*dt))`.
Automatic scale changes can double or halve inverse scale at most once per second. The sealed 64-bit source clock
is in microseconds. Zero, repeated or regressed clocks cannot authorize either update.
During automatic adaptation the first valid observation after a gap over 250 ms or an interruption updates zero and retains
the previous scale while rearming its clock. The controller has no scene-cut input. A true input-domain reset
reinitializes the complete 28-word state to its sealed initial values. Authenticated reuse freezes
the depth and this controller state, so a static input can pause unfinished adaptation. It does
not freeze the text protection, which is observed on every committed root.

The shader names this zero/scale/clock payload `V2AdaptiveCameraState`. Its four integer vectors
and historical state-tail wire names retain their existing layout and checksum order. Requested
pop gain remains configuration; there is no quality-responsive gain controller.

Gain, depth mapping and the display guard remain separate. The coordinate is
`u=(raw-zero)*k`, and the producer maps it directly:

```text
requested_gain = 0.00375 * pop_strength
mapping_gain   = requested_gain * window_multiplier
candidate      = clamp(mapping_gain * (u + zero_adjustment), -0.04, +0.04)
```

The default coordinate map has no depth curve or soft envelope. The opt-in
[Volume experiment](#local-volume-experiment) adds a spatial correction to the request before
the same hard bound. The signed hard bound is a representation guard,
independent of requested gain; it does not turn small raw-depth contrast into full disparity.
The native 75/25 vertical envelope and row majorant still condition that candidate. At fixed
gain and divisor, two unsaturated pre-limiter samples have separation
`mapping_gain*(raw_a-raw_b)/D`, independent of the zero. Moving zero therefore shifts their
pre-limiter placement together. Hard saturation can clip that separation, and the spatial
limiters can alter local relief. Adaptive changes to D still change strength. The floor
intentionally breaks multiplicative affine invariance when active; filtering inverse scale
also does not cancel arbitrary independently changing per-frame model gauges. Composition changes,
temporal pumping and foreground relief still require paired evaluation and physical live inspection.

When the compact shaders are available, a direct live observation with horizontal tensor padding
and a content interval wide enough for parallel limiting maps and limits only the admitted columns.
The mapper still dispatches across the whole tensor when it copies the three NCHW history planes.
When it skips that copy, the Map dispatch also shrinks to the admitted width. The horizontal
majorant scans the admitted interval and fills each margin from its input edge value and the
completed majorant at that edge, decayed by distance with the same Q30 step. This produces the
full Base field with the same values as processing the repeated columns. Narrow intervals,
receipt-gated completions, replay, and diagnostic snapshots use the full-grid stages.
Ordinary live observations can omit the candidate and both vertical intermediate views.
Dump 3D requires all three fields from a known full-grid writer because a zero-group hold
leaves the previous fields in place.

The [text group pass](#text-mask) computes the displacement for each group independently.

For an exact authorized ROI, ordinary Base uses the continuous full-capture inverse.
DAV2 still analyzes only the authorized video/client rectangle. The renderer embeds Base
into full-source coordinates and extends each signed boundary value through the
existing slope-limited exterior collar. The field reaches zero beyond that collar; nearby browser
pixels may move smoothly. The ROI interior is not tapered merely because it approaches an edge.
Both eyes sample the original full matched capture once, preserving source V. There is no separate
browser visibility plane, rim detector, ownership selector or repeated-column fill.

Foreground can still project beyond the original video rectangle. This continuous warp trades some
nearby browser deformation for a smooth transition. It does not reconstruct video content beyond
the original crop or recover the silhouette of an already-cropped object. A cropped foreground can
still have conflicting framing cues; neither continuous depth nor a smoother browser sample proves
comfortable out-of-screen projection. The [dump map contract](../tools/sbsbench/DUMP_FORMAT.md#analysis-domains-and-window-provenance)
records the source coordinates and finite-source boundary of the very same per-eye grid.

The canonical current pipeline retains the existing limiter, joined depth and text-mask observation
and atomic publication. A policy change must be evaluated with exact source clocks, authenticated
models and per-leg provenance. Retired versions remain in Git for historical comparisons.
## Color and HDR

Remote-session [stream gamma](stream-gamma.md) is applied only in the final encoder conversion.
It leaves the native warp and Host AI model preprocessing unchanged; its owning document defines
the curve, reference white, live acknowledgement, and optional luma-MRT selection.

The model and the rendered color have different color requirements:

- BGRA8 SDR capture is interpreted as display-referred sRGB for model preprocessing.
- FP16 scRGB HDR capture remains linear Rec.709/scRGB for rendering. DAV2 preprocessing applies
  the luminance-preserving absolute tone map and sRGB transfer to the full highlight range.
- The stereo warp applies no transfer function, gamut conversion, sharpening, or post-warp blur.
  Each eye takes one sample from the original source texture in its native linear or encoded domain.
- The encoder conversion stage produces SDR YUV or Rec.2100 PQ and carries the validated HDR
  metadata. On the live native-encoder path, an authenticated FP16-to-HDR-P010 encode may use an
  optional MRT that writes the packed FP16 warp and its bit-equivalent P010 luma together; the
  chroma pass reads that exact packed intermediate. Its left-sited 4:2:0 filter converts each of
  six source texels into the target transfer/gamut before applying horizontal `[1,2,1]/4` and
  vertical `[1,1]/2` weights. Hardware bilinear sampling of linear light before PQ/OETF would
  change chroma at brightness and color edges. Every horizontal footprint clamps to its own eye,
  and packed width is divisible by four so no chroma cell serves both eyes. This final pass is
  always 1:1 with the packed intermediate; any source resizing already happened in the warp, or,
  for Game 3D eyes authored at another size, in a resample pass that reads each output eye only
  from its own source half.
  On native HDR Host AI output, a supported P010 chroma-plane UAV lets one compute tile share the
  transfer-converted texels across neighboring samples. The tile and raster shaders use the same
  filter and matrix, and surfaces without the UAV use the raster shader.
  Ordinary unrotated 1:1 host video, including input to Client SBS, uses the same texel-conversion
  filter with whole-texture clamping. Generic 2D scaling or Windows rotation retains its existing
  sampled-source conversion; those paths are outside this exact-raster filtering contract.
  Dump 3D, local RGB,
  offline conversion/evaluation, SDR, flat, and unavailable-MRT cases retain the canonical separate
  warp/Y/UV path. Host SBS does not independently reinterpret the stream's color metadata.

Tone-mapped debug PNGs are viewing aids, not numeric HDR evidence. Use the floating-point dump
artifacts and manifest color fields when auditing the pipeline.

## Adaptive camera and raw coordinate

The [adaptive geometry policy](#adaptive-geometry-and-subtitle-plane) owns zero, amplitude and
source-time filtering. This section describes their shared statistics and analysis domain.

For each finite public high-resolution depth field, the producer calculates exact extrema,
arithmetic mean, and population standard deviation on the fused composite's single grid. Standard
deviation is validity evidence only. A field with
`sigma <= 1e-6` is collapsed and cannot produce current-frame geometry.

The same GPU traversal also produces the raw normalization reduction consumed by the percentile
histogram and temporal range scaler. V2 moments continue to admit every finite value, including a
finite negative value, while normalization separately counts only finite values greater than or
equal to zero. Its min/max remain the exact unsigned float-bit reduction used by the prior dedicated
pass, including its signed-zero behavior. A negative or non-finite admitted texel therefore
invalidates normalization without changing V2's finite-value moment semantics. The one-thread frame
resolve writes both records before normalization continues; there is no second full-tensor min/max
traversal.

The zero plane follows the current foreground-adjusted target. Only the amplitude tracks
its robust model-prior-bounded spread over time. Occupancy-weighted mean statistics
include peripheral foreground without selecting a preferred central object.
For an authorized window-region ROI, extrema, mean, standard deviation, and all depth
histories are computed from the cropped analysis domain only. Pixels outside the selected Chromium
video or foreground-client content source do not pull its zero-plane observation. Entering or leaving ROI
analysis, changing its authority kind, identity or dimensions, or changing its input transfer
domain resets the temporal and adaptive-camera state before the new domain is used. Chromium-video and foreground-client
authority are distinct even if their rectangles happen to match. Translating the same ROI without
changing its dimensions is not a new analysis domain, so an ordinary window move does not by itself
reacquire the camera.

## Text protection and UI plane

The `text_group_planes` shader group consumes native colour, immutable Base, ParallaxState,
the R32_UINT matte, the RGBA16F reference band and the SCT6 identity. The b2 geometry and b3
analysis rectangle, generation and colour mode must name the same observation. The
current-colour check runs before grouping. It translates full source coordinates into
the helper's cropped rows using the crop origin. The depth grid still spans the whole
analysis picture, including above and below those rows.

### Text mask

Text in the picture is protected pixel by pixel. There are no lines, boxes or rectangles
anywhere in the chain: a pixel is protected because the text mask marks it, and for no other
reason. The mask network reads the whole picture. A [Game 3D text game's text](#given-text-mask)
has its mask given with its own place, and takes the same chain from the matte on.

**The band.** Every row of the analysed picture: its crop is the whole picture, top row 0
(`source_crop_whole_picture`, `V2TextMaskComputeCrop`, `text_mask_source_crop_height`).
`host_sbs_text_mask_preprocess_cs.hlsl` reduces it to the network's picture of it: the one of the
contract's `picture_shapes` (seven, from 544x960 upright to 1344x384) whose width to height is
nearest the picture's own, 960x544 for 16:9 (`models::text_mask_shape_for`, the choice training
and scoring make in `tools/text_mask/elements.py`). What is left of a stretch is the distance to
the nearest shape. Each cell is the plain mean of the pixels it covers, as display colour held to
0..1, planes R, G, B. Each area window writes only the native pixels from its rounded-up start to its
exclusive rounded-up end, so overlapping windows share no writes. The pass keeps the band at native
size (`RGBA16F`, display colour, alpha 1 where the captured value is a number) for the draw. The mask
covers the whole band: no interval of its rows, and no interval of the field's rows, is singled
out.

**The network.** `models/text_mask_small_mixed_fp16_fp32io.onnx` runs beside the depth model as
the optional child of the same conditional root. Aster45 classifies each cell as ground,
text, or line and decoration. Its
output is two planes of the input's size: the text answer's probability, and the line answer's
where a line is the likelier half (0 elsewhere). Its height and width are free in the graph, and
the engine holds one profile of exactly each of the seven shapes (one profile over all of them
sizes a context for a picture no shape has: 206 MiB of device memory against 92); no shape holds
more cells than 960x544, so the buffers shared with CUDA keep its size. A picture of another shape
than the last binds that shape's profile and recaptures the graph on a forced root, as a moved
buffer does; a picture whose ratio lies at the line between two shapes keeps the one it had
(`text_mask_shape_hold`). Only a successful submission with the network armed updates the held
shape. A dropped candidate leaves the captured profile and addresses untouched. `tools/text_mask/simple/host_shapes.py`
checks six full-frame aspect ratios against the model's own mask. The native
`PackagedMaskFollowsVideoProfileTransitions` test also covers 3.5:1 video windows
and switches through all seven mask profiles. How the
network was trained, scored and packaged, and how to rebuild the packaged files, is owned by
[the text mask model's own folder](../tools/text_mask/README.md).

**The native pass.** `host_sbs_text_mask_cs.hlsl` computes the matte at native resolution.
Only mask qualification allocates the optional R32_UINT alpha8 texture. Each answer
is enlarged to the band: the four cells around the pixel blended by its place among their
centres, as the model's own scoring enlarges it; the band's width and its height each map to the
grid on their own, which undoes what stretch the nearest shape left. Each is rounded to eight bits; the
diagnostic opacity is the greater. The matte stores 1 where the text is 38 of 255 or more, 2 where only the
line is (the value that marked a pixel only a corner logo protected; the plane passes still call
it the logo's). Text and lines are therefore one opacity and one matte, and nothing after the pass
tells them apart.

**Spatial groups.** The Windows bench exports the live groups with `--text-groups`
and `--text-mask-qualification`. A marked source pixel maps to the depth texel
containing its centre, exactly as in `count_main`. Padding stays empty. The matte still decides
which individual source pixels are marked when several map to one depth texel.

`text_groups.json` pairs each frame with its mask by completion, time and hashes.
The two little-endian uint32 arrays pack the live depth grid in 4×4 blocks. For
depth texel `(x,y)`, read both arrays at `(x/4,y/4)` using integer division. Its
group is the label if coverage bit `4*(y%4) + x%4` is set, otherwise zero.
Connectivity uses 2×2 neighbourhoods of blocks and bridges gaps by local stroke
height, more readily along a line than between lines. Close independent elements
can merge and widely spaced elements can split. IDs are sparse and local to one
frame. No depth values or previous groups enter this decision. After linking, the
GPU sums the set bits at each root and drops groups covering fewer than 128 distinct
depth texels. The label and coverage become zero together. Schema 2 records the
cutoff and whether the optional Base field is present. Schema 1 was unfiltered.

Run `tools/text_mask/simple/inspect_groups.py <bench-output> --out bounds.json`
to check coverage against the matte and list source pixel counts and half-open
bounding boxes. Boxes include whitespace and must never replace the mask.

**GPU group planes.** Add `--text-group-planes` to export post-limit `base.f32`,
`planes.u32` and the actual stacked `eyes.f32`. At each retained label the four
uint32 words give the sample start and end indices and the float bits of P95 and weight.
Only entries named by the current labels are valid. The optional GPU time is the median
of seven warmed grid preparations and ordinary draws, excluding inference and readback.
Schema 11 qualification observes the ordinary shader and its actual t15 eye field.
The inspector's `--fields-dir` output is the reference blend on Base before conditioning.

The grid determines membership and minimum size only. Sample signed post-limit Base
bilinearly at each RGB-confirmed native ink pixel centre. Two ink pixels in one depth
texel contribute two samples. Whitespace contributes none. The nearest-rank
P95 is the target P. Let D be P95 minus P05 in per-eye source pixels. Each
covered sample q becomes `q + (P - q) * D² / (1 + D²)`. A flat group stays at
its original depth. One pixel of spread gives equal shares. On Base before slope conditioning, the middle 90% then
spans `D / (1 + D²)`, at most half a pixel. There is no extra forward offset,
frame history, timer or threshold for switching protection on. An invalid sample
leaves that group unchanged. Membership and quantiles can still change abruptly
between frames.

A GPU row scan translates the crop origin, records occupied rows and enables indirect
dispatches. An empty matte schedules no grouping, rank selection or native field work.
Each retained group splits into chunks of at most 4096 samples. Four bytewise radix
steps combine the chunk histograms to select both signed FP32 ranks exactly. Each eye
blends from its existing scene displacement (or Base without an eye companion). Only
confirmed native ink pixels receive the target. The ordinary horizontal majorant
restores the per-eye slope bounds, so neighbouring pixels may move at a discontinuity.
The native field covers occupied rows and one neighbouring row on either side for
bilinear filtering. Elsewhere the ordinary inverse samples the original scene grid
directly, avoiding a second resampling. Dumps and qualification fill unused rows
with the original scene for a complete texture. The timed draws skip that export work.

**Producer record.** The completed root in `host_sbs_text_identity_cs.hlsl` arms
the network mask when applicable and publishes a 32-word SCT6 identity. A held
root keeps the previous observation. The matte and band are published alongside
the identity before admitting another observation. Words 2 and 23 indicate a current
mask. Words 4–7 bind frame and analysis generation, 8–13 name the picture, crop and
field, and 16–19 are the content rectangle. Words 20–21 hold the depth owner's time
and 22 the recipe. Words 24–25 hold the current observation time, 26 indicates usable
geometry and 27 reports ink for a given mask. Words 3, 14–15 and 28–31 are zero.
The producer queues GPU work without a separate text readback.

### Given text mask

A [Game 3D text game](reshade-sbs.md#text-games) supplies its own text: the helper loaded into it
publishes the coverage of every piece of text the game draws. That picture is the frame's text
mask in place of the [mask network's](#text-mask). The identity and reuse rules are shared.
The host never looks for such a game's text in the
picture. A frame for which the helper gives nothing has a mask all the same, an empty one over
the rows the last mask covered: its records say that there is no text, exactly as they do for
text the picture does not show, and the planes keep their size while lines come and go.

On the host, `text_game_text_t` (`src/platform/windows/text_game_text.h`)
owns the game in front and the helper's text on the device. While a game with a loaded helper
is in front the subtitle context is of kind `game-text`, keyed by the game's root HWND and
process; the registry and the owner's list are then not asked about that process. A text game
nothing is loaded into has no such context: to the text chain it is an application like any
other, admitted only where the owner lists its executable. A given mask is written into the
mask pass's own planes, so it needs the text protection as a whole; where that is unavailable
no text is protected, given or found. For each
frame of that context the converter hands the estimator the coverage picture (premultiplied
BGRA in the game's own colours), the game's client rectangle in the captured picture, and the
rows the text is in. There is no band: the mask covers the text's rows and no others. The rows
are only counted in steps of 16 and kept while the game's picture stays in place, so that lines
of different height share one set of planes, and are given up once the text has needed less
than half of them for three seconds.

`host_sbs_text_given_mask_cs.hlsl` makes the matte when the frame is submitted, because it needs
that frame's picture. The helper knows when a game draws text, not when it shows it: a game
types a line in, fades each letter in as it types it, draws a line before the screen has it, and
hides its dialogue without drawing anything. So text is protected only where the picture shows
it, and the pass measures that the same way for every kind of text: a letter is on screen when
the picture differs inside the letter from just outside it, the way the letter's colour says it
should.

For a texel inside a glyph, the nearest texel that is clear of every glyph and has another
clear texel beyond it, looked for up to twelve coverage texels away in the four directions,
stands for the picture without the text. With coverage `c` and colour `t` the text would move
the picture from that reference `r` by `c (t - r)`; the picture has moved by its own colour
less `r`, both as display code values (an HDR capture is first divided by the desktop's SDR
white). The share of the first that the second holds is how far the letter is there: 0 not at
all, 1 as the helper drew it.

No texel answers alone. Over the texels of a stretch the pass sums what the text would do, as
the square of that move, and how much of it the picture holds, as the product of the two moves,
with no texel holding more than one and a half times its own square either way. The ratio of
the sums is how far the stretch is there. A faint letter adds little to either sum and a solid
one much, so a letter still fading in is judged from its first frames once enough texels stand
together, and what a scene adds by chance cancels over the texels instead of passing one by
one. Text the colour of what is behind it adds nothing: it cannot be judged, and cannot be seen
either.

A texel of the text has the opacity every text mask protects from, 38 of 255. The rule asks for
no second colour, so plain text is judged like outlined text. It holds at any opacity, whether
the helper's picture fades with the screen or is ahead of it. A scene that merely has the
letter's colour, inside and outside alike, measures 0, and so does hidden text. Texels whose
four neighbours have their coverage and colour are the interior of a stroke: a picture one texel
off still has them inside the letter, and the reference keeps a clear texel between itself and
the glyph for the same reason. Solid texels (coverage 0.95 or more) that are not interior are
summed apart and stand in where strokes are too thin to have an interior.

Text answers stretch by stretch. A cell is one row of one block of 64 columns; the first pass
(`given_observe_main`) keeps for each cell its texels of the text and the count and two sums of
its judged texels of both sorts. A stretch is a run of rows that hold texels of the text in a
block or in the block on either side, and `given_judge_main` judges it over those three blocks.
There is enough to judge with 16 texels whose squares sum to 2, about what 16 texels of white
text on black would do at a fifth of full strength. A stretch is shown when a quarter of what
its interior texels would do is there; without enough of those the other solid texels are
summed with them; and a stretch without enough of either is left to the whole text, by the same
quarter. So each letter of a line being typed is protected as it appears, the block ahead of
the letters with them, a line the game has hidden beside one it still shows is let go, a letter
the screen does not have yet is not protected on account of its neighbours further along, and a
line the screen is still bringing in is protected from a quarter of its strength.

`given_matte_main` writes the matte of the rows: 1 where the coverage reaches the cutoff and the
picture shows the pixel's stretch. It keeps the opacity for the same pixels, and copies the
picture under the rows as display colour, which the draw compares with the picture it is about
to warp. The completed root publishes the identity with the given rows and
the helper's ink flag. No mask network pass runs.

#### Game text layers

On a full-source or foreground-window Game 3D submission, the given mask is observed on the original
capture before depth preprocessing. The converter can then draw the confirmed glyphs
into two surfaces owned by that matched capture slot. The first is the scene used for
depth, near-identical detection and ordinary stereo reprojection. The second holds
premultiplied glyphs in the captured transfer. After the scene warp the GPU samples the
signed post-limit Base field bilinearly at each confirmed ink pixel centre with nonzero
separated alpha. It uses the field content rectangle to exclude padding. A compact list
of signed FP32 keys gives the nearest-rank P95, the same rank as ordinary group protection.
All visible dialogue shares this one value, with no forward bias, floor or frame history.
A draw without samples uses zero. The overlay scales the local disparity by client width
over captured width once and shifts the two eyes in opposite directions inside the content
fit. The destination is clipped to the intersection of the client and the analysed region
before either eye samples the shifted ink. Luma and chroma both come from the result.
Text leaves the scene's eye fields intact.
The matte is
local to the analysed rectangle and its clipped row band. Both layer surfaces stay in
desktop coordinates. The helper's underlay uses client coordinates, so moving a window
changes its origin without changing its texture dimensions. Sample searches stop at the
client and analysis boundaries. A Chromium video region cannot select this path.

The optional Direct2D underlay covers a recent opaque redraw at 1:1 scale. The helper
copies the previous text rows with a small margin before the first draw after a clear
and publishes only pixels under ink after a successful EndDraw. The next EndDraw on
that target invalidates the previous copy before presentation even if glyphs repeat. The host
checks process creation time, dimensions, row bounds, freshness and both sequence
counters. Each redraw may supply a single desktop content timestamp at or after EndDraw submission
and within 50 ms of it. A cursor-only repeat with the same content timestamp can share it.
An older helper without the timestamp still supplies the mask for local reconstruction.
The shader tests the candidate colour against
the captured composite. Opaque ink hides its background completely, so this test cannot
prove the two frames coincide. Where the underlay is missing or rejected, the shader
estimates the hidden colour from the current frame. It searches along eight directions
for two consecutive clear samples within the game client and analysis rectangle, then
combines the nearest valid colour on each ray with inverse squared distance weights.
The first search covers 16 steps. Only enclosed stroke interiors extend to 32 and then
64 steps. If all rays remain covered, the shader samples just outside the reported
text band at the same column, subject to the same client and analysis bounds.
This can lose detail across edges and complex textures. With no finite, usable samples
the pixel stays in the scene and Dump 3D marks it unresolved. The separate layer
derives its colour from the actual source, including fades. An unchanged text mask
never freezes a background.

When a helper supplies the text context, a changed capture timestamp requires a fresh
split even if DDup reports only cursor motion or damage outside the game window. The GPU
can still reuse scene depth after observing the new picture. This avoids switching to
ordinary group protection on cursor updates and avoids retaining stale dialogue. An unavailable
layer pass uses ordinary matched RGB and group protection. A repeated packed frame already
contains both layers.

Dump 3D keeps the same scene warp and overlay. For a separated frame, the mode in
`subtitle_conditioning.json` is `game-text-layers-v2`. The original picture is
`game_original.png`, the scene supplied to the warp is `source.png`, its analysis crop
is `depth_input_source.png`, the premultiplied text preview is `game_ink.png`, and
`sbs.png` includes the overlay. The native captures and optional per-pixel evidence are
described in [the dump format](../tools/sbsbench/DUMP_FORMAT.md#game-3d-text-layers).

#### Ordinary group protection

SCT6 must match the retained depth clock, analysis generation, source, crop, field,
content and recipe. Each draw checks current RGB against the retained band. A repeated
packed frame has no new draw. Suppressed work uses the scene alone.

No pass writes text into a scene field, and there is no separate conditioned Final field. Dump 3D
stores the Base field after the limiter as `v2_final_parallax.f32`.

Live text protection runs only in Host AI 3D with authenticated video context.
The Chromium helper must supply current positive semantic video evidence, including its distinct
fullscreen result; a generic foreground depth ROI or fullscreen geometry alone grants nothing.
For native players, the current causal foreground process must match the full executable path of
a Windows `Software\Clients\Media` registration with a video file-association capability. A bounded
background registry census supplies this application classification without a player-name list.
It proves a registered video-player application, not that media is loaded or playing; an empty or
audio-only window in that application remains eligible. Players without qualifying registration,
including unregistered portable installations, and unavailable evidence fail closed unless the
owner lists that executable in [`sbs_3d_subtitle_apps`](configuration.md#sbs_3d_subtitle_apps).
The list is empty by default, so no application, including the Windows shell, gains subtitle
protection on its own. The current foreground executable is compared with it on every foreground
observation, so the Web UI changes a running stream at once. A listed application is admitted,
when it is the causal whole-client foreground, as a `foreground-app` context keyed by root HWND and
process. It carries no video evidence: the owner's per-application choice is its only authority, and
it changes admission only. The [text mask](#text-mask) and the plane are the same for every
context kind; there is no per-kind text rule. Registration is evaluated first, so a
registered player keeps its kind. A browser window whose helper identity matches still requires
its own video evidence and never falls through to this route. A Game 3D text game the session
converts is a `game-text` context while it is in front, whatever the list says: its text is the
[mask it gives](#given-text-mask), and the mask network does not run for it. Game 3D with the
add-on does not use this mask or protection path.

The live subtitle-context generation is independent of the depth analysis domain. Context loss or
identity change revokes pending completions, retained analysis lineage and packed output, including
full-source output. Sampling continues while inference is busy, so leaving video and returning to
the same window cannot revive an earlier conditioned frame. Semantic identity uses context kind,
root HWND and process, plus the browser document/video identity for Chromium. Causal geometry runs
and their foreground/browser epochs remain independently authenticated per matched frame.
For extension reports, the host tracks the ready clip's start independently of the rectangle.
Scrolling can put a new rectangle ahead of the captured desktop. An already admitted clip keeps
its generation during this gap only with the same root, process, document, player, clip
and uninterrupted clip identity. The foreground must still be causal, the heartbeat fresh,
the new bounds valid for this output and the captured content at least as recent as the clip.
The host withholds the browser projection and temporarily suppresses text on these frames.
Each geometry change retires positioned output immediately. For a moving windowed video
the depth crop falls back to the ordinary foreground or full source until the rectangle
has been stable for 120 ms. A brief withdrawal and return of the same video also starts
this interval. Unchanged heartbeats do not extend it. Changes to the clipped video
revoke the video crop and positioned text immediately. They preserve the depth history
of an unchanged foreground client that is already serving as the fallback. Changing the
actual analysis region still resets its history. At rest the tracker requests one new observation even on
a paused desktop and checks pixel causality and authority again before using the crop.
Loading, loss of video, a stale heartbeat or a player change breaks clip
continuity even when identifiers are later reused. IA2 lacks an independent clip identifier and
still requires causal geometry. Diagnostic dumps cannot enable text on unmatched browser pixels.
During native interactive move/size, a newly revalidated root HWND/process can retain an already
admitted semantic context for suppression without carrying a monitor, rectangle or geometry
generation. Native-player retention still requires current registry membership, and foreground-app
retention the application's current listing. Chromium retention
requires a fresh positive helper heartbeat for the same root/process/document/video; its rectangle
and geometry-authority epoch are not used as current geometry or as substitutes for heartbeat
freshness. Missing, stale or replaced evidence selects hard disable, and a
disabled context cannot become eligible while the modal loop remains active. This does not waive
the existing history reset on a real ROI/full-source or resized analysis-domain transition.
Packed output that used an ROI or enabled subtitle treatment retains its foreground, region,
browser and modal authority separately from semantic identity. A change revokes those positioned
pixels even for full-capture depth or an unchanged source timestamp; full-source Base-only packed
output retains its ordinary presentation-continuity policy.
The next admitted context generation
clears the text identity and band, and forces a fresh
observation.
The context transition does not itself reset
depth or camera state. A real depth-domain transition retains its existing broader reset.
Explicit offline video consumers keep their default eligible request with context generation zero;
their evaluator identity and epoch behavior are unchanged.

The subtitle route uses a [text mask](#text-mask) and independent group planes. It does
not run text recognition, language classification, or logo recognition. The generated contract's
`text_mask` section owns the network's artifact and source hashes,
its engine recipe and its preprocessing profile.

## Pop and the displacement bound

The horizontal axis controls both gain and the minimum divisor. The vertical axis controls
placement. For a given pad position the default depth mapping is linear.

```text
u = (raw - zero) / D
requested_gain = pop_strength * 0.00375
mapping_gain = requested_gain * window_multiplier
candidate = clamp(mapping_gain * (u + zero_adjustment), -0.04, +0.04)
```

For an authenticated Chromium video rectangle or a Game 3D text game's foreground client
rectangle, `window_multiplier = min(1.5, sqrt(source_width / ROI_width))`. All other inputs
use 1. The estimator takes both widths from the same captured frame. The camera still
uses the pad gain for its minimum D. A multiplier change forces inference so the previous
mapping cannot survive a resize or mode change. The boost precedes the hard bound and both
spatial limiters. Full-width content and packed Game 3D exports are unchanged.

The effective zero is `zero - D * zero_adjustment`. The vertical axis ranges from
`-0.20` to `+0.80` in steps of `0.01`, starting at zero. Positive moves the image
toward the viewer. The adjustment occupies the first spare coordinate constant in the live
GPU mapping and leaves camera observations and adaptation intact. A local surface has its own
adjustment in the same range. Offline conversion and the evaluator keep zero adjustment.

Whoever presents a live conversion owns its strength and may change it while the conversion
runs. The live range is `1.5` to `3.5` in steps of `0.05`. The default is `2.0`.

- A remote stream's client sends the encrypted control message `0x300E` with an eight-byte
  body: version `u8=1`, source `u8` (`0` Host 3D, `1` Game 3D), reserved `u16LE=0`, strength
  `float32LE`. The host advertises it as `HostSbsStrengthV1Supported` in its server information
  and as `a=x-ss-video.hostSbsStrengthVersion:1` in the session description. There is no
  acknowledgement. The telemetry state reports the Host 3D strength in effect.
  With `a=x-ss-video.hostSbsDepthPadVersion:1` the client can instead send version 2
  with signed adjustment hundredths in byte 2 and zero in byte 3. Both coordinates
  are published atomically per source. With Volume enabled the host also advertises
  `a=x-ss-video.hostSbsVolumeVersion:1`. Version 3 keeps the same layout with an unsigned
  Volume step (0 through 70 in 5% increments up to 350%) in byte 3. All three fields are admitted together.
  Version 1 selects zero adjustment. A body of
  another shape or a strength outside the range is dropped. The host keeps one strength per
  source for the stream, across mode changes.
- Each local surface keeps its own [settings](configuration.md#local_ar_pop_strength)
  for the pad and Volume slider. An update publishes one snapshot including all three
  values for both conversion routes. Legacy single-axis requests preserve the other fields.

For a Game 3D export the add-on scales the game's own strength, with `1.75` leaving it
unchanged and the default `2.0` adding about 14% before clamping ([consumer strength](reshade-sbs.md)). A text game converted by the Host depth
pipeline uses the Game 3D pad directly. For packed exports the host translates each eye by
`±requested_gain * zero_adjustment` in eye-width units and applies uniform overscan of
`1 + 2 * abs(shift)` inside each original eye rectangle. Independent controls use the gain at 3.50 for
this shift. Zero adjustment keeps the original pass. The add-on receives Pop and Volume
together and applies local curvature to native depth before either limiter and UI pinning.

Changing either axis requests a new depth root even on a paused capture or an unchanged video
region. While the estimator is busy the latest value remains pending. An edit cannot
redeliver the previous mapped field. With authenticated DDup lineage the ordinary
GPU detector may retain the raw tensor. For an edit only, a paused capture may
present the identical content timestamp and identical nonzero token from the same
history. Moving images still require a complete ordered interval. Focus changes,
missing proof, domain changes and forced dumps keep the ordinary inference path.
On a valid reuse the finalizer writes a separate D3D-only indirect argument buffer
for camera floor, mapping, and both limiter axes. Infer and invalid receipts write
zero work there. The mapper reads the current depth field and pad weight,
and updates neither the comparison input nor its owner. It uses the same vertical,
horizontal and per-eye limiting as fresh inference. Text observes the resulting Base.
On a horizontal change the second spare coordinate constant carries the previous gain.
If the two settings give different target divisors for this observation, the camera applies
the new target immediately, even on the first valid observation after a pause. Vertical-only
edits and wide scenes retain normal scale smoothing. A retained observation
earns no extra smoothing time. Only a change to the effective floor updates
its scale and target, using the last valid quantiles and the uncompensated pad gain.
Each completed
observation and telemetry sample reports the strength used for its own field.
The offline pass and the evaluator keep the strength they start with. A Web UI conversion
starts at the live default `2.0`. The evaluator starts at `1.75`, or the harness's
`--pop-strength`.
The signed bound is a pointwise representation guard. No nonlinear curve, soft container,
endpoint normalization or adaptive gain controller participates in this map. The historical state slots `convergence_curve=0` and
`container_scale=1` remain checked inert ABI values and cannot select another mapping.

### Local Volume experiment

`sbs_3d_volume` defaults to off. Tune 14 uses the current depth field for all
valid analysis surfaces, independent of Focus, category and matte availability.
Only Focus requests RVM. The first spare joint-plane word (`joint_plane_reserved0`)
is 0 for the linear path and 1 for Volume. Other values invalidate the constants.
The second word (`joint_plane_reserved1`) carries the float bits of the Volume
weight. Disabled producers send zero. The third word is zero on legacy producers.
For the independent pad it is the Volume percentage plus one (1 through 351).
The admitted weight is 0 at 0% and 2 at all nonzero percentages. The camera keeps
its adaptive observations and uses the minimum floor ratio at every pad position.
The linear request is `mapping_gain * u + 3.50 * gain_per_pop * zero_adjustment`.
Measure relief at the unshifted reference gain of 3.50 Pop, then transfer the bounded
correction to the real request. Keep the temporary reference unbounded until that
transfer so display clipping cannot produce relief on flat depth. Bound every
actual display candidate, including the unsupported fallback.
The independent relief pass and Game 3D share a chord check. For each opposing
pair, fade support in as the smaller absolute center-to-endpoint difference grows
from 2% to 12% of the larger one. Fade support out at 0.0015–0.0032 per-eye U
excursion. Host evaluates excursion per chord and Game 3D conservatively uses
the larger of its two axes. This reuses the existing taps on both paths.
The shared `StereoVolumeCorrection` scales linearly to 100%. Above 100% it
admits 80% of the additional requested gain, then rounds the last part of the
response smoothly into the local cap. Thus 350% requests up to 3 times the
reference correction on supported, unsaturated pixels. The 0.002 per-eye UV
limit, final display budget, both spatial limiters and UI protection remain active.
A dump records `parallax_v2_volume_percent=-1` for the legacy path.

The following Pop-to-weight curve applies only to legacy controls.
An enabled producer must supply a finite weight from 0 to 2. Derive it before
window compensation, independently of the vertical coordinate. Use smoothstep
from 1.5 to 2.0, linear interpolation above 2.0 and clamp at the endpoints.

```text
pop_strength    1.50   1.75   2.00   2.50   3.00   3.50
weight          0.00   0.50   1.00   1.30   1.65   2.00
extra = saturate(weight - 1)
```

Zero weight bypasses the correction grid. The harness and Dump 3D record
the enabled estimator flag even at zero weight. Invalid domains and nonfinite
samples contribute no relief. The diagnostic coordinate remains unchanged.
Use the following maximum absolute correction per eye in analysis-region U.
Linearly interpolate by weight between the knots above 1. Below 1 multiply
the reference cap and correction by the same support fade exactly once.

```text
weight     0      1       1.30     1.65     2
cap        0      0.001   0.0012   0.0015   0.002
```

Keep the border and sampling grid tied to `r = max(1, round(shorter_content_side / 20))`.
For curvature use one shorter chord pair per axis so the outer samples are more
likely to stay on the same limb. With `c = max(1, round(0.70r))`, measure the
signed differences `inner` and `outer` from the center to the average of opposite
samples at `c` and `2c` cells in canonical depth units. To avoid reversing narrow peaks, use
`sign(outer) * max(0, abs(outer) - 2 * abs(inner))`. Weight by
`smoothstep(0, 0.00001, inner * outer)` and depth continuity on that axis. For continuity checks multiply canonical
depth differences by `clamp(mapping_gain / 0.015, 0.5, 1)`. This allows up to
twice the canonical range when a given depth step maps to less parallax.
Fade out over maximum scaled changes from 0.10 to `lerp(0.24, 0.20, extra)` on the axis.
Let `s = clamp(mapping_gain / 0.015, 0.5, 1)`. Before filtering, bound the sum
of the two axial contributions to ±`0.04 / (1 + saturate((s - 0.80) / 0.075))` so a strong response
cannot dominate neighboring cells. Planes have zero correction. Depth alone cannot identify every occlusion.

For each 16 × 16 group, sample the signed correction on a 42 × 42 grid anchored
to the content origin. The pitch is `max(4, round(r / 11))` cells. Allow 18 samples
before the grid cell containing the group origin. Fade in the correction with center
confidence and a border smoothstep from `2r` to `3r`. Treat excluded samples as zero.
Filter horizontally and vertically with weights `max(0, 1 - (distance / width)^2)^2`.
Interpolate by `extra` between `1.125c` clamped to [1, 14] pitches and `1.40c`
clamped to [1, 19] pitches. The grid stays fixed and all nonzero taps remain in
the group halo. In each pass fade out contributions with scaled depth differences
from 0.05 to 0.16. Filter valid sample coverage alongside the signed correction
with the same weights. Divide both sums by the spatial weight sum before depth
rejection so missing or incompatible neighbors reduce support. Leave the original
scene depth unchanged.

At the destination let `bend` be 2.47 times the filtered signal. Measure tilt
using the difference between opposite samples at `max(1, round(0.60c))`
cells along each axis. Multiply the Euclidean length of those two differences
in canonical units by `s`. Nonfinite differences give zero
correction. The remaining headroom is `1 - smoothstep(0, 0.126, tilt)`.
This attenuates relief where the surface already has a strong disparity gradient.
Compute a detail
term at one cell and at `max(1, floor(r / 5))` cells. Subtract the four axial
neighbors' mean from center depth and fade the difference out over peak unscaled
local changes from 0.03 to 0.10. Interpolate the detail terms by `min(extra, 0.75)`.
Apply damping of `lerp(0.65, 1.36, extra)` to the interpolated detail, fading it
in over absolute bend from 0 to `lerp(0.0005, 0.00005, extra)`.
Subtract this damped detail from `(1 + extra) * bend * headroom`. Multiply by mapping gain
and `lerp(0.5, 1, smoothstep(-0.65, -0.20, coordinate))` using the unshifted camera
coordinate to reduce distant surface noise. Then
clamp to the Pop-dependent cap and fade by `min(1, weight)`. Multiply by the
border fade and `smoothstep(lerp(0.85, 0.75, extra), 1, filtered_coverage)`.

Add to the linear request before the display bound, vertical envelopes and horizontal
limiters. Only the candidate is locally gated. Limiting can propagate a change beyond
the locally supported area.

#### High-Pop gradient redistribution

With Volume enabled and weight above 1, map the full field into the vertical
scratch texture. Write the linear request, canonical coordinate, support and tilt
headroom into a transient RGBA32F guide at u3. A second compute pass reads both
textures before vertical conditioning and writes the actual candidate for limiters
and dumps. It inherits the map's GPU inference or remap gate. No new model work
is submitted. A skipped map must also skip this pass. The compact limiter path
remains available after a full-field map.

The relief pass uses a single chord radius of `max(1, round(42 * min(w,h) / 868))`
with axial and diagonal pairs. For each pair compute bend as center minus the
mean of the two neighbors, and tilt as half their absolute difference. Subtract
tilt from 0.092 times the chord radius in source U, flooring the budget at zero.
Increase the magnitude of bend by at most four times its magnitude within that
budget, or remove excess magnitude. Weight both contributions by the minimum
neighbor support multiplied by four and saturated, fading to zero for maximum
absolute center differences from 0.0015 to 0.0032. Average the four directions.
Scale lift by 1.24 and the original tilt headroom and subtract signed excess.
Tune 14 gives broad bends more room where the camera compresses the subject.
A gentler gain keeps very small bends from saturating that allowance.
For unshifted canonical depth `z`, clamp this signed request symmetrically to

```text
shoulder = smoothstep(-0.24, -0.14, z)
fade     = 1 - smoothstep(-0.125, 0, z)
cap      = 0.00040 + 0.00025 * smoothstep(-0.18, 0.22, z)
         + 0.00022 * smoothstep(0.48, 0.80, z)
         + (0.000335 + 0.000050 * shoulder) * fade
```

Adapt the goal locally using the same four sample pairs. For each pair divide
the larger absolute center difference by the chord radius in source U, clamp
to 0.25 and average the four results into `slope`. Use a reference goal with
lift gain 16 and the same signed excess, clamped to the original budget
`0.00040 + 0.00030 * smoothstep(-0.18, 0.22, z) + 0.00022 * smoothstep(0.48, 0.80, z)`.
Interpolate from that reference to the gentler goal by
`(1 - smoothstep(0.08, 0.14, slope)) * (1 - 0.90 * foreground)`, with
`foreground = smoothstep(0, 0.48, z) * (1 - smoothstep(0.75, 1.20, z))`.
This keeps more of the existing relief in the near field. A constant surface
has zero bend on both paths. The weights add no temporal state or model input.

Apply surface support and `smoothstep(-0.92, -0.38, z)` after blending. This
extends redistribution through the middle of the scene while tapering the
far field. The per-eye limit still applies to the total correction.

Use a four-cell grid and four iterations of local slope projection. The target
slope budget is the larger of `0.025 * 4 / w` and 25% of the initial slope
length. The dual step is 0.124 with extrapolation `j / (3+j)` starting at j=0.
Suppress slope transfer across discontinuities from 0.0016 to 0.0032. A 32-cell
radial filter uses `smoothstep(0, 1, 1 - squared_distance / 32²)`. Add 0.53
times the neighboring initial candidate minus the destination candidate to
each projected correction in the same loop. Fade their sum out over absolute
candidate differences from 0.0007 to 0.002 and normalize by the full spatial
weight sum. This reduces steep gradients without another dispatch. The twelve
grid nodes of halo cover all four iterations and the eight-node filter radius.

Multiply this correction by 1.62. Add 0.76 times the axial mean minus center
using a 60/40 blend at four cells and one cell, clamped to ±0.00008, fading
out over absolute detail from 0.0002 to 0.0005 and gated by the same depth
smoothstep. Apply original support and `extra² * (2 - extra)`
to the added term. The response retains a nonzero slope approaching maximum
Pop. It begins above Pop 2 and reaches full strength at
Pop 3.5. Use the supported Pop-dependent cap in the projection, then reapply it
around the linear request before the display bound and both limiters.

## Cliff conditioning

A large depth cliff cannot be inverted safely as a single-valued backward warp without either
compressing foreground disparity, deforming visible background, or synthesizing missing pixels.
Sunshine 3D does not synthesize hidden background. It uses a bounded compromise:

1. Compute conservative vertical upper and lower Lipschitz envelopes with a maximum shear of
   `2 / depth content width` per adjacent row.
2. Combine them as `0.75 * upper + 0.25 * lower`.
3. Compute the least horizontal majorant with a maximum slope of
   `0.5 / depth content width` per adjacent column.

The horizontal majorant guarantees a unique contractive inverse and preserves lateral foreground
continuity. The vertical share limits crown bending without fully flattening the foreground. The
trade-off remains visible on severe hair, glass-rim, and small near-object crowns: a large raw cliff
becomes a wider safe ramp, which can bend real source samples differently in the two eyes.

The production limiters use signed Q30 arithmetic. Each group owns eight adjacent columns
(vertical) or rows (horizontal), and each line is split into eight chunks. Neighboring threads
therefore read and write neighboring texels. Upper inputs round outward, lower inputs round
downward, and the slope step uses integer division, so chunk composition is associative and
cannot create a float-only discontinuity at a chunk boundary. The forward sweep forms both chunk
ends. The vertical limiter stores its local forward envelope as float and reads it back during
the backward sweep. The horizontal limiter stores exact Q30 checkpoints for 16-cell blocks in
group-shared memory. In reverse block order, each lane reconstructs the block's forward values
in its own scratch space and continues the backward recurrence across blocks. It combines the
local values and incoming carries in Q30 and writes the completed texel once. Q30-to-float
conversion is monotonic, so the order of conversion and max/min preserves the same bits. Every
Q30 input lies within the container and the decay saturates at twice that limit, so a saturated
carry never wins. The result is bit-identical to the serial Q30 recurrence. When the chunked
limiters were introduced, the schema 78 A/B produced byte-identical depth and field artifacts
on all 19 core clips. The two passes went from 0.125-0.136 ms to 0.076-0.080 ms (p50, five clips,
idle RTX 5080). Lines of 32 cells or fewer retain the serial float recurrence. Schema 52 permits the
limiter field to differ by up to `2e-7` from the former bitwise serial recurrence while the
container, majorant/minorant ordering, and spatial bounds remain fail-closed requirements.

A previously tested post-warp collar blur was removed because it introduced a translucent halo at
a hand boundary. More inverse iterations do not solve the crown trade-off; they only solve the
already selected field more precisely. Any replacement must be qualified on hair, shoulders,
transparent rims, thin structures, and ordinary non-edge content rather than one witness frame.

### Eye-specific horizontal limiter

The horizontal majorant above uses one slope for both eyes. At a foreground edge the geometry is
not symmetric: in each eye the object moves over the background on one side (those pixels should
disappear) and away from it on the other (that background is stretched over the uncovered region).
A second pass, `depth_coordinate_v2_eye_limit_cs.hlsl`, therefore builds one horizontal field per
eye from the same vertical share and the same (possibly GPU-gated) dispatch:

- on the covered side the slope is `host_sbs_eye_field::covered_side_slope` (0.9);
- on the uncovered side the slope is the production slope above.

Before either ramp starts, the foreground value is carried unchanged over
`host_sbs_eye_field::covered_extension_cells` and `uncovered_extension_cells` field cells (4 each).
A depth edge from a monocular model usually lies a few cells inside the object it belongs to, most
of all at tips and soft fringes. A ramp that starts there lies on the object's own pixels: the eye
in which that side is covered squeezes them and the other eye stretches them, so a tip is drawn
rounded in one eye and smeared in the other, and a soft hair fringe is cut to a hard line. With the
extension the object is drawn rigid and the ramp lies on the background beside it. The price is a
rim of background that many cells wide that moves with the object. The extension is horizontal
only; it does not change the vertical envelopes or the crown trade-off above.

Both slopes are below one, so each eye map stays contractive and has a unique inverse. The
renderer's 11 fixed-point steps shrink the remaining error by the local slope each step, so they
are exact at the production slope (`0.5^11` = 0.05% left) but not where the whole path lies on a
covered-side ramp (`0.9^11` = 31% left). With model depth that is rare, because its edges are
soft: on unseen frames at the production field width 0.009% of pixels end more than half a pixel
from the exact inverse, the worst by 2.8 px, and the covered sliver is compressed 2.7x where the
exact inverse compresses 2.8x. A hard depth cliff, as exact game depth has, would leave up to about
a third of its parallax unresolved in that sliver; a covered-side slope of 0.7 converges
(`0.7^11` = 2%) and measured the same on the real pipeline (tip deformation 0.050 against 0.051,
colour error at thin objects 8.39 against 8.37). A max-plus dilation along rows preserves the
vertical shear bound of its input, and so does a horizontal window maximum.

The pass runs one thread per chunk of a row (32 chunks, eight rows per group). A thread sweeps its
chunk in both directions as if it stood alone and writes every texel once: the forward sweep only
keeps a checkpoint per 16-cell block, and the backward sweep rebuilds each block's forward values
from its checkpoint before writing. The group then resolves the envelope that crosses each chunk
border, and a thread raises its cells to the envelope entering from its neighbours until that
envelope is no higher than the input, after which it can never win again. The result equals one
serial scan per row up to the rounding of the border decay; on the clips compared the eye source
maps are byte-identical to the serial pass. On a 1540x868 field the limiter stage as a whole
(`depth_parallax_limits_gpu`, production limiters 0.07 ms) takes 0.10 ms; the serial version first
committed took 0.67 ms, which a live session's diagnostics showed (2026-11-21, RTX 5080).

The Base field, its statistics, dumps and every other consumer are unchanged; a Dump 3D package
therefore still records Base, not the eye field. The eye field is one `R32_FLOAT` texture of twice
the field height (left-eye rows, then right-eye rows), attached to the Base view as private data
(`src/host_sbs/eye_field.h`) and bound at pixel slot `t15` by `record_host_sbs_v2_draw`. The
reprojection shaders, full-frame and window-region, sample it whenever it is bound and query only
its own size, so the ordinary route still issues no dimension query on Base. The pass is recorded
by `host_sbs_v2_gpu::record_eye_limit` directly after `record_base_geometry`. Its shader is outside
the authenticated producer closure: if it cannot be created, Base is the only field and rendering
is exactly as before.

Text groups update a separate stacked eye grid for this draw. The same t15 slot
carries the result through the ordinary renderer and its diagnostic shaders. Its
row view at t13 selects between native rows and the original companion at t14
(or Base when the producer did not attach a companion). The matte, colour band and
identity are compute inputs only.
The Game 3D add-on has the same limiter in its own shader
([Game 3D](reshade-sbs.md)), with a one-texel extension on the covered side only: its depth edges
come from the game and lie on the silhouette.

Evidence (model `bt6`, 2026-11-21): with the eye field absent the eye source maps are bit-identical
to the previous binary; with it, `run_eval.py` is `screen_neutral` in the core and extended suites
with no conformance failures, and the rendered eye images on the six ground-truth clips are about
2% closer to the geometrically correct views at thin objects. With exact depth the same change
removes 13-24% of that error in the Python replica, so its value grows with depth quality. It has
not been checked in a headset.

Evidence for the extension (2026-11-21, six ground-truth clips of the extended suite, real estimator
and shaders, research model `bt7`). Deformation is the mean of `|d x_src / d x - 1|` over the
pixels of an object in both eye source maps: 0 means the object is drawn rigid.

| Extension, both sides | Thin-object tips | Thin-object shafts | 6 px inside silhouettes | 6 px of background outside | Colour error at thin objects |
| --- | --- | --- | --- | --- | --- |
| 1 covered, 0 uncovered (before) | 0.097 | 0.068 | 0.080 | 0.149 | 8.24 |
| 2 | 0.070 | 0.035 | 0.064 | 0.160 | 8.26 |
| 3 | 0.058 | 0.024 | 0.056 | 0.164 | 8.28 |
| 4 (chosen) | 0.051 | 0.018 | 0.050 | 0.164 | 8.34 |
| 6 | 0.046 | 0.015 | 0.043 | 0.157 | 8.50 |
| 8 | 0.043 | 0.014 | 0.039 | 0.145 | 8.67 |

Colour error is in 8-bit levels against the geometrically correct eye views; it rises because the
rim of background is drawn at the object's parallax. With the former setting the eye source maps
are bit-identical to the previous shader. On two film clips of that suite the squeezed tip of a
pointed object and the hard cut of a hair fringe are visibly reduced at 4 cells and further at 8.
Colour-gated variants that stop the extension at the object's own colour edge had no effect in the
replica: thin objects are too small and too textured for colour to guide it. With the production
model, the limiter with this extension and the per-eye band is `screen_neutral` in the core and
extended suites against the binary with the symmetric limiter, with no conformance failures. Not
checked in a headset.

## Authenticated resolution fitting

For full-source frames the native bounds, 14-pixel patch fit and aspect cap select a calibrated
DAV2 output grid. The estimator checks the actual source texture against the raster budget and
supported grid list before switching profiles or submitting work. The public model
width and height are exactly twice the calibrated dimensions. The existing landscape and portrait
profile indices remain stable. Profile 24 adds a 434×434 calibrated grid and 868×868 public
field for square content. This is a model profile, independent of the client display mode list.

For a proven Chromium video or foreground-client rectangle smaller than the capture,
`plan_host_sbs_v2_adaptive_video_region` first validates the capture. It then uses **the measured
rectangle's width and height** to evaluate every authenticated grid. On each grid the centered
integer contain fit preserves the entire picture. The short fitted dimension is rounded down
with a one-cell minimum. Odd padding leaves the extra pixel on the trailing edge. Compare
content area divided by grid area using exact integer cross products. Equal scores favor the
capture's grid and then the first profile in calibration order. Double the chosen content
coordinates once. The rectangle's desktop offset only affects source sampling and presentation.

For example, a 1007×1793 portrait video on a 3840×2160 desktop occupies 864×1540 of an
868×1540 input. It previously occupied 486×868 of a 1540×868 input. The two-column margins
on each side repeat the adjacent image pixels. Model inference sees these repetitions, while
analysis statistics exclude them. Bars already inside the measured source remain source pixels.
There is no color-based cropping. An exact full capture retains full-frame behavior.

The nonblocking admission gate drains any previous joined root and its pending publication on
their original grid. A call returning that completion defers the new profile. Before the next
inference, invalidate the old publication, captured graph and analysis history. One registered
input/output pair per estimator accommodates the largest supported profile. Logical views,
diagnostic copies, tile layout and field textures use the selected extents. A changed domain
requires fresh inference. A pure window translation may retain position-independent history.
Rendering continues to scale horizontal parallax by the physical region width over source width.

## Focus on remote SDR and HDR streams

The Focus button toggles person matting for Host AI and host-depth Game 3D.
Sessions start disabled. A change wakes the encoder and invalidates the previous
packed picture. The host advertises Focus v1 (0x01000000), HDR v1 (0x00800000)
and status v2 (0x00400000) when it finds the local plan. The active converter
reports actual availability after engine and shader setup.

The encrypted reliable 0x300F command accepts legacy (1, enabled, 0, 0) or
(version 2, action, nonzero uint16 sequence). Action 0 disables, 1 enables
and 2 subscribes without changing the request. The host sends 0x3010 only to
v2 subscribers on changes. Its nine bytes contain version 2, one status byte,
the latest uint16 sequence, uint32 applied presentation generation and SBS mode.
Multibyte fields use little endian. Status 0 means unavailable, 1 off, 2 drawn
and 3 pending. An exported stereo pair cannot apply Focus. A matching successful
draw selects the client tile. The host snapshots the effective request once per
submission so a failed background pass also stops subsequent inference.

RVM ResNet50 receives the same source region as DAV2. Its input uses display-referred RGB
and a 640-pixel long edge. Round the short side to the nearest pixel. For aspect ratios
wider or taller than 4 to 1, repeat the final row or column out to the 160-pixel engine
minimum and exclude padding at presentation. Keep independent recurrent states per
estimator, clear them on reactivation and analysis-domain changes, and never enqueue
a second root while the preceding one is busy. With Focus active, RVM runs even when the conditional
DAV2 graph reuses the previous depth, except on an authenticated pad edit of
the exact retained picture. That exception requires the current completed color
publication, identical capture and content timestamps, the same nonzero DDup
endpoint and history, identical region (including origin), transfer and route,
and live joined RVM outputs. Retain both the published coefficients and recurrent
state without another enqueue or copy. A new capture, even a near match or
an ROI with no damage, cannot claim that exception.
After mapping, the parent records an input
event before launching DAV2. An estimator-private nonblocking CUDA stream waits
on that event and runs RVM on independent operands. The parent waits on RVM
completion before unmapping, even on a failed enqueue. Only the joined root
authorizes publication or further admission. An unproven join requires quarantine.
Without stream-event support the estimator runs RVM serially on the parent.
A completed observation copies only the active extent of the eight coefficient
planes into a D3D buffer separate from CUDA's next write.
The first two are alpha slope and offset, followed by three RGB slopes and three
RGB offsets. The engine also exchanges a 16x16 RGB thumbnail. The mean absolute
difference after subtracting each channel's mean change gates all four recurrent
states. A score of 0.15 or higher clears the previous state before the current
frame is processed. This detects strong cuts and may miss similar-looking edits.

For each eye, the existing backward warp supplies the source UV. Outside the video
rectangle the picture is opaque black. Inside, bilinearly sample the two learned
coefficient planes and evaluate the RVM alpha transform at native source detail.
Alpha is clamp(slope times mean display-referred RGB plus intercept, 0, 1).
For partial coverage, evaluate the RGB residual at the same source UV, add it
to the display-referred guide and clamp to the model range. Apply only the
correction in the source colour space, reversing the guide's scale in scRGB.
Fade the correction to zero with smoothstep from 0.95 to 1 coverage. Blend the
result over a blurred version of the same scene. Retain opaque foreground exactly.
For embedded subtitles, both Focus passes use the native text matte with the same
observation, source rectangle and current RGB checks as the stereo text planes.
If a linear sample includes a protected texel, exclude that sample from the blur
and preserve the original colour at the eye's warped UV, including HDR highlights.
Unmarked pixels on the same row still receive the ordinary Focus treatment.
For a separated text game, restore the matched ink plane after compositing.
Both eyes sample a single FP16 background prepared at the fitted RVM dimensions.
The background pass samples only the video rectangle, weights linear RGB by the square
of the uncovered fraction and runs a separable Gaussian (sigma 4 cells, radius 8).
Carry the accumulated weight through both passes and bilinear upsampling. Divide by
that weight before compositing to avoid dark halos. Where the filter finds no usable
background, retain the original colour. SDR returns to sRGB after filtering. HDR keeps
the original scRGB range. The opaque output uses the ordinary SDR or HDR encoder path.
There is no key colour, alpha stream, background selection or client-side compositing.
A pre-rendered game stereo pair bypasses depth. Missing models or invalid geometry
fall back to ordinary presentation. This is a visual effect and does not guarantee privacy.

Dump 3D keeps the matched Focus inference and draw. The packed preview includes
the same blur and any final game ink overlay. The optional second render target
records the embedded text decision at the warped UV. With diagnostics enabled,
the host samples the first Focus draw, changes of text eligibility and every
900 Focus draws. A single nonblocking readback of ten counters feeds the
`Focus subtitles` log. A pending readback cannot queue another. A manual dump
also collects the [per-eye evidence](../tools/sbsbench/DUMP_FORMAT.md#focus-subtitle-diagnostics)
when periodic diagnostics are off.

### Building the local Focus engine

Use the original [RVM ResNet50 FP32 ONNX release](https://github.com/PeterL1n/RobustVideoMatting/releases/tag/v1.0.0)
and the local TensorRT version used by the host. With trtexec on PATH and onnx and
onnxruntime installed, run the following from the checkout using the evaluation interpreter.

```powershell
& $SbsbenchPython tools/build_focus_rvm.py <path-to-rvm_resnet50_fp32.onnx> cmake-build-relwithdebinfo/assets
```

The exporter checks the upstream file hash, splits the trained refinement at its final
upsampling operations, builds and smoke-tests a temporary plan, then replaces
focus_rvm_v2.engine and its binary .sha256 checksum in the assets directory.
The host verifies the checksum, binding names and roles, data types and formats.
After each shape change it checks every output size against its own allocation.
Rebuild this local plan after changing GPU or TensorRT. No weights or GPU-specific plan
are checked into source control.

For an opt-in replay, set APOLLO_FOCUS_BGRA to a raw file of 24 consecutive 1920x1080
BGRA frames. Run test_sunshine with the GoogleTest filter
`TensorRtFocusGpuTest.*:LiveHostSbsPacingGpuTest.FocusReplayToHevcAt90Hz`.
The first test fences the joined estimator. The second measures first encoded HEVC packet
per unique input timestamp and can write the elementary stream to APOLLO_FOCUS_HEVC.
The opt-in 90 Hz replay checks 180 unique outputs, actual draw state and p95
latency below two periods. The joined estimator must finish within a period at
p95. Set APOLLO_FOCUS_PERF_JSON to an output path to collect stage measurements
during the enabled phase. Use focus_joined_gpu for the combined inference
interval, measured from before the input event through the join. The individual
focus_rvm_gpu and depth_conditional_transaction samples overlap and include
contention. Adding them double counts time. The subsequent focus_blur_gpu
sample covers the background filter.

For standalone layer timing with TensorRT 11, run the command below from the
checkout with a fresh output directory. Optionally append --nsys and the path to
the Nsight Systems CLI for a CUDA and NVTX trace. The tool reports graph and
ordinary enqueue timings separately. Instrumented layer timings can include
profiler overhead. Compare actual source-to-packet measurements in the replay.

```powershell
& $SbsbenchPython tools/profile_focus_rvm.py cmake-build-relwithdebinfo/assets/focus_rvm_v2.engine cmake-build-relwithdebinfo/focus-profile
```

For the HEVC test, APOLLO_FOCUS_4K_BGRA selects 24 frames of 3840×2160 BGRA and
7680×2160 stereo output instead. APOLLO_FOCUS_4K_SCRGB selects 24 raw 3840×2160
RGBA16F linear scRGB frames for HDR Main 10 output and takes precedence over BGRA.
These replays exclude network transmission and headset presentation.

## Inverse warp and source sampling

Each eye solves the same final signed parallax field with opposite signs using at most 11
fixed-point iterations. After computing an iteration, the renderer assigns that next coordinate
and exits only when its IEEE-754 bits exactly equal the preceding coordinate; `+0.0` and `-0.0`
therefore remain distinct. A nonsettled sample always reaches the same hard 11-iteration cap as the
reference solve. The horizontal slope bound keeps the mapping contractive and gives one unique
source coordinate. The renderer then takes one linear-filtered sample from the original source
texture.

There is no forward owner, multi-root visibility choice, inpaint pass, or synthetic internal fill.
Only samples outside the finite source rectangle clamp to its nearest edge; the diagnostic mask
reports that source-boundary condition rather than internal disocclusion.

An ROI final-parallax texture remains local to the selected window-region analysis rectangle. Its
integer tensor-content rectangle maps back to the complete uncropped source ROI. Before
the full-source inverse, the renderer converts that field to source-U units by multiplying it by
`ROI_width / source_width`. With partial compensation, an unsaturated half-width video has
about 71% of the full-width displacement for the same coordinate, up from 50% before
compensation, subject to spatial conditioning. The renderer applies no further boost. Outside the rectangle, the renderer
continues the signed boundary value only through the minimum collar permitted by the horizontal and
vertical slope limits, then reaches exact zero parallax. The surrounding desktop beyond that collar
therefore stays on the screen plane, while the inverse remains continuous and contractive. Color is
always sampled from the original full captured frame; the crop is never stretched back over it.

Renderer geometry is mode-scoped after common state, mode, and reserved-word authentication. The
full-source path ignores dormant ROI floats and tensor-content words and does not query the depth
texture dimensions. An active ROI must first have a finite normalized source rectangle; only then
does the renderer query the depth extent and validate the integer tensor-content rectangle. Any
invalid active geometry renders current color through flat identity.

## Frame attribution and failure behavior

Color, raw depth, camera state, and parallax are bound to an exact completed source-frame identity.
An unusable current field renders the current color flat. It may retain the small adaptive camera so a
later usable frame resumes the same coordinate, but outside the exact DDup proof below it never
pairs old per-pixel geometry with new color. Only an analysis-domain reset clears the adaptive
geometry controller.

The depth estimator records one accepted inference with its input domain, transaction identity and
work disposition. Completion consumes that record after ordered postprocess and publication.
The completed input metadata supports private diagnostics and the next subtitle-context check.
Stream-wide CUDA failure tracking still covers work that may report an error after completion.

Ordinary local and remote Host SBS use the encoder's shared view of the exact committed capture
image for matched preprocessing and rendering. The current capture key covers reads issued in that
conversion. An accepted root that is still pending at return retains its capture image, keeping that
pool slot unavailable for reuse. At most one image persists this way. The local pool allocates up
to four images on demand. It can hold the pending image, the latest retained input, a pointer-only
snapshot, and the replacement picture that arrives in the same pacing interval. The converter releases a
completed image at the end of its conversion after recording any matched draw and dump reads.
Local presentation and remote capture both prefer the most recently checked-out free backing.
Remote capture keeps a twelve-slot pool. While frames arrive it checks about once per second and
trims unborrowed backing idle for at least three seconds.
Completed lineage retains the authenticated observation, and the packed presentation cache retains
its rendered pixels independently of the capture image. Converter test fixtures whose synthetic
scheduling context has no stable shared image owner use a private matched copy.

The optional child of the conditional root is the [text mask](#text-mask) network
(`optional_text_mask` in the code; its marker in the record spells `OOCR`). An abstention
(`abstention`) is a completed root whose mask network did not run; its observation has no usable
mask. No text is recognised.

Desktop Duplication has one explicit current-color reuse exception with two conservative
proofs. For full-source V2, when its non-null desktop-content timestamp is unchanged, the source
format/extent/transfer and complete live authority epoch still match, and an authenticated
full-source completion for that content is cached, the host may skip a duplicate DAV2/text mask
submission and warp the current capture color through that cached field. This exact-current DDup
reuse keeps cursor-only presentations live and must warp the current composited color rather than
repeat an old packed SBS texture. The separate presentation-only fallback below applies only when
no matched completion is available before the bounded poll deadline; it never substitutes for this
exact-current proof. The full-source proof intentionally makes cursor-only DDup presentations
content-clocked rather than bit-exact with the prior behavior, which included the composited cursor
in model input.

For an already-authorized window-region ROI, DDup damage metadata supplies the second proof.
Capture collects this metadata while a converter that can use it owns a demand on that display.
Once capture observes zero demand, it discards its history. The first committed desktop surface
after collection resumes starts a new sequence. Later committed surfaces carry the dirty and move
metadata returned for their acquisition. Starting at the exact sequence of a successful
ROI enqueue, every later distinct sequence must be contiguous and completely observed. Repeated
delivery of the same immutable sequence, including a retained image or cursor-only presentation,
is idempotent. `AccumulatedFrames > 1` is not itself a gap because DDup coalesces the corresponding
updates into that acquisition's metadata. A half-open dirty rectangle intersecting the exact ROI,
or either the reconstructed source or destination of a move rectangle intersecting it, makes the
proof dirty. Changes and moves wholly outside the ROI are irrelevant because that crop is already
the complete authenticated analysis domain; damage never creates, chooses, resizes, or translates
an ROI. A separate rolling proof anchor advances only after a completely observed clean interval.
It moves neither the completed-color identity nor the real depth/subtitle owner.
This retains one bounded anchor even when unrelated desktop updates outlive the damage-history
ring. Each unchecked interval must still fit in retained history: an evicted range, missing metadata,
regressed token, capture-epoch change, or dirty interval invalidates the proof until a new
authenticated completion establishes source continuity.
Repeated delivery of the same proven immutable sequence is idempotent.

Damage-guided reuse additionally requires the exact cached route placement, analysis generation,
source signature and transfer domain, and complete foreground/browser authority epochs to match the
current observation. Position equality is required even when a translation would retain the same
analysis history. A missing or out-of-order sequence, capture-epoch change, incomplete or malformed
metadata, protected-content masking, WGC, dirty or move intersection, authority/placement/source/
transfer mismatch, armed dump, reprocess transition, terminal producer failure, or incomplete V2
authentication fails open to the ordinary matched submission path. A matched accepted root can
establish source continuity once its completed publication authenticates. Only a real inference
advances the comparison owner; a busy or rejected admission attempt does not clear dirty or unknown
history.

Neither exact proof expires because time passes or more unchanged deliveries arrive. Once a
completed publication establishes authenticated lineage, a continuously proven unchanged input
requires no periodic model refresh. Source, transfer, route, placement, authority, dump/reprocess, and producer
checks still apply on every delivery; the rolling ROI proof is discarded with its owning lineage
or matched slot on those transitions. A reuse may poll the one matching pending inference or render an
authenticated cached field against the current captured color, but it does not create a new depth
observation, relabel the geometry completion, or advance normalization or camera
state. Any pending completion advances those states at most once under its original exact-frame
identity. A failed proof returns to the ordinary matched-frame admission gate. A newly accepted
frame can use the bounded same-frame completion query below. Each reused delivery warps current
composited color. The separate changing-source presentation fallback has a `250 ms` limit.

If A was analyzed, changed color B reused A, and the source then stays at B, the current publication
still names A as the depth owner, while its text observation is B's own. Exact continuity from B
can retain that depth and that observation indefinitely. It does not claim that B was inferred, promote B into comparison history, or
schedule a final refresh merely because capture becomes idle. A later changed candidate C still
compares against A. Pending or missing receipt proof cannot authorize new cache lineage; normal
completion and admission keep their existing conservative behavior without extra waits or a
receipt-driven conversion demand. Local AR and remote Host SBS use this same display path.

This metadata proof does not compare model pixels. If an application presents identical pixels as
fresh dirty content, the authorized GPU near-identical route can still compare against the last
real inference under its unchanged similarity and authority checks, whether or not text mask work
is eligible. WGC supplies no DDup candidate
authority. There is no separate exact-RGB model-output memoization branch
in the host conditional graph. Visually paused content with capture noise or pixel changes is also
outside the exact unchanged proof.

Exact DDup cache reuse submits no new root and creates no depth or subtitle observation: it keeps
both. Other
authority-valid changed DDup frames with complete retained damage history and an authenticated
completed publication may reach the GPU-owned detector whether or not current text mask work is
eligible. Text never forces a depth inference: an eligible frame carries its text mask work on the
GPU-undecided root. The host does not classify motion by size,
shape, elapsed time or hold count. Device history compares each candidate against the last actual
infer owner. Reuse never promotes a candidate into that history, so small pairwise changes cannot
hide cumulative change. Missing, regressed or mismatched ownership forces inference.

### GPU-owned near-identical transaction

Request policy schema `7` lets the near-identical detector decide depth reuse
for GPU-undecided requests. The text of a frame is observed on every valid root that asks for it,
whether its depth is inferred or kept. The host first
makes a three-way disposition using CPU-resident metadata only. An exact DDup
content-clock or ROI-damage proof may use the authenticated completed cache. A frame that must be
observed, or that lacks complete candidate authority, submits an authenticated force-infer
request. An eligible text mask whose graph has yet to be captured needs a forced root for
bootstrap. Once captured, the mask can run on the same GPU-undecided root as the depth
decision. A changed mapped signature drops that candidate and forces a fresh capture on
the next submission. Completed-publication receipts supply
ownership metadata; the CPU never reads depth-health, model-input, appearance, depth or text mask tensor
values to classify the current frame. After private per-signature warmup and graph capture, every actual DAV2 submission uses
the same conditional wrapper; the bootstrap output is never published and there is no raw DAV2
runtime path.

A GPU-undecided candidate requires an authenticated completed V2 publication and its validated
depth owner. All candidates use the same host path: matching source signature, transfer domain,
input region, root/region generations and browser epoch; complete retained DDup history and strictly
ordered endpoint tokens (or the identical paused endpoint for a pad edit),
no pending depth work and no native interactive move/size. The completed
color publication supplies the continuity endpoint, while the next GPU request names the actual
depth owner from its receipt. These identities can differ after reuse. Admission checks DDup
history continuity without inspecting rectangle geometry. Exact ROI reuse checks whether any
retained damage rectangle overlaps the ROI after validating the whole interval.

Host AI and Game 3D text games share this admission rule for Pop, Closer and Volume.
An edit permits a raw-depth comparison but requires fresh geometry and output. A Focus
transition or pending retry still forces a refresh. The game supplies its text and any
separated layers afresh even on depth reuse. A DDup endpoint alone cannot authorize
retaining the matte of an independently supplied game scene.
Observation ordering must not regress. Damage in the bottom text-mask crop is not admission authority: neither a
clean nor dirty crop changes the host-owned text mask eligibility rule, and either may enter the
GPU-undecided path, with or without eligible current text mask work. Missing, late, stale or invalid completion
proof rejects reuse and returns to the ordinary force-infer path without waiting for a receipt.

If readback explicitly rejects the still-current GPU-undecided pad remap,
revoke its publication and schedule one forced observation using the saved
pre-edit gain. A newer pending root supersedes the repair. Never retry on
an old generation, delayed receipt, skipped readback or transport failure.
The forced replacement cannot recursively schedule another repair.
The optional `depth_pad_remap_gpu` interval covers the second indirect mapping
and limiter dispatches, including zero-group calls. Its work is already included
in the corresponding mapping and limiter totals.

Every submitted root selects one of two authenticated fused programs for one full-grid dispatch,
writing the same canonical NCHW tensor and one analysis-domain record. The direct `fused_domain_main`
program retains canonical source loads. The `fused_tiled_domain_main` program shares converted FP32 source
colours within each thread group for bounded area footprints. The producer maps full-grid and
letterboxed cells to source footprints, then uses one integration loop. Footprint weights use the
rounded endpoints, and footprint extent preserves the original multiply-add. The estimator
selects tiling when both axes shrink by more than 2:1 and the source footprint fits its
staging limit. Each pixel checks that its complete footprint lies inside the staged extent
before using shared loads. Pixels that reach outside the tile read the source directly. A CPU-known force, bootstrap, or
debug root binds an immutable mode that disables evidence. One lane per group overwrites its tile
record with zero and every lane exits before history reads or reduction. The force transaction ignores
those fail-open records. A GPU-undecided root binds the immutable enabled mode and compares only the
committed NCHW words after the thread-group device barrier. The comparison uses its own group's
source validity and the canonical contain-fit rectangle, so synthetic cells remain excluded
without waiting for another group's domain record. All roots bind
valid previous-history and tile resources. Initializing history at allocation makes bootstrap
state deterministic. Startup verifies both bytecode variants. Each estimator requires the direct
program, mode buffers, and mandatory resources. Either fused program handles padding and evidence
comparison in its single dispatch.

The fused pass compares the current NCHW tensor against the GPU-owned state-1 model-input history.
That history and its owner advance only on authenticated infer. The host names that actual owner
in the next request; it may predate the latest completed color publication. The GPU still checks the
analysis-domain tag and tensor dimensions, that the owner is no newer than the request baseline and
strictly precedes current, and that its source observation timestamp is nonzero and nonregressed.
Elapsed time and delivery count alone do not invalidate this owner. Each `16x16` thread group reduces its admitted, medium-change, strong-change, and
nonfinite counts in group-shared memory and writes one compact tile record; the comparison uses no
global atomics. One 64-thread resolve reduces the same tile records for the frame totals,
the local strong-change limit and the contrast test below. For each admitted texel it reconstructs the maximum
model-RGB delta directly from NCHW differences as
`abs(current - previous) * (0.229, 0.224, 0.225)`; the ImageNet means cancel.

The host derives the evidence allocation from that authenticated active grid as
`ceil(width/16) * ceil(height/16)` structured records of exactly 16 bytes. Checked ceil,
multiplication, and D3D11 `ByteWidth` conversion reject overflow before resource creation. The
square profile requires `55x55 = 3,025` records. Other examples include `97x55 = 5,335` and
`128x55 = 7,040`. Portrait transposes have the same counts. The largest current allocation
is `130x55 = 7,150` records or `114,400` bytes. The resolve shader queries the bound SRV dimensions and reads
tile records only when both count and stride exactly match the active grid. An undersized,
oversized, or wrong-stride view marks the proposal malformed and selects inference.

The GPU proposes reuse only when the owner, request, shape and admitted count authenticate, every
value is finite, and all of these inclusive limits hold:

- medium delta `>= 1/64` on at most `10%` of admitted texels
- strong delta `>= 0.20` on at most `2.5%` of admitted texels
- every tile with at least `64` admitted texels has a strong-change ratio of at most `75%`
- `4 * sum(max(S_i - 4, 0)) <= M + 64`, where `S_i` counts strong changes in a supported
  tile (at least `64` admitted texels) and `M` counts all medium changes across the frame,
  including strong ones and changes in unsupported slivers.

The last test catches a thin high-contrast change spread across several tiles. Such a change
can occupy little of the frame and little of any single tile. Discounting four strong changes
per supported tile limits sensitivity to scattered speckles. The remaining allowance is
16 changes plus a quarter of the medium count. This test uses only the existing color
evidence. A cursor or a glyph can also cross the limit and cause a fresh inference.

The detector deliberately has no text-band, localized subtitle-transition, or plane-state veto.
After graph bootstrap, mask eligibility leaves the detector's decision unchanged.
A GPU-undecided change that remains within the detector limits against the true inference
owner may retain the old depth indefinitely. There is no elapsed-time refresh
deadline. New subtitle state does not wait for an inference: every committed root that asks for
it, a reuse included, observes the frame's own text.

The request, proposal/receipt, and indirect arguments are carried in a private 256-byte raw GPU
transaction. Its first 32 bytes are the proposal/eventual receipt, the next 32 bytes are the
request, and twelve aligned 16-byte records hold the depth and optional-subtitle dispatch shapes.
Before comparison the CPU publishes an authenticated `RQST`, unique nonzero frame token, requested
optional-work flags, and zero proposal/argument records in one ordered D3D11 update. The resolve
writes its authenticated `PROP` tag last. A small CUDA setter validates the current `RQST` and
`PROP`, stages the resolved receipt with magic zero, and sets the depth handle plus the authenticated
work-mode-gated optional text-mask handle. One parent kernel depending on both conditional children
validates the staged fields and current request before publishing `CBRG` last. Invalid requests
remain uncommitted; a valid request with a malformed proposal still selects infer without text mask.
The tag establishes post-child execution ordering, not numeric model validity or CPU publication.
The text mask child is not tied to the depth branch: it runs with every authenticated proposal of
a request that asks for it, so a reuse leaves the DAV2 child dormant and still runs the text mask
child. D3D11 buffers marked `DRAWINDIRECT_ARGS` are not
CUDA-registerable on the production driver, so the registerable transaction has a same-sized
D3D-only indirect twin. Nothing reads the twin before CUDA: the mask network runs for a forced
root and for a GPU-undecided one alike, so the host knows its band preprocess runs and dispatches
it directly. After CUDA
unmap, one direct
one-thread detector finalizer validates the depth receipt, geometry constants and requested
subtitle proof together before authorizing any
infer postprocess shape. A committed reuse is an observation too, of the frame's text against the
depth that is kept. A valid inference or reuse whose mask network did not run still completes its
observation: the text identity pass then publishes that no mask is usable, and nothing is protected.
Malformed or unauthenticated conditional authority holds both depth and subtitle. It never writes force-infer depth shapes; those stages remain host-authored direct
dispatches. D3D then copies the finalized transaction once for all indirect consumers. From byte
64 the record holds twelve 16-byte argument records: `reduce`, `one`, `grid16`, an unused record
at byte 112, `columns`, `rows`, `reuse_grid16`, two reserved records at bytes 176..207, optional
one, subtitle-record, and observation-one. The reserved bytes 176..207 are zero: the finalizer
writes them as zero for every root, and the completion receipt refuses a record where they are
not. No pass is dispatched from optional one, subtitle-record or observation-one. The text
identity pass is dispatched directly and reads all three as proof words, together with `one`:
a zero observation-one publishes nothing new, optional one says the mask network's child ran, and
subtitle-record says the observation completed without it.
The
little-endian tags are `PROP = 0x504F5250`, `RQST = 0x54535152`, and `CBRG = 0x47524243`; the
decision uses XOR cookie `0xD1EC15A5` and the token halves use `0xA3756C91` and `0x5C8A936E`.
Tokens, work-flag cookies, reserved-zero words and tags must all match. With a valid request, a
missing, stale or malformed proposal fails the depth handle open to inference but cannot select the
optional text mask child. The host also carries the exact one-hot expected subtitle disposition and its
cookie in the postprocess constants. Malformed `PROP`/`RQST`/`CBRG`/`OOCR` evidence therefore cannot
authorize TensorRT output. Ordinary work publishes on a valid infer and on a valid reuse alike; without its optional
receipt it publishes that no mask is usable. Work `1` consumes text mask only with a valid `OOCR` marker;
work `2` requires the marker to remain zero. Suppression publishes no observation. A CPU-known force
root always has exact current Base, so with malformed receipt proof the observation still completes
and the text identity pass publishes that no mask is usable. Invalid GPU-undecided
authority holds depth and subtitle temporal and ownership state. When the evaluator retains
normalized-depth diagnostics, the retained-depth copy restores the previous field into the
rotated diagnostic target.

The detector accepts only the two postprocess requests the host issues: flag `1` for a
GPU-undecided root and flag `2` for force inference.

The conditional executable has one setter followed by two sibling conditional nodes and their
common receipt-commit kernel. The first conditional
contains the already-captured DAV2 TensorRT graph as its inference child; the second contains the
captured text mask TensorRT graph once the network is available. A forced root captures that graph
while it is missing, also when the root does not run the network: the stream's first root, which
pays for the DAV2 capture while the output is still flat, normally takes that work, so the first
root that arms the network only runs it. Such a root's request, work flags and records are those
of a root without the network. A root whose text is given and a Dump 3D root leave the capture to
the first armed root, which also captures again after a change of the mapped addresses. A valid reuse proposal leaves DAV2
dormant; a valid infer proposal selects DAV2. Either may select current-ready
text mask under the same authenticated request. The production root maps and releases its active
interop buffers together on the CUDA root stream. The depth and decision buffers are always in
that batch; an observation eligible for the text mask, and the forced root that only captures the network's
graph, add the text mask input and output buffers. A single
completion event follows the release and covers both children and all participating resources.
A force-infer request uses the same wrapper for every post-bootstrap DAV2 call.

After a text mask child has been captured and embedded, ineligible, abstention, and native-suppression
transactions retain that superset executable while leaving text mask interop unmapped and the optional
handle at zero. They do not destroy and reinstantiate the root merely because text mask is unarmed for
one frame. If the depth/decision signature changes while text mask is unmapped, replacement builds a
depth-only root and upgrades once on a later ordinary transaction whose mapped text mask signature has
been revalidated.
Permanent text mask loss deliberately downgrades to depth-only. Wrapper topology therefore follows
resource lifetime and authenticated pointer signatures, not the per-frame optional-work mode.

CUDA permits a D3D interop pointer to change on any map. A force-infer transaction may recapture
the affected source graph at that new signature. A GPU-undecided transaction may not bootstrap raw
TensorRT work: a changed DAV2 signature drops that candidate after normal unmap and requires the
next transaction to force inference while preserving the old wrapper until replacement is safe.
text mask signature repair is tracked independently. A changed text mask signature drops the current optional
candidate, permits only an authenticated abstention while the child is ineligible, and remains
pending across native USER32 subtitle suppression. It clears only when an ordinary force-infer
launch contains the recaptured text mask child, or text mask has been definitively disabled. Thus an
optional-mode transition cannot accidentally clear depth or text mask repair authority, and no address
change creates a raw-model fallback.

An inference receipt triggers the production depth postprocess. It computes frame statistics and the
raw-depth normalization histogram, updates `MinMaxEma` and depth health, advances model-input
history when valid, and runs the V2 state, mapping, limiter and Base-field passes.
Ordinary subtitle work consumes text mask output with complete `RQST`/`CBRG`/`OOCR` proof and writes the
matte or publishes an unavailable mask. The identity binds the observation and depth owner.

Evaluation harness runs retain normalized depth and the EMA motion mask. Convert Video, Analyze
Only and live sessions without diagnostics omit these textures and passes.

A reuse receipt preserves the raw-depth range and model-input history byte for byte.
It also preserves the camera and Base unless a pad edit requests the remap above.
Its subtitle work runs as on an inference, against the current Base. It writes the
matte or marks it unavailable and records both clocks in SCT6.
The evaluator restores the previous normalized-depth field into its rotated
target when that diagnostic is enabled. Native USER32 suppression produces no text
observation and disables group preparation for that draw.
A failure to publish the complete joined tuple is
terminal and produces no nominal completion. Optional text mask readiness remains independently checked.
The subtitle observation completes with every committed root, whether its depth advances or is
kept; a malformed or unauthenticated root holds both.

Each authenticated DAV2 shape captures two serialized 8-byte pageable-host scalar reset seeds. The
observed values match height/14 and width/14 (`31x55` for `770x434`); their destinations are mutable
scratch inputs to the first TensorRT/Myelin kernel. Pageable-host operands are legal in the
captured source graph but not in a CUDA conditional body. CUDA creates a node-owned embedded copy
when the source graph is added as the
conditional child. The host retrieves that embedded graph, revalidates the exact topology, and
changes only those two sources to wrapper-owned device mirrors; the TensorRT source graph remains
immutable and no explicit application-side graph clone exists. Every launch queues the original
live host values into the mirrors before the conditional setter. The inference child retains both
mirror-to-scratch resets; reuse leaves TensorRT scratch untouched. Any deviation from the exact
two-copy shape, parameters or root-chain topology rejects the required wrapper and latches the
stream flat; it never hides a broken wrapper by replaying the source graph.

The GPU selects the depth branch without a CPU decision fence. Once CUDA has completed the joined
root and unmaps, D3D submits the complete normalization, history, Base and subtitle
publication. Only after that unit does the host enqueue a compact completion snapshot. The existing
CBRG/RQST transaction, history-owner record, SCT6 identity, V2 state and depth-frame
state share a 154-word/616-byte receipt followed by a 16-byte diagnostic slot in the
same staging buffer. One D3D event covers both. SCT6 starts at
word 74 and ParallaxState at word 106. An 8-word tagged depth-health section
(`DepthHealthState`) is copied on every publication. An eight-word cumulative-outcome
section is copied when the diagnostics-enabled outcome buffer exists. There is no additional shader,
CUDA node, model call or change to the
inference/reuse decision.

The shared estimator owns three receipt slots. Its normal context owner polls events with
`DONOTFLUSH` and maps only ready slots with `DO_NOT_WAIT`. A busy slot remains owned; saturation
skips a snapshot rather than overwriting one or waiting. Existing receipt and state validators
authenticate the copied transaction token, finalizer verdicts, valid history owner and separate
subtitle identity. The immutable CPU key includes estimator generation, publication sequence,
analysis generation/domain and exact frame identity. The sequence is invalidated before any later
publication mutation, so a late receipt cannot authenticate borrowed SRVs that now contain another
frame. Neither CUDA readiness nor the infer branch alone proves that valid depth history advanced.
A force completion without a source observation timestamp may report completed geometry, but cannot
invent a timed depth owner.

The telemetry sections share this copy/event/map transport and retain their own validity.
Their captured presence bits distinguish an omitted section from old staging bytes. Depth-health and
outcome payloads validate independently; either may be dropped without revoking the other or a valid
rendering receipt. A failed rendering proof likewise does not discard independently valid diagnostic
data. Samples carry the exact publication generation, sequence and frame, plus steady-clock time at
copy submission. Consumers reject retired generations and regressed diagnostic sequences, and sample
age starts at capture rather than at delayed polling. Diagnostic data never supplies rendering or
admission authority. Dump 3D keeps its separate capture lifecycle; timing and GPU safety queries retain
their existing owners.

With diagnostics enabled, each change of either pad coordinate and the first publication
at least a second after the last sample copy the GPU percentile vector into the diagnostic
slot. A completed, authenticated receipt logs `Host SBS depth pad` with its frame, strength
and zero adjustment. `minimum_D` comes from that strength and the calibrated model scale.
`scene_half_span` comes from the captured P05 and P95. `target_D` and `actual_D` come from
the GPU camera target and reciprocal active inverse scale. A reused depth field keeps the
prior observation. Invalid geometry reports unavailable values. A busy ring can skip
samples without blocking capture.

Consumers service ready receipts before the next admission. A valid receipt can establish known
completed lineage; pending, missing, stale or malformed proof cannot authorize reuse. The latest
completed color publication, actual depth owner, and subtitle observation retain distinct identities.
For example, color publication B can reuse the depth owned by A while its subtitle observation is B's own.
If B remains unchanged, exact continuity from its authenticated publication can retain A's depth
and B's observation indefinitely. A later changed-source GPU candidate still names A as its comparison owner until a
real inference replaces A. There is no
separate opaque-follow-up anchor or persistent observation barrier after completion. Ordinary pending
work, publication identity and route validation provide the remaining guards. The receipt mechanism
is shared by local AR, remote Host SBS and the offline estimator; it changes no GPU math or
detector threshold.

Until receipt proof is available, a completed transaction may still render its exact matched color
using the GPU-authenticated geometry. The resulting self-contained packed SBS pixels may enter the
presentation-only cache under the same source dimensions, transfer/analysis domain, route validity,
and existing `250 ms` changing-source bound. Packed pixels alone never authorize depth-cache reuse,
an adaptive request, or a subtitle observation.

Redelivery of the exact same captured image is handled before changed-source arbitration. If an
early completion poll has already authenticated that image's completed publication on the current
route, conversion renders
that completion without submitting the same input again. After its first draw, the existing packed
image may be redelivered under the same exact source and route. This creates no publication, moves
neither depth ownership nor the completed-color continuity endpoint, and advances no subtitle
or camera observation. Capture/presentation identity is required, not merely the desktop-content
timestamp: a cursor-only capture must still present its new composited color. An exact retained WGC
image may consume its matching completion without a desktop-content timestamp or DDup damage
metadata; this retires pending conversion without granting reuse authority for a new WGC image.
Dump, reprocess, interactive move/size, route or transfer changes, missing identities, and producer
failure reject this redelivery shortcut. A new captured source follows ordinary unchanged-input or
changed-source admission.

The tagged 8-word depth-health state (`DepthHealthState`, schema 8, contract
`tools/sbsbench/contracts/sbs-adaptive-state-v8.json`) is CPU-initialized to its tag and zeros at
creation and on input-domain reset. Word 0 is the contract tag, words 1 and 2 are the empty and
collapsed raw counts, word 3 is reserved zero, and words 4--7 are the valid-depth fraction,
effective raw range width, `range_collapsed` and `depth_ready`. The frame publication
(`publish_main` of `depth_coordinate_v2_quantiles_cs`) is its only GPU producer; receipt, harness
and Dump 3D readers reject a non-zero reserved word. State resolve,
the V2 map and the text identity pass fail closed without the tag. State resolve
writes the V2 state word `control_reserved_0` as zero. That word and SCT6 word 3
are reserved zero. The shared text-matte include, receipt and
Dump 3D readers require zero.

Routine depth-health state is collected with each completion receipt. An external Stats subscription
throttles publication of new samples at the requested interval. Repeated output with the same
frame ID and copy time does not allocate another health sequence; the control loop sends the
unchanged snapshot as a heartbeat, preserving client chart history and sample age while performance
counters update independently. Failure publication and pipeline-generation reset clear the sample
identity so recovery remains visible. Its frame ID identifies the completed transaction, which may
retain an older real depth owner. Health snapshots and aggregate outcome counters remain diagnostic-only; they cannot
substitute for exact rendering proof, seed cache lineage, select the detector branch or authorize
another observation. Packed-image redelivery does not advance that completed-transaction identity.
An authenticated infer advances requested model-input history when the shared depth-validity predicate
(`MinMaxEma.w >= 0.5`) passes. The coordinate-map dispatch copies the three NCHW planes for
every cell of the padded target domain before coordinate clamping or mapping early exit. An
invalid or empty depth frame holds the comparison tensor and clears the depth-owner tag. When
enabled, the evaluator's separate normalization pass also holds the previous normalized-depth field.
Thread zero refreshes owner metadata and commits its tag only under the stricter
depth-health-tag/domain/work proof. Completion of the direct or indirect map dispatch and
unbinding its three UAVs publishes the history and owner. `coordinate_main` remains diagnostic-only.
An infer without a valid owner forces the next candidate to infer. An authenticated reuse
dispatches no map groups. The next candidate still compares against that older infer owner. Neither changed-source
holds nor exact unchanged DDup reuse expires with time or delivery count.
Changing sequences may continue through device-authenticated infer observations without waiting
for a CPU branch decision. Regressed ownership, route/proof failure, signature drift, or final
attribution failure returns to a CPU-known force-infer transaction. Only exact current publication
proof may establish reusable lineage; receiving an older valid receipt cannot restore superseded
authority.

The successor's input preparation cannot overwrite the already-published V2 field. It does not
synthetically reset temporal state: authenticated inference advances the depth
observation, every reuse freezes it, and the subtitle observation advances with either. The history-owner record's frame/domain/dimension/timestamp words refresh only
in the same fused map dispatch as the receipt-authorized infer and shared depth-validity
gate that advances the NCHW comparison tensor. A non-advancing infer leaves a zero owner tag. An
`A -> B -> C` sequence therefore compares C against B when B advanced valid inference history and against A
when B reused it. Learning the completed outcome on the
CPU advances no history. Only a real input-domain transition clears these
histories.

Detector authentication/resource failure, missing conditional-graph capability, wrapper
construction/topology failure, interop failure, or conditional launch failure is terminal for the
stream and renders flat. None may silently retry through the captured source graph. A malformed GPU
proposal with an otherwise valid request is different: the already-authenticated wrapper selects
its depth inference branch and leaves optional text mask TensorRT dormant. Invalid undecided
request/receipt evidence cannot advance authenticated depth or subtitle postprocess state. Cleanup
failure quarantines the affected graph and interop resources. The independently authenticated
`near_identical_detector` closure makes a source snapshot or closure mismatch fail the stream
flat instead of disabling adaptive reuse invisibly.

These failures are visible. Host-side detector setup failures log once with the actual model
dimensions, derived tile grid/count, and byte count; model/profile/field failures log their actual
dimensions and leave the stream flat. A missing or invalid fused asset logs its path, expected
identity, and observed status, then leaves Host SBS flat.
The device-only malformed-SRV check remains nonblocking and fail-to-infer; authenticated diagnostic
trace validation exposes it without adding a CPU decision or reading comparison evidence.

For GPU-undecided work, with or without eligible text mask work, the detector prefers reuse
within the stated similarity bounds. Contrast lost in input resampling, sparse changes across
tile boundaries or numerous simultaneous medium changes can leave a thin object undetected. It can
retain old geometry indefinitely while the comparison against the fixed real
owner remains within those bounds. The text is still observed on each of those roots.
Cumulative change may select
inference, but there is no age/count deadline and becoming static does not force a final observation.
The corpus did not justify the retired text-band, localized `2x4` or plane-state inference vetoes.
Exact-area WARP, compressed/grainy/ticker/rain footage and live-XR visual acceptance remain required
qualification. Reuse must preserve the same real-inference owner and complete comparison evidence;
this policy does not promise semantic equivalence for every sub-threshold change.

The live source signature, transfer domain, root/region generations, browser epoch, interactive
state, DDup continuity, dump/reprocess state and producer health are observed independently of cache
authentication. A transition clears the host candidate and reusable lineage.
Transitions before acceptance require force-infer; after acceptance, neither the old publication
nor a late receipt can establish authority on the new route.

Model preparation, shader loading, and the live renderer are fail-closed. The Windows build
embeds the shared producer, arbitration, completed renderer, and flat identity shaders.
Startup authenticates and resolves the same four source sets on the CPU. The optional P010 luma
shader is also embedded and loads independently of that readiness check.
TensorRT GPU preparation starts on the first actual Host AI conversion that observes an unknown
preparation state. Flat and Game presentation do not request it. The process-scoped owner admits
one background sequence of depth, then the optional text mask, under its own live GPU workload reservation and
joins that worker before logging teardown. A denied reservation leaves the request unconsumed
and the global preparation state unchanged. Ready depth remains usable without another request.
First AI use streams flat during depth preparation, context creation and depth warmup. A missing
depth engine cache can make this wait take minutes. Healthy engines and pooled contexts remain
resident for later AI use until process exit. Context isolation, physical limits and quarantine are
unchanged. Depth and text mask cache lookups have separate locks. Cold builds still run one at a
time. Loading a subtitle plan does not hold the per-frame TensorRT submission lock.

Live Host AI starts rendering as soon as its depth pipeline is ready. While the startup worker is
still preparing the optional plan, it owns pending stream checkouts until preparation finishes.
Retired streams skip queued checkouts. Later requests use an independent tracked worker to check
out an isolated, warmed text mask context. The stream can produce ordinary depth observations
throughout that wait. Only the render owner attaches the checkout, between joined roots. It registers
the network buffers on its own D3D11 context and preserves the depth context, camera and depth history.
Eligible stationary content requests one new observation with a fresh subtitle generation. A first
eligible root captures the text child before adaptive reuse resumes. Missing or failed optional
preparation leaves depth running, and a retired stream releases any unclaimed checkout back to its
pool or quarantine. Offline conversion and evaluation prepare the optional network synchronously.
Live text group programs prepare on the tracked per-device
background build worker before its future becomes ready; the encode thread only adopts the
prepared handles.
That worker makes no immediate-context calls, and CUDA's D3D11 registration reaches the
immediate context, so every registration runs on the thread that draws with the device. A
registration on the worker beside the
drawing thread deadlocked inside NVIDIA's driver and froze the stream and its stop. Teardown
unregisters, so an estimator that fails while its device keeps drawing flat stays with that
device and retires with it; its GPU memory stays allocated until the stream ends. When the
device retires, one worker releases its whole pipeline and then clears and flushes the
immediate context. D3D11 destroys a device only after its bound state is cleared and its
deferred destruction flushed; without that every Host 3D session kept its device, VRAM and
about thirty driver threads.
The Windows build embeds the group shaders and the Game 3D helper mask shaders.
The producer inventory and shader compiler policy are shared with the runtime. The device build
authenticates the installed source closures before selecting bytecode keyed to those closures.
Entries without matching embedded bytecode use the existing writable cache and compiler. The
passes of a given mask are loaded the first time a mask is given.
Failed group preparation leaves the original eye grid in place. Dump-only resources are created lazily and cannot prevent a
stream from starting. A failure in optional diagnostics has no rendering authority. An armed
dump preserves the scene field, SCT6, the band and the exact rendered
native source bytes with ordered D3D11 copies
and one terminal event. Submission performs no GPU-to-CPU wait or synchronous Map. Later callbacks
poll with `DONOTFLUSH`, collect with `DO_NOT_WAIT`, and publish only a complete immutable tuple.
The live warp SRV is Base. `warp_map.f32` records ordinary Base pre-saturation U;
its boundary mask follows that same U. Actual shared draws export their separate same-draw pin map. `source.png` remains a preview;
exact `render_source.bin`
preserves native SDR/HDR color for pointwise revocation audits. The required boolean
`selected_map.render_enabled` records exact b3 draw permission separately from the dumped
text-protection records. Live and whole-clip rendering share
the shared subtitle policy. The [dump format](../tools/sbsbench/DUMP_FORMAT.md) owns the package
layout and its schema.

The package root `matched_observation_timestamp_us` records the completed source transaction's
clock. A fresh publication must bind that clock to the full sealed geometry state before the text
plane can be verified. Conditional reuse retains an older geometry owner, whose clock remains in
the retained state and observes the current frame's text against it. SCT6 names the
completed frame and its clock and carries the retained state's clock. When the
authenticated GPU trace still holds that owner's completion, the retained state counts as usable
only if its clock is that completion's source time. The current transaction clock never relabels reused geometry as a new depth observation.
The retained state's positive source clock may equal the current clock
under the nondecreasing timestamp ABI, but cannot be newer. Equal-clock reuse is still a subtitle
observation of its own frame; it supplies no new UI time, because the plane follows only a source
time that advances.

The manual Dump 3D button works independently of performance diagnostics. File-trigger polling
requires diagnostics to be enabled; a manual dump does not enable it.

When diagnostics were enabled before reproduction, an optional GPU ring retains the last 300
completed accepted roots. Diagnostics-off production does not compile the trace shader, allocate
its resources, append/copy/dispatch trace work, or expose a ring; enabling Dump 3D afterward cannot
recover earlier history. With diagnostics enabled, a one-thread GPU pass runs only after the root's
receipt and text identity of its observation are finalized, before
the receipt copy and production postprocess end marker; it copies the immutable 64-word
transaction, 32-word SCT6, matched frame/domain identity and authenticated depth/subtitle
dispositions into a tag-last 122-word record. It reads the finalized transaction through its existing
raw SRV; immediate-context ordering and explicit UAV/SRV unbinding remove the need for a separate
diagnostic transaction buffer or copy. A reuse records its own SCT6 frame
identity and condition exactly as an infer does; the former held-with-depth disposition (value 5)
is retired, and a reader rejects a record that carries it. A branch-gated root, infer or reuse, derives execution
from the authenticated `CBRG` receipt rather than host dispatch-attempt booleans. It performs no CPU readback
or query. Suppression is
marked explicitly: SCT6 words are then frozen or stale and unused, and the scene field
is published unchanged. `dump_forced_at_enqueue` distinguishes a transaction intentionally perturbed by a
dump from an already-pending root later harvested by one. Dump 3D asynchronously stages the ring
and publishes its raw, decoded, and ABI/provenance artifacts when all hashes, wrap chronology,
receipt proof, shader closure, and matched analysis domain validate. Trace failure or absence omits
only those optional artifacts and cannot change rendering, DAV2/text mask scheduling, or core dump
publication.

Adaptive replay binds the staged corpus dimensions, raw provenance, `raw_shape.json`, capture
metadata, and every trace record to one exact source-derived coarse or high profile. Live window
selection has separate [profile selection rules](#authenticated-resolution-fitting). If preflight
selected the fused runtime, both control and treatment must carry explicit composite provenance
matching the actual engine artifact/SHA and active-engine manifest; missing/null provenance or a
legacy downgrade is rejected. Canonical trace and metadata filenames, exact keys and schemas,
timeline hash, analysis generation, domain tag, and the near-identical and GPU-trace source
closures are also authenticated. Verification failures print their specific reason to stderr and exit nonzero.
The current harness schemas are control `31`, treatment `30`; fused single-high diagnostics use
schema `2`.

Ring schema 6, contract schema 8 and decoded trace schema 10 bind the 122-word record.
SCT6 occupies words 88–119 and the current observation timestamp occupies words 120–121.
A non-suppressed record must name the frame and source time of its own observation.

ROI observer, rectangle, planner, or source-region authentication failure selects ordinary
full-frame V2. That route selection does not weaken the base contract: an internal V2 model,
provenance, state, field, or renderer authentication failure renders the affected frame flat.

TensorRT inference and all coordinate passes remain on the GPU. The bounded completed-publication
snapshot exposes only finalized proof records; model/depth payloads and comparison evidence are
never read back for admission. Optional external depth-health
telemetry readback remains nonblocking and may drop samples under GPU load, while offline evaluation
may intentionally block to obtain a complete trace. When GPU work is still busy, the capture loop
must not enqueue an unbounded backlog; it continues with flat/current output according to the
matched-frame contract. Before admitting work or reusing fixed interop resources, the estimator
retains one nonblocking stream-readiness query;
this is backpressure only, carries no frame data or branch result, and never becomes a polling loop.
For both force-infer and GPU-undecided work it covers the single conditional root stream, including
DAV2, any GPU-selected text mask child, and every participating interop-unmap tail.

The same-frame completion-status poll is separate from adaptive detection and branch selection.
After one current matched frame has successfully enqueued, production gives its force-infer joined
DAV2/text mask unit or GPU-undecided conditional root one immediate nonblocking completion query. It may repeat
that status query only when the output owner's next cadence target leaves at least `0.25 ms` of useful
slack after reserving `3 ms` for completed-depth postprocess, SBS warp/output, and NVENC submission or
local presentation. Remote streaming uses the encode schedule. At 90 Hz, a fresh remote
parallax-v2 submission with no earlier poll may reduce that reserve to 2 ms while Focus
joins depth and matte, during a pad edit or for 100 ms after an eligible edit.
Host AI and text games use the same budget. The reserve may drop to 1.5 ms during
a gesture after four consecutive 90 Hz submissions each complete and draw their
own new warp with more than 1.5 ms to spare. A timeout, repeat, fallback, older
completion, cached warp, insufficient margin or expired gesture breaks the streak.
The original eligibility check,
8 ms absolute cap and query fuse still apply. If conversion finishes within 0.5 ms
of the target or later, the normal reserve applies for at least 250 ms. Focus and
pad edits share this backoff. Dumps and local presentation keep
their original policy. Depth and matte reuse still require the same source proofs.
Local AR starts one refresh-interval
render budget when DXGI's frame-latency handle admits a new draw. This bounds the admitted work; it
does not predict the physical vblank. Each newly admitted output delivery gets its own budget
instead of inheriting the remainder of an unrelated clock grid. A busy output retains its original deadline until Present
succeeds, even if a newer capture replaces its pixels. DXGI keeps the single-frame queue bound;
the render budget adds no separate pacing wait and does not change 2D passthrough.
Repeated queries use all of that post-reserve cadence slack up to an absolute `8 ms` wait cap, with
an independent query-count fuse. Thus a low-rate stream may spend its real extra cadence headroom,
while a late/high-rate frame remains cadence-limited and every stream retains a bounded latency.
After the immediate query, queries are spaced by at least `50 us` of steady-clock time so the fuse
leaves the GPU time to progress. The conversion owner, either the remote encoder or the local AR
or shutter presenter thread that converts captures, can wait once for a CUDA completion
notification when it has elevated process and thread priorities, an active native presentation
timer request, and requested and effective periods of at most `1 ms`. An independent stream
signals the owner after the joined event. The wait targets the start of the final `1 ms` of the original
budget, which uses the yielded query cadence. A signal left by an earlier callback is consumed
and the notifier continues waiting to its current cutoff. An owner without these conditions uses
the yielded cadence for the full wait. A failed or over-budget Windows wait disables notification
waiting for that estimator; a wait that merely ends at its cutoff does not. Only a joined query
within the same cadence deadline and query fuse proves completion. The [text mask](#text-mask)
adds no wait of its own: its passes are queued behind the root's D3D11 postprocess.

Capture and content timestamps identify pixels. Force-infer and GPU-undecided work both record
the joined non-timing CUDA event after the conditional root and every unmap tail. The event
reports readiness for the entire root.
An event-ready finish submits D3D11 postprocess behind the already-issued unmaps without
synchronizing a whole stream. Each transaction records exactly one root-completion event.
This CUDA readiness polling adds no inference kernels, shader passes, replacement work, payload
readback, busy-stream synchronization, or flush. The later completed-publication receipt has its
own nonblocking D3D event and is never awaited by this loop. If readiness-event setup is unavailable before any enqueue,
same-frame completion safely downgrades to one full-stream nonblocking status query and does not
spend the bounded-wait budget.

At the start of a later conversion, a pending shared image reuses the current capture key if both
roles name the same texture. For a different texture, the converter tries its encoder-side key
with zero timeout before polling, since completion can issue postprocess reads of that view.
A key timeout defers the pending root's completion queries and new admissions for that conversion.
The ordinary packed-repeat and current-flat policies still choose the output. A readable root
receives an immediate completion query *before* current DDup/adaptive admission is derived. The
query may repeat within the cadence reserve and absolute wait cap. After a bounded wait, the
converter observes foreground/browser authority again before deriving current snapshots and the
temporal-source observation. A ready completion is authenticated against its exact matched color
slot. The converter also consumes ready completed-publication receipts before admission. Conditional
output becomes reusable only with an exact current receipt.
Admission is recomputed from that post-completion state. The completed render slot is reserved for
the current delivery while a distinct free slot may own the newly submitted frame. The slot owns
the capture texture and its lifetime. Cached V2 geometry keeps a value copy of the completed
frame's attribution, including its rolling ROI proof, and draws from the current capture. Dump 3D
uses the completed physical slot for the exact source and any diagnostic ROI crop. A prior root B
and a newly submitted C in one conversion share the first poll plan's absolute deadline: C can use
only its remaining budget, with no second wait cap. An expired or sub-minimum remainder gets one
nonblocking query. So does C whenever the conversion has just retired a B that it can still draw:
B has not been shown, and it is delivered first. Waiting for C as well would hold B back, and
whenever C finished in time B would never be shown, which is one picture repeated and then one
picture lost. Delivered in order every frame is shown once, one frame interval late, until the
source next pauses and the idle re-check catches up. Such a C counts as cadence-ineligible busy. If B remains busy, returns no valid completed frame or reports an unknown
identity, the conversion retains its pending owner or fails closed; it cannot admit C using stale proof. Root
readiness still grants no reusable D3D receipt. The query budget bounds polling, not all completion
postprocess, draw or encoder time; live onset/removal latency remains separately measured.

Rendering uses one source-conversion watermark. Once newer current colour C
has actually been drawn, including flat identity, an older matched B whose source differs from the
current capture cannot replace it. B's completion is still consumed normally; rejecting its old
pixels does not cancel inference or supply current EMPTY evidence. Proven same-source redelivery
remains allowed, and authenticated cached geometry drawn with current colour records the current
pixel delivery rather than the older model owner. The successful draw command's actual colour SRV
owns that identity. Packed repeats
check their stored pixel-source identity and never advance the watermark. Only the converter's
explicit source-namespace reset resets it. This adds no mask history or confirmation wait.

#### Pending work between conversions

A conversion's wait ends well before the next capture arrives, and pending work advances only
when its owner polls it. The remote encode loop therefore lets that work go on while it would
otherwise only wait for a capture. Until the next capture of a source at the stream's rate is
due, which is one frame interval after the last delivery's presentation time less `1 ms`,
`advance_pending_conversion()` waits for the pending root as a conversion's poll does and runs its
D3D11 postprocess, which queues the text protection. It consumes nothing: the completion stays pending, and only a conversion's own poll hands
it to the converter. A Dump 3D request leaves the step to that conversion. A capture that
arrives during the step waits until it ends, as it would wait through the same work in its own
conversion's prior poll.

Once the observation is ready to hand over, the loop does not wait out a frame interval. A
capture already queued takes the finished picture along; without one the retained source is
converted at once and delivers it. The picture of a capture whose work outlasted its conversion
therefore goes out when it is ready, and not one frame interval later. That delivery keeps the
capture time of its retained source as its presentation time, which becomes the RTP timestamp:
a client that spaces frames by the host's times places the late picture by its capture and not
by the moment its work happened to finish.

A conversion that draws the previous packed picture again because the picture of its own
capture is still pending is not encoded. That earlier picture has gone out, and a second copy
would only stand in the client's decoder ahead of the picture that follows. A recovery or IDR
request, a pending stream-gamma proof, the first output of an encoder and a due keepalive still
encode it. Local AR and the shutter presenter poll on their own threads and use neither rule.

When remote capture goes idle with conversion still pending, the encoder's image wait is capped
at the requested frame interval (with a `1 ms` floor), or the configured idle heartbeat interval
if that is shorter. A capture ends the wait at once; otherwise it ends at that bound on a
high-resolution timer, a fraction of a millisecond late rather than at the next 15.6 ms scheduler
tick ([GPU handoff contract](reshade-sbs.md#gpu-handoff-contract)). The retained source is then reconverted on the same encoder owner to check
completion. That conversion leaves the encode schedule as it is, and bounds its wait for the
pending work as a conversion of a new capture one frame interval ahead would: the work has had a
whole interval by then, and no newer capture can be admitted before it retires. A capture that
arrived meanwhile is admitted in the same conversion and may finish in what is left of that wait,
in which case it is drawn and the older completion is not. Once pending conversion is retired,
the ordinary idle heartbeat resumes. This prevents
a final update from waiting for the default one-fifth-rate heartbeat without spinning or encoding
repeated frames faster than the requested cadence. Pipeline initialization readiness may bypass
the wait entirely, but only after a real captured source has been retained.

Global model preparation is checked at that ordinary idle boundary. Model-status reads do not
request GPU preparation; unknown and building states do not add conversion demand or a faster
wake. Only actual AI conversion requests an unknown model state. When preparation becomes ready
or fails, the retained static source services initialization or publishes the terminal flat status
without waiting for desktop motion. Preparation itself does not request frame-rate conversion;
the next idle wake observes its outcome, while per-device construction retains its existing
completion notification. A finished optional text mask checkout also wakes the retained-source owner.
Its result remains pending across merged wake events or a still-busy joined root. A building text mask
does not increase the idle poll rate. Receipt readiness alone does not request conversion, and pending
diagnostic receipts do not keep a faster retry active. A completed near-identical reuse may remain
idle with its older analysis owner; no final or periodic inference is required for unchanged input.

The bounded application-registration census still starts as background prefetch at the first
production AI conversion. Its ready result requests retained-source conversion only when the
depth estimator exists and the renderer can run the foreground/subtitle observer. Until then,
census readiness stays unconsumed and by itself does not shorten the ordinary idle wait. Global
preparation ready/failure, the device-build completion event, and existing depth, authority, dump,
and gamma work retain their independent service paths.

### Client exact-repeat transport

The optional `SOURCE_FRAME_ID_V1` capability carries a conservative encoder-input identity to
Client SBS without comparing pixels or adding a per-frame control message. The host advertises
feature bit `0x10000000`; it writes the extension only when the client's ANNOUNCE also advertises
bit `0x10`. Bytes 6–7 of the existing eight-byte short video-frame header hold a little-endian
`uint16` token. Zero is unknown/unsupported, preserving the legacy header layout.

The send channel advances the token once for each changed or unproven encoder input, wrapping
`65535` to `1`. It retains the token only for consecutive outgoing encoded frame numbers whose
encoder input was reused without any conversion. Every conversion, including cursor-only updates
and Host SBS conversions that choose an existing packed output, advances it. IDR, reference
invalidation, outgoing-frame discontinuity, and the first output from a replacement encoder also
advance it. The pixel content timestamp is never source-token authority: it intentionally omits
cursor-only presentations. This initial scope leaves more aggressive DDup/damage proofs local to
the host.

The token advances at most once per outgoing encoded frame and belongs to the send channel across
encoder replacements. Equal nonzero tokens remain unambiguous across a positive unsigned 32-bit
frame-number distance below 65535; a larger gap can conceal a full token cycle and cannot prove
retention. The client may advance this transport comparison point after each proven repeat without
changing its real depth-inference owner.

The client must bind tokens to the exact decoded output, require continuity and matching renderer,
decoder, and transfer generations, and fall back to decoded-pixel arbitration whenever proof is
missing or stale. A token permits retaining an already-presented matching buffer; it cannot grant
depth ownership, skip a changed presentation, or replace ordinary decoder recovery. Original
Sunshine/Apollo sessions remain on their existing local path.

### Performance observations

Diagnostics retain interval counts for repeated-wait hits at `<= 2 ms`, `(2, 2.5] ms`, and
`(2.5, 3] ms`, plus the cadence-adaptive over-`3 ms` tail and explicit timeout count. The same line
reports planned-budget average/maximum and splits hard-`8 ms`-cap timeouts from cadence-limited
timeouts. An exact outcome partition counts every submitted same-frame query as one of immediate
hit, repeated-wait hit, cadence/budget-ineligible busy, eligible timeout, ready failure, or the rare
event-unavailable busy fallback. These counters expose the true success denominator and how much
real cadence headroom the policy spent without changing frame ownership or implying a guaranteed
hit rate.
The same cadence line labels its denominator as `conversions` (not encoded packets) and partitions
each converted SBS output into `warped_new/packed_repeat/flat`. `flat_pending_miss` is a narrower
subset, so any same-frame busy result—cadence-ineligible, eligible timeout, or event-unavailable—
that used the presentation-only cache is distinguishable from a route/reset invalidation that had
to render identity. `matched_frame_copy_gpu` measures only a private matched-frame `CopyResource`
when one is issued, outside completed-depth postprocess. `sbs_warp_gpu` covers the authenticated
reprojection or current-frame flat-identity fullscreen pass. Packed repeats skip those passes
and the matched-frame copy. On the optional HDR P010 MRT path,
`sbs_warp_gpu` includes fused luma production and `sbs_output_gpu` contains only the unchanged
chroma pass; the cadence line reports `p010_y_mrt` so sums can be compared without mistaking that
timer-boundary shift for a regression.
`depth_preprocess_gpu` includes the calibrated RGB-to-NCHW work and GPU-undecided tile comparison
against the retained matched source. ROI samples therefore appear in that timer
without a separate live crop allocation or copy.
`depth_parallax_map_gpu` covers candidate mapping, copying the three padded NCHW planes into
model-input history when requested, and publishing the depth owner. The interval ends at
`parallax_limits_start`. The cadence diagnostics report
`roi_direct_inputs/dump_copies`; the first counts admitted direct ROI inputs, while the second can
increase only for an explicit Dump 3D diagnostic reconstruction after live timing has closed.

One infer dispatch publishes camera quantiles, the normalization EMA and depth health, and
the camera state. It consumes the independent normalization histogram in shared memory.
`depth_parallax_stats_gpu` and `depth_parallax_gpu` both include the fused normalization work.
The enclosing `depth_postprocess_gpu` interval preserves its scope across the fusion.

With diagnostics enabled and optional CUDA event-node support available, the parent conditional
graph records one common start after its setter and one completion after each sibling IF node.
`depth_conditional_depth_branch_gpu` and `depth_conditional_text_mask_branch_gpu` measure elapsed time
from that start to the respective conditional completion, including scheduling and skipped bodies;
they are not isolated TensorRT durations. The text mask timer exists only when the optional sibling is
present. Samples are consumed only after the exact current root completes, once per matching token
and performance-collector generation, without a decision readback or additional wait. Disabled or
unavailable timing produces no sample. These intervals overlap each other and the joined
`depth_conditional_transaction` interval, so they must not be summed. They are additional diagnostic
stage records, not new Host Stats wire fields or evidence that a text mask tail rewrite will improve
final SBS readiness.

Throughput diagnostics report admission attempts per second over the same elapsed window as
enqueues and completions. Attempts can include retained-source retries, so they are neither
capture FPS nor actual model invocation rate. They also split CPU-known force-infer roots from GPU-undecided roots and report
host-side optional text mask as *armed*. When diagnostics were enabled, the authenticated GPU trace is
the exact source for the depth infer/reuse disposition and the authenticated subtitle result:
optional text mask, abstention, or suppression. A depth reuse reports optional text mask or
abstention like an infer. Exact content/damage reuse counts remain host-side
work-avoidance evidence.

With `diagnostics = enabled`, that same authenticated trace pass increments a small GPU buffer of
cumulative infer, reuse and invalid outcomes before the shared completion snapshot. The copied
counts therefore include the current root. The host logs interval counts, cumulative counts and
`reuse / (infer + reuse)` about every five seconds; invalid outcomes are separate. There is no
separate one-second GPU sampling loop, staging buffer or event query for these counters. Common
receipt polling uses `DONOTFLUSH`/`DO_NOT_WAIT`, including owner-thread idle service; missing samples
under load do not lose cumulative counts. These diagnostic values never authorize rendering,
scheduling or depth-cache ownership. With diagnostics disabled, outcome resources and copies are
absent; the mandatory rendering receipt and its depth-health section remain active.

The diagnostic trace dispatch now precedes the receipt and postprocess end marker, so
`depth_postprocess_gpu` includes that work when diagnostics are enabled. This timing coverage differs
from the earlier build, which placed the trace after the marker. Dump 3D and coordinate exports
remain outside this production timing interval; other stage timing and GPU safety queries are
unchanged.

### Headset Host Stats performance telemetry

The supported encrypted telemetry format is version **2**, advertised by
`HOST_SBS_TELEMETRY_V2` (`0x40000000`). The existing `0x3009` subscription has an exact eight-byte
body: version u8, flags u8, request ID u16, requested interval ms u16, reserved-zero u16.
`0x300A` replies and periodic state use an exact **240-byte**, little-endian body. Unsupported
subscription versions receive the current format with unsupported-version status. The unreleased
version-1 format is not supported. Hosts without the capability do not receive this subscription.

Offsets 44..47 and 64..75 are reserved and always zero. Validity bits 3, 8 and 9 and runtime
bits 4, 5 and 8 are reserved and never set; protocol 13 clients still parse those offsets and
bits. Runtime bit 0 (`profile_initialized`) is set once depth is ready.

Bytes 0–87 retain the health/configuration fields serialized by `stream_wire.cpp`. The performance
fields are:

| Offset | Value |
| --- | --- |
| 88, 92, 96 | GPU counter epoch, sample sequence, staging-copy host timestamp ms (u32 each) |
| 100 | Reserved zero u32 |
| 104, 112, 120 | Cumulative GPU infer, reuse, invalid outcomes (u64 each) |
| 128 | Latest output-counter host timestamp ms (u32) |
| 132, 136, 140 | Cumulative warped, packed-repeat, flat output counts (u32 each) |
| 144 + 12 × stage | Mean ms f32, sample count u32, newest sample host timestamp ms u32 |

The eight stage records, in order, are conversion CPU, NVENC encode/retrieve CPU, new-content age
at packetization admission, warp GPU, preprocess GPU, conditional infer-or-reuse transaction GPU,
postprocess GPU, and output conversion GPU. Means and sample counts accumulate since the current
encoder generation; they are not a rolling interval. Each stage has independent sample freshness.
Nested stages overlap and must not be summed. The conditional transaction includes arbitration and
whichever infer/reuse branch ran; it is not a pure model-inference timer.

Validity mask bits 11 and 12 mark GPU outcomes and output counters. Bits 13–20 mark the eight stage
records. Missing measurements stay invalid; a valid measured zero is distinct. Host timestamps are
the low 32 bits of steady-clock milliseconds. Use bounded unsigned differences, never the client
wall clock. Derive outcome FPS from distinct GPU sample sequences and their copy timestamps, and
reuse percentage from `delta_reuse / (delta_infer + delta_reuse)` excluding invalid outcomes.
Reset baselines on renderer generation, GPU counter epoch, or an implausible timestamp interval.
Repeated sequence heartbeats do not represent another measurement.

Performance collection requires `diagnostics = enabled`. It reuses the existing GPU outcome
readback and resolved timing queries, adds no GPU passes or readback resources, and never consumes
the logging counters. Small generation-owned CPU holders aggregate the already-measured values;
queued packets retain their original holder through encoder rebuilds. With diagnostics disabled,
these holders are absent and the performance groups are unavailable, while subscribed health still
works. Hidden Stats does not snapshot, format, or send performance records. Turning Stats on does
not turn diagnostic GPU collection on. The legacy normalization-ready/range words are not exposed
as V2 rendered-field authority.

The host's CPU stage logs distinguish content age from time spent processing a frame. Content age
begins at the captured pixels' presentation timestamp, so repeated output can be older even when
its delivery is fast. A capture whose desktop pixels were skipped because an external export (Game 3D)
owned the stream carries only the last copied desktop's timestamps, and the encoder converts the export
instead: it records no capture or conversion content age and no handoff to conversion
(`video::detail::diagnostic_captured_content_timestamp`). Before 10-07 those ages grew by the log
window, to 115 s, for pixels nothing encoded. The export's own age is the output stage's. Diagnostics report fresh and repeated output separately, along with capture
handoff, encoded-packet queue residence, and packetization time. Conversion and NVENC
encode/retrieve time go to Host Stats and to the encode loop's 20 s line (conversion, submission
and completion-wait totals; submission-to-packet average and maximum).
The packetization sample adds the frame pacing plan and each FEC block's data-shard packing time.
It excludes parity encoding, pacing waits, and socket sends.
The standard video-header processing-latency field measures the current conversion-pass start
through send-side packetization admission, including that pass, NVENC, and encoded-packet queue
residence. It excludes time before this conversion, including a previously pending inference,
and subsequent packetization, FEC, and network send; it is not end-to-end source latency. Retained
encoder inputs with no conversion report zero (no new processing sample), as do
missing or regressed timestamps. One conversion-start clock read supports this field even with
diagnostics disabled; diagnostic stage timing, optional outcome readback and content-age aggregation
remain disabled. Completed-publication receipts and their routine depth-health copy are independent
of diagnostics. Actual
source/content timestamps and RTP cadence are unchanged.
NVENC also reports input mapping, completion wait, and bitstream lock/copy/unlock/unmap separately,
in the existing twenty-second min/max/average logs; its picture submission is in the encode loop's
line.
The completion wait includes any unfinished input-surface GPU work and the host thread's wakeup
delay as well as encoding; it is not an isolated NVENC hardware timer. The encoder keeps up to two
pictures in flight with separate input surfaces, bitstreams and events, so the next capture
converts while the previous picture encodes ([pictures in flight](reshade-sbs.md#gpu-handoff-contract)). The NVENC
encode/retrieve stage then runs from the encode loop's start of a picture to its retrieval on the
retrieving thread, including any wait for the older picture while both are in flight.
These stages complement the existing depth/preprocess/postprocess/warp GPU timers and FEC/send
timers; nested intervals must not be summed as independent work. The diagnostic metadata and
loggers are activated only with diagnostics enabled and never alter source timestamps, RTP timing,
frame pacing, or queue recovery. Missing timestamps or negative elapsed intervals omit a sample
rather than inventing a zero-latency measurement.

An accepted encode owns its mapped input until picture completion and a successful bitstream lock,
unlock, and unmap. Each picture's streaming completion budget is `250 ms` from the start of its
wait, or from its input's completion while the GPU was still producing it (`2 s` at most); a
timeout ends that encode attempt without releasing unfinished GPU resources. Every exit of the
encode loop first delivers the pictures still in flight unless one of them failed. The complete
failed session retires on a tracked teardown worker. It submits EOS, drains the outstanding
pictures, and waits for separate EOS
completion before releasing buffers, registrations, events, the device, or the encoder DLL. Picture
completion is latched so an already-consumed auto-reset event is not awaited again. This follows the
[NVENC resource lifecycle](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.1/nvenc-video-encoder-api-prog-guide/index.html).
While failed cleanup retains resources, new encoder creation is blocked. Cleanup retries are bounded;
if the driver does not recover, the owner remains retained without further driver calls until process
exit. A restart is then required, and the existing shutdown watchdog bounds the final worker drain.
The retry bound cannot bound an individual driver call. Successful streaming frames gain no extra
wait, event query, clock read, or atomic counter operation from this failure handling.

A known force-infer joined hit consumes that exact current frame once, invalidates the older singleton-
resource attribution, and may render it in the current delivery instead of waiting for the next
conversion. A GPU-undecided hit likewise consumes and renders its exact matched slot; the later
validated D3D receipt supplies reusable ownership independently. Without that proof, its completed
packed SBS image may be held only for presentation continuity. A bounded timeout or a busy immediate query on a late/ineligible
frame leaves the candidate slot and one-pending owner untouched; when no exact matched slot is ready,
the prior route-matched packed SBS image is repeated instead of collapsing to current-frame flat
identity. A route/domain/transfer reset, stale changing source, missing packed image, or terminal
producer state still rejects that presentation hold and renders identity.
Only a structurally authenticated replacement with the live shader and required
field and state views displaces an eligible packed image. Diagnostics distinguish
a pending geometry wait of at least 100 ms from a gap of at least 150 ms between
frames admitted to packetization. Neither measures headset presentation.
A ready empty or failed result clears the candidate and enters the existing terminal-failure or
ordinary-output handling; a ready mismatched identity enters the existing unknown-completion
handling. Diagnostics report wait attempts, exact hits, timeouts, failures, query count, and
average/maximum query-wait duration. Live capture never synchronizes an actually busy inference:
retained-source retries and stale-prior cases preserve the exact pending slot and use only later
bounded/nonblocking polls. An exactly unchanged captured source can retain its packed pixels
indefinitely. For a changed source, the packed hold age is the smaller of the cached source age
and elapsed steady-clock time since the first observed divergence from that cached source.
The converter observes divergence before any pending-completion wait. Thus a long static interval
does not pre-expire the first changed delivery. Retries, new changed successors, refused admission
and a still-mismatched publication do not restart the divergence clock; a genuine newer packed
publication can still make progress under the original source-age cap. An exact cached/current
source match clears divergence, including when publishing a matching current draw. Pixel
invalidation clears it with the packed owner. Missing either source identity grants no new
allowance and retains the original source-age policy.

The changing-source packed hold remains bounded by `250 ms`; after its effective age exceeds
that bound, current-frame flat identity is shown until a completion becomes ready. Older matched
completions retain their separate original source-age limit. Packed pixels grant no geometry,
subtitle or adaptive-reuse authority. Timeout reporting follows the successfully recorded output:
rejecting a stale completion cannot report flat when a packed repeat was recorded. Pixel invalidation preserves the one-shot timeout
log latch; an authenticated completed draw reports recovery. The offline evaluator alone may
synchronize its private quality transaction before scoring it.

## Foreground window-region ROI

`host_sbs_authority_tracker_t` (`src/platform/windows/host_sbs_authority_tracker.h`) owns this
decision for live Host 3D: foreground-window tracking, the per-application subtitle context, the
browser video lease and the analysis region of each matched frame. It holds no depth-pipeline
state. An observation reports its consequences (a depth reprocess request, packed output to
revoke, a new subtitle context), and the converter applies them to its completions and caches.

Windows Host SBS selects at most one optional analysis region for a matched Desktop Duplication
frame. A causally authenticated Chromium `<video>` has first priority. When no Chromium video route
is eligible, the root client of `GetForegroundWindow()` may authorize the same ROI-local V2 path.
The selected analysis rectangle is normally that complete client; a conservatively proven native
content child may narrow it as described below. This is geometric routing only: the generic route
has no executable allowlist, media/game classifier, playback test, or occlusion reconstruction.

The foreground observer resolves the top-level root, uses its client rather than the title bar or
DWM frame as the outer authority boundary, and validates physical screen geometry under per-monitor
DPI awareness. Screen rectangles are compared against raw
`DXGI_OUTPUT_DESC::DesktopCoordinates`, including negative virtual-desktop origins, rather than a
pointer-normalized offset. Distinct `HMONITOR` values from a duplicated output are equivalent only
when `GetMonitorInfo` reports an `rcMonitor` exactly equal to those selected-output coordinates.
No rectangle is published for a null foreground, the shell or desktop, Sunshine's own window, an
invalid/hidden/minimized/cloaked root, an excluded tool/no-activate style, or invalid geometry. A
layered root is admitted only when `GetLayeredWindowAttributes` positively proves uniform alpha
255 with no color key; unknown, partially transparent, color-keyed, and per-pixel-alpha layered
windows select ordinary full-frame V2. A
client must lie on the current identity-oriented capture output. When at most one fiftieth of its
width and of its height reaches past that output, the part on the output is the analysis
rectangle (`visible_on_output`); the complete client remains the identity and continuity
evidence. Half the hidden span is how far the visible centre moves, so this bound keeps it within
one percent of the width. A client hidden
further, whether past the desktop or on a neighbouring output, and a disjoint client on another
monitor all select full-frame V2; Host SBS never switches the capture monitor. When no child is selected,
a client whose part on the output is the whole capture canonicalizes to the ordinary full-source
domain.

A dialog is a top-level window of its own, drawn on the picture of the window that owns it. The
foreground root is therefore that owner (`GetAncestor(GA_ROOTOWNER)`) while the window in front
belongs to the same process and is hidden or lies wholly inside the owner's client, and the owner
is visible and not minimized (`select_picture_root`). The owner's client then contains the whole
dialog, so the analysis rectangle, the continuity run and the subtitle context are those of the
owner and do not change when the dialog opens or closes. A window whose owner is hidden,
minimized or of another process, an unowned window and an owned window that reaches past its
owner's client are their own roots, as before. No window class, style or size takes part. The
Chromium route still requires the browser root itself in front. The Game 3D add-on receiver and
setup detection share their foreground rule with the game and keep the plain top-level root.

The root HWND, process, complete client, and its place on the output remain the foreground authority. A
census of at most 32 direct children may select a separate analysis source only when one visible
same-process child is wholly contained by the client, covers its center, occupies at least half its
area, and is at least twice the area of every other eligible visible sibling. A separate eligible
sibling must lie wholly above, below, left, or right of the candidate, occupy at least 2% of the
root-client area, and overlap at least half the candidate span along the other axis. Equal
candidates, split views, incomplete or
overflowing enumeration, failed queries, a replaced child, weak edge evidence, or any containment
failure retain the complete client. No executable name, window class, control ID, fixed inset, pixel
color, motion, or playback state participates. Letterbox and pillarbox pixels inside the proven
child therefore remain part of the content domain. The stable outer content container is preferred;
a renderer descendant is not made an independent authority. A positive selection requires the
same winning HWND and rectangle in complete censuses from two consecutive samples, followed by one
final identity/geometry recheck. The censuses must be no more than 250 ms apart. The first sample
remains provisional, so each sample performs at most one complete child census instead of repeating
synchronous USER32 traversal. Once the converter retains the matched source, it revalidates the
exact root identity and geometry for a whole-client selection. An authenticated structural child
still requires a complete census and revalidation at this point to prove it remains the unique
eligible child. Only negative census results are cached for 100 ms, which can delay child selection.

Each authority observation uses one selected-output description for foreground liveness, subtitle
admission, and matched-frame attribution. These consumers share the foreground projection and any
browser projection already computed for the same observation. Output-query failure rejects the
target for that observation. Matched-frame attribution still checks capture timing and current
browser foreground identity.

### Chromium semantic source

Windows Host SBS can bind a Chromium `<video>` observation to one matched color/depth frame. A
supervised helper prefers an optional local browser extension and otherwise obtains semantic
element and foreground-client rectangles through Chromium's IAccessible2 tree.
Sunshine never performs accessibility traversal or waits for the helper on the
capture, inference, encode, or render thread. The host accepts only a fresh, identity-bearing result
from the foreground Chrome or Edge root, maps its half-open authority rectangle to an
identity-oriented single-output capture, and tolerates at most one physical pixel of browser
endpoint rounding before clipping.

#### Optional Chrome and Edge extension

1. From the Windows build or installation directory, run
   `& .\tools\register-browser.ps1` in PowerShell as the browser user. It registers
   `org.sunshine3d.video` for Chrome and Edge under HKCU. Repeat after moving the build.
   Use `-Unregister` to remove the registration.
2. Open `chrome://extensions` or `edge://extensions`, enable Developer mode, and use
   **Load unpacked** to select `tools\browser-extension`. Reload existing video tabs.
   After updating the build, reload the extension and the tabs.
3. Start a Host 3D session and play or pause a video. Look for
   `Browser video helper: extension video verified` in the host log. The reported
   `delivery_ms` measures the time from native forwarding to helper verification.
   For a player seen loading, `loading_ms` measures the interval between native
   reports of loading and current frame data. Neither measures presentation time.
   Compare `document`, `player` and `media` to distinguish a new tab from a
   new clip in an existing element. The V3 bridge reports the ID's origin as
   `cause=initial`, `load`, `route` or `source`. A release includes a bounded reason such as
   `document-hidden`, `clipping`, `expired` or `page-event`.
   To exercise fallback, disable the extension and check for accessibility scans.

For Edge InPrivate, enable **Allow in InPrivate** in the profile where you loaded
Sunshine. If a taskbar launch only produces accessibility scans, compare a new
InPrivate window opened from the same profile with **Ctrl+Shift+N**. A browser
test can leave a taskbar action pointing to a temporary user data directory.
That directory has its own extensions and private browsing settings. Check a
new video tab for `extension video verified` in the host log.

The extension reads video layout on HTTP and HTTPS top-level pages. It sends numeric
document, player and clip IDs, viewport size, video rectangles and a timestamp over
[native messaging](https://developer.chrome.com/docs/extensions/develop/concepts/native-messaging).
It sends no URLs, titles, audio or video frames. The service worker checks the active
tab and focused window. A visible player can supply geometry during network loading,
before metadata arrives. An existing element keeps its player ID across media loads.
Each report checks its current layout, including clipping and visibility. A page
hide releases the document. Moving keyboard focus to the address bar leaves a
visible player eligible. The worker validates each document independently so an
outgoing tab's late release cannot cancel the incoming tab's validation. Tab
activation requests a sample immediately and again after 80 ms to cover a late
Windows page event. Existing tabs still require a refresh after extension reload.

The content script observes video element replacement and compares navigation,
current source and stream identity locally. A change can produce a new clip ID
without a load event. Initial source resolution, query parameter ordering, common
tracking parameters and playback timestamps do not rotate a ready ID. Actual
source changes and changes to clip selectors have no debounce interval.
The extension cannot infer a switch that leaves all these signals unchanged.
Hidden previews and empty placeholders do not consume the sixteen candidate slots.
Pages with more than 128 video nodes use accessibility. A temporary loss of
visibility or trustworthy geometry releases the player immediately. Up to five
bounded retries check for recovery even when a paused player emits no events.

On `emptied` or `loadstart`, the player reports clip ID zero. This revokes subtitle
permission and previously packed output while continuous geometry stays usable for
depth. Current frame data gives the clip a fresh positive ID. Subtitle permission
requires capture at or after the host first observed that ready clip. A direct
change of positive ID also retires prior subtitle history if a short load was
coalesced. The native bridge accepts the pinned extension origin, checks its
browser process ancestry and relays bounded reports locally to a message-only window.
No listening network port is required.

When an already ready video drops to metadata only, the extension distinguishes
buffering from a new load. Buffering requires the same resolved source or stream,
route, player and clip, with no seek or pending load. The V3 browser message
keeps the positive clip ID and marks cause 5. The V2 helper records use
`buffering` or `buffering-fullscreen` for that interval. The host can retain an
existing clip context and its depth geometry while suppressing text. Both entry
and recovery retire positioned output. Protection can resume only on pixels
captured at or after the host observed recovery. A buffering report alone cannot
admit an unseen clip.

The helper independently checks the foreground process, client and renderer viewport.
The extension reports physical offsets relative to the top-level viewport. The
V3 browser message includes both the full element and its visible intersection
with the viewport and rectangular overflow containers. The content script clips
each axis against the ancestor's client box before rounding to physical pixels.
The helper uses the same selection and clipping rules as accessibility. It ranks
full elements, then applies the visible-area and strip checks to the winner.
Only a visible rectangle covering the client can claim fullscreen.

Before ranking, the extension checks for an outgoing video still mounted behind
its replacement. A video with current frame data must cover the entire visible
box of the other element. The same covering video must precede that element in
the top document's hit-test stack at the center and all four inset corners.
The extension checks opacity, clipping, masks, filters and blending through the
covering video's ancestors. It keeps both candidates if the evidence disagrees
or either element is absent from a sample. A paused player can be in front.
Changes to layer styles trigger a new sample even when playback is paused.

The extension applies the same visibility check to embedded frames and reports
up to sixteen visible iframe rectangles without reading their contents. For one
ready player overlapping a smaller iframe that extends past just one edge, the
same five hit tests over the intersection can establish that the player covers
it. The exposed strip still goes to the native selector. Uncertain paint order,
transparency and more complex partial overlaps preserve the whole constraint.
The helper compares each frame with the selected player's full element area, so scrolling cannot turn a
smaller sidebar into the winner. A frame meeting the client minimum requires
accessibility verification when it rivals the full player in area or the actual
overlap covers at least five percent of the client. Iframes cannot grant video
authority. A competing-frame diagnostic includes the available dimensions.

In DOM fullscreen the content script measures the top-layer subtree, including
clips within it, and excludes the old page behind it. It samples on the transition,
on the next animation frame and again after 80 ms. A verified monitor-sized client
matching the reported viewport takes precedence over a moving renderer child.
On viewport mismatch the helper withdraws the old rectangle immediately and
rechecks for up to 120 ms before handing off to accessibility.

A visible Chromium rendering child must match the viewport dimensions within two pixels, or
the viewport must match the complete client. The ordinary selection rules below
choose among up to sixteen videos. A new report can interrupt an accessibility walk.
The extension sends heartbeats every 250 ms while active. A release, expired report
(800 ms), foreground change or failed validation retires extension authority.
Embedded players, complex clipping, pinch zoom, missing site permissions and unavailable
extension data use the existing accessibility fallback. Both sources share the host's
capture-time check. Accessibility and legacy reports use eleven-field V1 records.
V2 geometry records append the clip ID as a twelfth field.

#### Accessibility fallback and shared selection

Windowed ROI and true fullscreen use deliberately separate selection rules. Windowed selection
ranks credible IA2-available `<video>` elements by their full element area, including clipped
elements; equal-largest elements remain ambiguous. Its authority is the exact visible intersection
of that video, its available owning document and the foreground browser client. The winning
viewport must occupy at least five percent of the client. After ranking, a second check excludes
a strip of a scrolled player when the visible long side exceeds four times its short side and
less than half the element remains along that short axis. This keeps a 2534×1425 player
eligible through 634 visible rows. A 2182×363 remnant of a 2182×1225
player would otherwise use a grid with 60% padding. A fully visible video with the same wide
aspect remains eligible. The retained-object check uses the same rule. A rejected winner cannot
promote a smaller advert or another full-client clone in an ordinary browser window. The host
uses its usual foreground-client or full-frame fallback until the player is visible again.
Accessibility reports `skipped=clipped-strip` in its diagnostic note. For a verified
extension player below the area or strip limit with no credible embedded alternative,
the helper publishes `no-video` with no geometry and keeps listening for scroll updates.
It logs the full and visible dimensions on entry and resumes at the next eligible
report without a new accessibility scan. Loss of the extension still restores fallback.
Unavailable or fully occluded videos grant no
windowed authority. In an ordinary browser window, a successful unique windowed selection takes
priority even when its video covers the complete client: that coverage alone does not prove the
browser fills the captured output. A current client exactly equal to its physical monitor bounds
instead retains relaxed fullscreen priority, preserving its tolerance of harmless element overscan
and document clipping. The helper rechecks that Win32 monitor/client fact across the census and
retained-object refresh. When windowed selection cannot authorize a viewport, relaxed fullscreen
also remains available as a fallback. In an ordinary window, if the unique largest video's visible
area drops below five percent, only that same video can qualify for this fallback. An available
semantic `<video>` qualifies by covering the complete foreground client.
The element may overscan that client, the available owning document's rectangle may be clipped, and
multiple full-cover Chromium clones do not make fullscreen ambiguous; the helper retains a stable
semantic identity and publishes the client rectangle. Only the foreground browser root is scanned,
so background browser windows and tabs cannot authorize either route. Playback state is not
required, and a paused retained identity remains eligible.

Within the foreground browser window, a confirmed tab selection on the browser root or a
hidden Chromium render widget revokes the previous video. The helper pumps these events
during the normal refresh wait. It discards any in-progress census and forgets the window's
retained objects, since the previous tab can still report its old geometry. Ordinary page controls and unrelated child
visibility changes remain advisory. The helper logs the event type and age at revocation
as a diagnostic note. This measures time since the Windows event, excluding display latency.

For the four most recent established documents the helper keeps child indices from the
browser root to the video, the owning document's depth, both identities and the verified
viewport. These hints expire after ten minutes. On a tab switch it skips the outgoing
document and follows matching paths from a freshly opened foreground root in the same
window, process and client geometry. It checks the live document and video identities,
availability, tag, viewport and fullscreen classification. The search has a 50 ms budget
between provider calls. A foreground or page change during the lookup vetoes the result.
On success the next tick runs immediately and must independently refresh the provisional
selection. The helper publishes that result before auditing the whole page, logging
`returning tab verified` and the age of the switch event. The host still requires fresh
desktop content. A miss takes the ordinary complete census route. A complete negative
census revokes live authority and removes hints for the documents it inspected, including
nested documents. Visiting a page without video preserves paths to other tabs in the same
window. Returning to one of them still requires fresh verification from the foreground root.

When a paused tab stops producing desktop frames, local and streaming Host 3D still check
the last observed browser video against the helper during conversion polling. Losing that
video, changing its identity or rectangle, or expiring its heartbeat requests a conversion
of the retained capture. This retires the old region and any positioned text. Repeated
heartbeats for the same selection do not request work. A new rectangle still requires
desktop content at least as recent as its uninterrupted geometry observation.

Both machine protocol versions preserve that provenance. Verified visible windowed
selection publishes `ok`, while the relaxed full-client selection publishes `ok-fullscreen`.
An authenticated semantic video may lie wholly inside the captured output while its spanning
browser belongs mostly to another monitor. The browser route maps that video independently after
validating the capture extent, handle and identity orientation; the root's nearest-monitor mismatch
alone does not revoke subtitle permission. Native-player and generic foreground routes retain
their monitor requirement and need their whole client on the output, up to the small overhang
described above.
The host never accepts an
`ok-fullscreen` subrectangle as a windowed ROI; it is eligible only after mapping exactly to the
capture. A transition between the two positive status classes starts a new live-detector source
generation even when the semantic IDs and rectangle are otherwise identical.

One complete census can only stage a new machine-mode selection as provisional. It remains
unpublished and Host SBS continues on full-frame V2. The helper starts the next iteration
immediately after staging, without waiting for the normal 100 ms poll. A windowed
selection's retained document and video objects must independently pass the same identity, state,
tag and size checks before the helper emits `ok`. Its client and full video rectangle must remain
unchanged, and the intersection with the current document must equal the exact cached visible
viewport. A changed visible region revokes positioned authority even if the video identity is
unchanged. A fullscreen refresh instead requires the same available retained video identity to
keep covering the unchanged
foreground client; document-rectangle clipping and harmless element overscan changes are not
fullscreen revocations. A failed refresh emits `changed` and requests an immediate new census.
When it failed only because the same available document and video report another element
rectangle for the video, as when a page resizes or moves its player, the helper stages the
selection again from them in that same tick. The next iteration immediately checks for
matching geometry before publishing `ok`. A
complete no-video or windowed ambiguity revokes an existing selection immediately. Foreground
changes are hard vetoes, while unrelated descendant-object churn only requests a coalesced
three-second audit. On the first uncached provider failure, the helper schedules a retry after
100 ms. Repeated failures and other incomplete traversals use a one-second retry. Confirmed
accessibility unavailability retains the 15-second backoff.

A selection that had been established is not forgotten when it is dropped for a foreground or
geometry change or a failed refresh: the helper keeps it, with its retained document and video
objects, for each of the last four browser windows and for at most ten minutes. When such a
window is in front and nothing is selected, the helper asks those objects again before any
census. If they are the same available document and video, it stages the selection from them
with the geometry they have now, exactly as a census stages one: provisional, published only
after the next tick's exact refresh, and followed at once by a census as its audit, which keeps
it, replaces it or revokes it by the rules above. After a foreground change the remembered
objects have one attempt. A census that finds no video to select also forgets what was
remembered for its window. A selection staged again three times in a row without
being established, as on a page whose geometry never rests, is not remembered again: the census
takes over.

When the same page loads a new clip, the established player can briefly lose its bounds
or accessibility state. The helper revokes the old selection immediately. After a failed
poll it retries the player after 20 ms. If a full scan is running, its regular checkpoints
can retry the player while the scan continues. Each retry requires the same foreground
generation, window, process, document and video. If the retained objects stop answering,
the helper can reopen the saved path from the live root for that exact identity.
It recomputes the visible rectangle and independently refreshes the provisional selection
before publishing. The host still requires a fresh frame for the new geometry observation.
The helper logs `same-page player verified` with attempts and elapsed recovery time.
A retry series ends after two seconds or twenty attempts. A page change or complete
negative census vetoes recovery. Partial candidates from the scan remain private.

After a web document and its tags have appeared, the machine-mode census can skip detailed
IA2 queries on childless elements with a confirmed non-document role. Their full bounds
must be valid, below the five percent area threshold and unable to cover the client with
the fullscreen rounding tolerance. The helper still inspects all containers, possible
documents and potential video candidates. Human diagnostics and detailed traces retain
the complete tag listing. The census note counts these exclusions as `small-leaves`.

On a cold Edge renderer the first document can be busy, with no bounds and no children.
The census reads IA2 attributes before checking document geometry so the renderer can expose
its web tree. For busy documents without bounds the machine-mode helper can retry the
same object up to five times at 20 ms intervals across the whole census. Each retry checks
the foreground and walk budget. A changed identity or persistent failure takes the normal
recovery path. The census note reports `document-retries`. Until the real document passes
the normal checks the helper grants no authority.
For a nested document only, Chromium's explicit empty location (`S_FALSE` with nonnegative
dimensions and at least one zero) excludes that subtree if the document is no longer busy
and its identity is stable. This keeps a zero-width iframe from blocking a visible sibling
video without letting hidden videos inherit their parent's viewport. Missing state, failed
calls, changed identities and empty root documents still use the normal retry path.

A census retains its traversal progress for up to 15 seconds instead of restarting at a two-second
prefix of a larger accessibility tree. Approximately every 100 ms, the same scan thread services
foreground events, revalidates the original browser root/process/client, and independently refreshes
any established selection before sending its normal heartbeat. An uncached walk publishes only
`warming` until the complete census and next-tick exact refresh succeed. Foreground changes abort
the census; node, depth, child-count, provider-error and total-lifetime bounds still fail closed.
A page replaces nodes while the walk is on its way to them: a player's clock is a new text node
every second, and the old one answers no query once the walk reaches it. A failed step of a
node's visit is therefore first taken as the node having left the tree. Everything the visit
recorded of it is withdrawn, and the children of its parent are read again and visited before
anything else, which finds the node again if it is still there; nodes queued under a node taken
as gone are dropped the same way. A page also tears a whole part down at once: a node that an
older reading of its parent listed, or whose parent is already queued to be read again, is
dropped without another reading. A parent's children are read again at most four times and a
census does so at most 256 times. Once per census the helper allows 50 ms before the fourth
read to let a busy renderer settle, then checks the foreground and walk budget again.
An unrecoverable provider failure ends the walk immediately. In particular, a failed reread
of an already visited parent invalidates the walk. Restarting at its parent could silently
skip the subtree because the original visit already recorded the identifier.
A node is visited once by its own IAccessible2 identifier as well as by its object: read again
from its parent, a node does not always come back as the object it was.
At the end of the walk every video candidate must still answer under its own identity, and one
identifier is one video: an element the page replaced during the walk was met twice, and the one
that has left the tree is not a second video. `video-dom-info
--machine --trace` writes one line per census to stderr: how it ended, how many nodes had left
the tree, and the source line and parent of each step that failed. In `--machine` mode a census that publishes no video
(`incomplete`, `no-video`, `ambiguous` and the like) also writes a `SUNSHINE_VIDEO_DOM_NOTE` line: how it ended, the
statuses, the source lines of failed steps and the chosen video's rectangle against the window's. The note carries no
sequence or authority; the host logs it as `Browser video helper:` and otherwise ignores it. One cause is sent once,
and again every 30 seconds while it lasts.
Heartbeats have no separate timer thread: a blocked accessibility call still stops them and remains
subject to the host's existing watchdog. The helper ends by itself when a record can no longer be
written, which is within a heartbeat of its host ending in any way; the host's kill-on-close job
is the other guard against a helper that outlives it.

Both authority sources are currently Desktop-Duplication-only. WGC does not expose an equivalent of
`LastPresentTime` that separates desktop content from cursor-only compositor frames, so a missing
content timestamp selects ordinary full-frame V2 instead of claiming a false match.
This also applies to a text game whose helper is running. The helper alone cannot
authorize a mask on a frame without a desktop content timestamp. If the capture
thread cannot switch to the input desktop and duplication reports access denied,
the display reopen loop retries Desktop Duplication. Otherwise a transient desktop
switch could select WGC for the rest of the session. A session's first open and the
encoder check have no such loop: they retry Desktop Duplication twice, 200 ms apart,
and then open WGC, so that a session can still start while the desktop stays refused.

Repeated early Desktop Duplication failures that no display change explains also select WGC.
A display change explains a failure while the attempt was open, before the next attempt ends,
or within three seconds before the failure, because one topology change can defeat several
duplications in a row after its only notification. The selection ends at the next display
change, when Desktop Duplication is tried again: the capture loop ends the WGC attempt itself,
because WGC keeps running through a change that leaves its own output alone. A Desktop
Duplication open that fails on a display it has captured before is the same kind of
selection and ends the same way. A display that never opened as Desktop Duplication stays
on WGC.

With diagnostics enabled, `DDup acquisition` counts desktop pictures, extra desktop
updates accumulated by DXGI, pointer-only acquisitions and timeouts before filtering.
Compare these rates with the encoder's new-content rate over a stable interval.
An accumulated update can reflect the requested pacing or a late acquisition.
These counters cannot establish how often the game called Present.

Immediately before attribution, the host also rechecks that the helper HWND still exists, remains
the foreground root window, and still belongs to the reported process. This cheap Win32 guard
closes the helper-heartbeat gap on Alt-Tab, close, and HWND reuse without putting COM on the stream.

After exact frame attribution, DAV2 and text mask preprocessing sample the selected rectangle directly
from the full matched source with one exact integer source offset. Resize, center, and history
coordinates remain ROI-local. Arbitrary
source aspect ratios use the centered integer contain-fit described above, with edge-replicated
padding excluded from analysis. No ordinary live ROI allocation or copy is submitted. Dump 3D alone
may reconstruct the exact completed ROI as a same-format `CopySubresourceRegion` artifact after
production timing has closed; failure rejects that dump without changing the live route. The
original full color texture also remains the renderer source. The ordinary Base ROI field is
mapped back at its physical pixel scale, with the outside-only slope collar described above, and the
desktop beyond that collar is exactly at zero parallax. Separately, the host grants the helper's
true-fullscreen authority only when its foreground-client rectangle maps exactly to the capture;
that case is canonical full-frame V2. The generic foreground-client route follows the same
canonicalization whenever its selected analysis source equals the capture, without claiming
Chromium semantic authority. Missing, stale or ambiguous selection, non-identity rotation, spanning,
off-monitor beyond the small overhang described above, mismatched geometry, or unauthenticated
tensor/source-region geometry selects
ordinary full-frame V2 rather than a guessed ROI; an internal V2 authentication failure
remains fail-closed flat.

The host separately tracks the newest helper heartbeat and the beginning of the current exact
`{HWND, process, document, video, rectangle}` run. The heartbeat must be fresh when the converter
retains the matched color source, and the uninterrupted geometry run must have begun no later than
the source frame's content timestamp. Identical later heartbeats therefore preserve a video border
through pause, but a changed identity or rectangle cannot be attached retroactively to older
pixels. The run-begin timestamp is part of both the live authority epoch and the matched slot, so
an A-to-B-to-A helper sequence cannot revive authority captured under the first A. Desktop
Duplication can supply the desktop on the first pointer-only acquisition after a display
restart. Capture uses that bitmap for presentation and leaves the content time and damage
history unset until a desktop present arrives. `LastPresentTime` supplies the content time.
A later cursor-only update cannot make old desktop pixels appear new. This proves causal ordering and
bounded liveness, not simultaneous compositor geometry: WinEvent delivery can still lag the pixels
by a short interval. Rendering must never combine the latest browser rectangle with an older
completed depth frame. If the helper becomes unavailable, the ordinary full-frame V2 path
continues unchanged.

The foreground-client observer applies the same causal rule without a helper heartbeat. It records
the start of each uninterrupted exact `{root HWND, process, client rectangle, selected content
HWND, selected content rectangle}` run. A newly focused, moved, resized, or structurally changed
client cannot authorize content presented before that run began; the Desktop
Duplication content timestamp must be at least as new as the run. The root and geometry must still
be current when bound. This one-observation continuity gate prevents an Alt-Tab or window move from
attaching new geometry to old pixels while avoiding a blocking drain or second capture. The current
root/client is also sampled while inference is busy. Every ROI matched slot carries that exact live
observation generation: focus, move, resize, desktop focus, and monitor changes revoke older pending
completions and cached ROI output before warp or dump. A pure translation may reuse the DAV2
analysis history for a newly authorized source at the new position.

During the native USER32 interactive move/size loop, Host SBS withdraws window-region authority and
continues full-source 3D for the current captured display instead of chasing a moving client
rectangle. DAV2, the raw-depth range EMA, the V2 camera and geometry production
retain their normal full-frame behavior. The optional subtitle branch is suppressed as described
above, so moving desktop text cannot acquire or age subtitle authority and the current Base field is
rendered without text protection. Temporary suppression freezes subtitle memory only while
the current modal root identity and its registered-player or browser evidence continue to match the
already eligible video context; lost video authority selects hard disable. Semantic retention grants
no positioned ROI or glyph-rendering authority. An explicitly armed
Dump 3D request overrides temporary suppression, but cannot override hard context disable.
When the loop ends, ordinary foreground causality must authorize a new matched capture before the
matched-domain transition can submit a new ROI. Output may briefly be identity while that exact
ROI completion is pending. This covers standard caption dragging, border
resizing, and borderless applications that delegate native hit-testing to USER32. For fully custom
applications that animate themselves with `SetWindowPos`, a copied desktop image that still
predates a newly observed same-size position is submitted through full-source V2 rather than
waiting indefinitely for another desktop content presentation. A later causally matched image may
re-enter the ROI while preserving position-independent analysis history.
WGC has no desktop-content timestamp and remains ineligible for ROI authority; it observes only the
lightweight USER32 `GUI_INMOVESIZE` advisory needed for this subtitle-work suppression and performs
no DWM/client geometry mapping on that path.

## Dump 3D and evaluation

The client also exposes Dump 3D in Game 3D. That provider uses a separate
[native-game diagnostic package](reshade-sbs.md#dump-3d-diagnostics) containing the add-on's
actual inputs and SL/NGX observations; the AI-specific schema and authentication below do not
apply to it. A Game request never initializes the AI estimator to manufacture a dump.

Dump 3D records one matched current-contract frame: source/model/public raw-model evidence,
authenticated analysis-region placement, the V2 geometry chain and inverse map, the depth-health
state, packed SBS and, when text protection is active, the identity (SCT6),
the band and the exact rendered source. Those artifacts have
exact typed dimensions, byte counts and
SHA-256 bindings; a partial tuple cannot publish. `model_input.f32` is the fused model's sole high input and `raw_depth.f32` is its sole
high `refined_depth` output. Packages separately bind embedded DAV2 provenance and composite runtime provenance. The
reader accepts only the current schema and identities. Retired packages, including those of the
line-and-rectangle chain, are not replayed or reinterpreted.

An explicit dump submits every GPU artifact to a single ordered D3D11 staging batch and terminates
that batch with one event query. The render thread never flushes or waits for it: later conversions
poll with `DONOTFLUSH`, map only after completion with `DO_NOT_WAIT`, and then hand CPU-owned bytes
to the process publication worker. Because every copy precedes the event and all later live writes
follow it on the same immediate context, the package remains one exact matched frame. Only one GPU
batch or CPU publication may be pending per session. Once the event is ready, CPU collection is
resumable: each conversion copies at most 64 MiB, uses at most eight maps, and observes a 2 ms turn
budget (with a one-row progress exception for a texture row wider than the byte budget). Every map
is released in the same callback and publication begins only after all slices are complete. Dump 3D
is an explicit diagnostic action, so the larger chunks intentionally trade capture cadence for much
fewer collection polls and simpler observation. Logs report GPU-ready age, cumulative CPU collection
time, poll count, and wall time. While Host SBS remains active, the pending batch owns the retained-
source conversion poll so even a completely static desktop receives every later callback. If the
session ends or changes mode first, its unpublished diagnostic batch is cancelled at teardown
instead of making teardown wait for the GPU.

Use `.f32` artifacts for quantitative comparisons. The package does not store redundant scalar/heat
preview PNGs or per-field shape sidecars; dimensions and warp-map semantics are authenticated in
the manifest, while `model_input_shape.json` remains calibrated preprocess authority. Generate
verified diagnostic previews on demand, outside the atomic package, with
`tools/sbsbench/generate_dump_previews.py`. Independently stretched previews can hide scale
differences and are diagnostic only. The supported commands, metrics, and baseline policy live in
[the sbsbench guide](../tools/sbsbench/README.md).

Whole-clip evaluation authenticates the raw contract, shape sidecar, and files before consulting
editable results metadata, then recomputes the grid class from producer identity and raw shape. An
authenticated high grid requires explicit composite provenance and exact schema-2 fused diagnostics
for the complete clip set; it cannot be relabelled unsupported or abstaining to make that evidence
optional. Strict dump and sequence readers recompute the full-source or window profile and
its exact content coordinates. A portrait window on a landscape capture can use a portrait
profile. A transposed grid that disagrees with the selected domain fails authentication.

## Known limitations

- DAV2 is a relative monocular model. Framing and surrounding context can change its raw depth;
  windowed and fullscreen versions of the same content are not guaranteed to be affine-equivalent.
- Single-frame warping has no observation of newly exposed background. Strong foreground cliffs
  therefore require a visible geometry compromise unless temporal or synthesized fill is added.
- The ROI route uses at most one current-output region. Chromium accessibility exposes a semantic
  element box, not exact composited visibility. When that route is unavailable, the generic
  foreground-client route analyzes either its high-confidence structural content child or the
  complete client. Single-surface/custom-drawn chrome, overlays inside the selected content child,
  and ambiguous layouts remain included. It does not classify applications or reconstruct pixels
  hidden by other windows. Shell, desktop, invalid, stale, spanning and background-window
  rectangles, and one more than a fiftieth of whose width or height is off the monitor, do not
  authorize an ROI. A window that owns the dialog in front of it keeps its ROI only while that
  dialog lies wholly on its client; an unowned window of the same application is its own root.
- The [text mask](#text-mask) runs only for the calibrated live fields the contract lists. For
  any other fitted tensor the mask network does not run and no text is protected.
- The mask network reads the whole analysed picture at the trained shape nearest its own. Without a
  matched Chromium-video or foreground-client picture ROI that is the full screen, so a subtitle of
  a small embedded video is read at a correspondingly small size.
- A pixel is protected exactly when the mask marks it. The mask is a learned estimate and the host
  adds no rule of its own: there is no text recognition, no language or colour rule and no check
  that marked text is dialogue. Text the mask misses gets no protection, and a scene pixel it marks
  can receive a group target. A logo outside the model's supported corners may be missed.
- Groups can merge or split as the matte changes. Each retained group has one target.
- Deterministic synthetic fixtures and native GPU sequences establish bounded implementation
  behavior; they do not measure the real-video distribution or a production false-positive rate.
  HDR, fades, stylized subtitles, false positives, cross-GPU timing, and Galaxy XR visual acceptance
  still require real-video qualification. Host SBS does not reconstruct unoccluded video behind the
  subtitle.
- Unsupported model or fitted-tensor setup is rejected before Host SBS starts. A bad per-frame
  shader/state/field identity renders that current frame flat rather than attempting a best-effort
  geometry fallback.
