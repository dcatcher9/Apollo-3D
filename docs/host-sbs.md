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
current desktop without resizing the stream. A [text game](reshade-sbs.md#text-games) and a
[game without 3D of its own](reshade-sbs.md#a-game-without-3d-of-its-own) are converted by this
pipeline there. The `local_ar_mode` setting selects this source only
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
    CALM["Calmed depth, cut test, range of the scene"]
    SHAPE["Layout, surface relief and fitted tilt"]
    LIMIT["Redistribute steep slopes, extend outlines and close narrow gaps"]
    PLACE["Shared displacement to reduce exposed gaps"]
    EYES["One slope-limited field per eye"]
    LOOKUP["Exact lookup, at most 14 reads"]
    LETTERS["Letters: one flat piece per text"]
    COLOR["Native scene samples weighted by visible coverage"]
    ENCODE["Packed SBS and NVENC"]

    CAPTURE --> MATCH --> DOMAIN --> PREPROCESS --> DAV2
    REGION -. optional authority .-> MATCH
    DAV2 --> CALM --> SHAPE --> LIMIT --> PLACE --> EYES --> LOOKUP
    CAPTURE -. current-ready infer work .-> MASKNET --> TEXTPLANE
    GAME["Game 3D helper coverage"] --> TEXTPLANE
    TEXTPLANE --> LETTERS
    LIMIT -. depth under the letters .-> LETTERS
    CAPTURE --> COLOR
    LOOKUP --> COLOR --> ENCODE
    LETTERS --> COLOR
```

Host 3D, Game 3D text games and Convert Video use one scene renderer. Live Game 3D can
separate [visible game text](#game-text-layers) around that renderer. The text network
or game helper supplies a matte. The GPU validates the matte against the current source,
groups its ink into texts, and gives each text one depth and one place. The ordinary draw samples
the original source colour for the scene and lays the [letters](#letters) over it, including on
the P010 MRT route.

The producer's Base, its two companions (the eye fields and the shown rows) and ParallaxState stay
immutable. Depth reuse observes new text against the retained depth. Repeating an already packed
frame runs no new draw. An unavailable or unauthorized matte leaves the scene intact, with its text
in it. Invalid depth still renders flat. Only the letters' own memory of the last texts passes from
one draw to the next.

`pass_t` in `src/platform/windows/host_sbs_pipeline.h` owns shader preparation, constants
and group storage per converter. Capture, presentation, encoding, file I/O and timing stay
with their callers. ReShade games that export a finished stereo pair bypass this pass.

## Authenticated production contract

`tools/sbsbench/contracts/depth-coordinate-v2-v1.json` is the machine-readable authority. Its schema,
tag and digests are in the generated `src/generated/depth_coordinate_v2_contract.h`. It binds the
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
| `preprocess` | 2 | `4a6027c1e6bca33cbe215b0f3ccc3858b5b226293a744cf96b971c85d9903427` |
| `parallax_v2_producer` | 40 | `df94d24c133c252623d22b2a7f04b767079841bd4172ab94a6846c619257444a` |
| `parallax_v2_live_renderer` | 3 | `750c232331628a9d314be77d5b56ea55f4c59752def3119361d7c95299649180` |
<!-- END GENERATED HOST SBS SHADER CLOSURES -->

The contract admits the following production calibration:

| Property | Production value |
|---|---|
| Calibrated depth estimator | Depth Anything V2 Small FP16 |
| Calibrated model key | `depth_anything_v2_fp16` |
| Production composite | `prod_dav2_zipdepth_c2x_high_opset18` |
| Internal DAV2 output shapes | 12 landscape shapes, their portrait transposes and one square in [Authenticated resolution fitting](#authenticated-resolution-fitting). The [Q1920 hybrid](host-sbs-prod-zipdepth-convex2x.md#q1920) resizes the fused image to a patch-aligned 0.6875× ViT input. |
| Fused public/analysis/live shapes | Exactly twice each internal width and height |
| Shift of one eye | at most `0.18` of the picture's width |
| Horizontal slope per cell | `1.0` on the covered side, `0.5` on the uncovered side |
| Two rows of an eye's field | linear projection, with separate colour samples across large steps |
| [Depth setting](#depth-setting) | In front `0` to `12.0`, Behind `0` to `3.1`, together at most `12.0` |

The embedded DAV2 bytes and calibration, composite ONNX bytes, ZipDepth checkpoint, engine recipe,
preprocessing profile and shader closure, internal/public tensor relation, ordered producer closure,
state layout, and renderer closure must also authenticate. The fused engine has one FP32 high-grid
input and one FP32 high-grid output. A bilinear resize supplies the internal DAV2 input and
the coarse DAV2 output never crosses the engine boundary. The same high output owns the
depth passes, their temporal history and publication. Live
Host SBS using Sunshine depth, production Web UI conversion, and the maintained benchmark harness require this pinned
composite. A missing, non-regular, unreadable, or hash-mismatched asset fails flat; no raw DAV2
runtime is selected. There is no supported Host SBS model selector.

## Depth formula

The depth formula is the sole production Host SBS geometry. There is no switch between formulas and
no configuration beside the depth setting. Game 3D keeps the depth its game supplies.

### From the network's depth to a shift

`src/host_sbs/depth_field.h` runs the depth passes: the finished network depth goes in, three
fields and one state record come out. It has no other input than the depth, the picture the
network saw, the picture's time and the [depth setting](#depth-setting). The constants stand in
the shaders named here, each of which says at its head what it does.

`B = In front + Behind` and `P = Behind`, both in percent of the picture's width between the two eyes.
The scene span is `D = 6 tanh(B / 6.9)`. Relief has its own response
`V = B (0.5 + 2.4 / sqrt(1 + B²))`. The shader works per unit of strength, so
`r = D/B` and `v = V/B` use the limits `1/1.15` and `2.9` at zero. Both rates
come from `include/scene_depth.hlsl`.

1. **Calm** (`depth_field_range_cs.hlsl`). The network depth and picture have
   one shared history. A cut takes the new observation immediately. A non-finite
   depth keeps its previous value within a scene and starts at zero on a cut.
   Finite values stay in 0..50. The slow response is
   `a₀ = 1 − exp(−elapsed / 0.4 s)`. Each 4 × 4 tile keeps its grey value and
   one signed residual (observed minus kept depth before the update). A cut
   sets the residual to zero. Only a new observation advances this shared
   state. Reprojecting at a new strength leaves the estimate and clock alone.

   A 32 × 32 block compares the kept picture with the current picture by
   correlations of neighbouring greys about the two local means. Uncorrelated
   grain up to about 5 levels, black bars and isolated high contrast details
   carry little weight. A smooth moving surface can change its mean grey
   and keep its texture. Combine a bounded correlation loss and the change
   of mean, discounting both small fluctuations and strong light changes.
   Pool the result over 5 × 5 blocks with separable weights [1, 4, 6, 4, 1]/16.
   The screen-wide match score belongs to cut detection. It cannot switch
   local motion response on or off.

   On a grid spaced eight cells apart, divide the magnitude of the mean
   signed depth step over 24 × 24 cells by 0.2 times the scene scale N to
   get `d`. The ratio of that magnitude to the mean of the unsigned tile
   maxima is the agreement `c` in [0, 1]. For picture evidence `p` pooled
   above and structural loss `s`, use one local response
   `d + s + c (smoothstep(0.5, 1, c) saturate(g d) + g p)`,
   where `g = 0.2 / 0.025 − 1`. A coherent change can therefore follow at
   0.025 N. Limit the extra depth term before interpolation to keep a large
   step from forcing an immediate update in a neighbouring tile.

   Interpolate the response to each 4 × 4 tile and apply the quintic
   smoothstep. The larger of this and the fine grey and depth response
   gives a fraction `a` between `a₀` and 1. This updates the tile grey.

   Moving texture can coincide with a transient shift of the entire surface
   in model depth. At each response point collect 5 × 5 tiles spaced 16 cells
   apart. Fade their weight from one to zero between 0.05 N and 0.1 N for
   the larger of the kept depth difference and the tile's maximum change.
   Let `m` and `V` be the weighted mean and variance of signed tile changes
   and `p₀` the weighted mean previous residual. The previous residual fades
   out for tile maxima between 0.1 N and 0.2 N to discard occlusion history.
   Estimate the transient as
   `m smoothstep(4, 8, total weight) smoothstep(1, 2, m² / F)`,
   with `F = max((0.025 N)², 64 V + 4 max(0, m p₀))`.
   Local variation and sustained motion in the same direction both reduce it.

   Interpolate this estimate at each cell on the 3 × 3 surrounding response
   points with a tent of radius 1.5 grid steps. Weight by agreement between
   current depth and estimated surface depth using the same 0.05–0.1 N fade.
   Call the result `b`. For signed change `δ`, advance by
   `a δ − (a − a₀) b max(saturate(δ b / max(b², 10⁻⁵)), smoothstep(0.05 N, 0.2 N, |δ|))`.
   This slows the shared fluctuation while retaining local relief. At a
   newly covered cell the current surface can supply the correction even
   if the old surface lay on the opposite side. Camera, shape, placement
   and both eyes receive the same updated depth. Warp has no history.

2. **Cut** (`depth_field_cut_cs.hlsl`). The picture itself decides, not the depth, on about
   48 x 27 points. More than 0.3 of the picture finds no similar piece within five points of the
   picture before; this share and the change of the colours are both more than 1.5 times what they
   were in the last 0.3 s; and the pictures differ by more than 5 of 255 on average. A cut resets
   the calming and the range in the same picture. A cut to black starts with the same
   neutral range as a black first frame. The state counts the cuts, and the
   [letters](#letters) follow that count.
3. **Range** (`depth_field_range_cs.hlsl`). One fixed stereo camera: `t = (depth - F) / N`.
   The far and the near tail are the means of the farthest and the nearest 5 % of every fourth
   cell each way; black points say nothing about a scene and are left out. `F` is the far tail and
   `N = max(2.5, sqrt(4 (near - F)))`, so a scene with more range gets nearer near things, but
   only with the root of it. The page factor `a` falls to 0 on a picture without depth of its own,
   such as a document, and is 1 in every real scene. All three follow over one second and jump at
   a cut.
4. **Layout** (`depth_field_shape_cs.hlsl`). Use `y = t - 0.32 sin(2 pi t) / (2 pi)`
   between zero and one. Continue with slope 0.68 beyond both ends. The middle of a
   scene gets about a third more depth and its two ends about a third less.
5. **Shapes** (`depth_field_shape_cs.hlsl`). A correction `c`, [solved](#one-solver) over the whole
   picture on every second cell, makes weak slopes inside surfaces stronger, sideways and up and
   down alike. Slopes and outline statistics use a triangular filter along each axis. Two
   eleven-place means give the weights 1 through 11 and back to 1, divided by 121. Pairing adjacent
   weights in each bilinear sample uses eleven reads and avoids gaps that can reverse fine detail.
   For slopes, multiply each tap by the product of the surface shares sampled along
   that direction up to and including the tap. Accumulate the two directions independently
   and normalise by the surviving weight, which always includes the centre. This keeps
   the slope of a foreground surface from crossing its outline onto a stationary wall.
   The outline statistics use the original triangular weights.
   On a broad convex surface the steeper sides can otherwise gain more depth than the shallow
   middle. To carry relief across the middle, the solver's interior weight towards zero is
   `min(1, 0.01 + (s / 0.004)²) / 20²`, where `s` is the length of the curved part of the smoothed slope below.
   The small minimum anchors flat areas. Full weight from half that slope on would let wide
   surfaces sway less, but dig a trench twice as deep around a small bump. Outlines keep their
   full weight on both sides.
   A sloping plane has a constant gradient. A curved surface can also slope
   the same way everywhere. Measure how the gradient changes in both directions
   to distinguish the two. Take second differences from adjacent slope samples,
   weighting each difference by the product of the two surface shares. The mixed
   entry averages the change of the down step across and the change of the right
   step down. Weight it by the connecting left and upper shares as well.

   On each sample let `H` denote this symmetric matrix times `10 / 0.016`,
   using half the reach of the solve. A sharp break is weak evidence of curvature
   on either side, so take `B = H exp(−4 ‖H‖²)` using the Frobenius norm. Store the
   three independent entries of `BᵀB` in the outline buffer. Average over 2 × 2
   samples, then eleven adjacent positions and the triangular filter along each
   axis. Call the resulting matrix `Q`.

   For a smoothed gradient `g`, use the curved component
   `v = Q (Q + r I)⁻¹ g`, where
   `r = (max(|g| / 0.016, 1/20) / 16)² + trace(Q) / 4`.
   The first term sets a minimum and requires stronger evidence on a steep slope.
   The second limits the response when changes are spread across directions.
   A direction with energy `e` gets the fraction `e / (e + r)`. Both vanish on an
   ideal plane. A straight tilt along a curved surface does not raise the gain's
   input or tighten the tie in the curved direction. Use `v` at link midpoints
   for the requested extra step and gain, and at cell centres for the tie.

   The requested extra gradient before outline weighting is
   `(G − 1) v / (1 + (G − 1) |v| / L)` with `G = 12`,
   `S = 0.016` and `L = S (ln G − 1 + 1/G)`. Its magnitude grows continuously
   towards the peak of the earlier response `S ln(1 + G |v| / S) − |v|`.
   The same bound and the same initial gain now apply without a falling
   branch, a hard cutoff or a division by the local slope.
   To limit changes in strong relief as objects move, the magnitude of
   `c` becomes `0.125 ln(1 + |c| / 0.125)`, keeping its sign. The correction fades in at the far end.
   For base layout `y` above one, compress the excess to
   `0.3 ln(1 + (y - 1) / 0.3)` and add one. Combine the resulting base and
   signed correction as `z = r y + v c`. Above `s = r max(1,y)`, replace
   the excess `z - s` by `0.4 r ln(1 + (z - s) / (0.4 r))`.
6. **Fitted tilt** (`depth_field_shape_cs.hlsl`). For corresponding endpoints, the
   left width minus the right width equals the change in disparity across the span.
   Even a small slope can accumulate a large width difference. A sloping plane needs
   that difference. An estimate biased towards one side of a curved surface can
   exaggerate it. Use one fit for all widths.

   Fit scaled depth `u = depth / N` and layout `z` against horizontal position
   `x` in **depth cells**. The fit uses every column and one row per pair of
   depth rows. Sample the calmed depth and the coarser relief solution at the
   same location, centred on the column and halfway between the two rows.
   This keeps adjacent columns of a thin feature distinct. Weight each sample by
   the product of the intervening link weights in its direction. For a change
   `h = |Δu|`, the link passes `(1 - smoothstep(0.03, 0.07, h)) exp(-h / 0.3)`.
   An outline can stop the fit even when the depth beyond a gap matches.

   Write `S` for weighted central sums and `M` for total weight. The fraction of
   depth variance explained by the fit is `R² = Sxu² / (Sxx Suu)`, clamped to
   [0, 1]. Floor `Sxx` at `10⁻¹²` and the product in the denominator at `10⁻²⁰`
   so that constant depth gives zero. Let `W` be the picture width in depth cells
   and `b = 1 + 2 floor(3 W / 200)`. The triangular filter in step 8 has variance
   `(b² - 1) / 6` in depth-cell units. Compare the horizontal variance of the
   samples to this support. The residual is
   `ρ = 1 - R² saturate(6 Sxx / ((b² - 1) M))`. The shader floors the denominator
   at `10⁻¹²`. A well-supported plane keeps its full tilt. A short straight span
   gives less evidence for its tilt.

   The fitted layout slope is `p = Sxz / Sxx`. The corresponding change in
   one eye's shift per cell is `q = p B a W / 200`.
   Retain `p' = p / sqrt(1 + 2 ρ (q / 0.04)²)`. At fixed support and fit quality,
   the response to increasing slope stays monotone.

   A second scan integrates the mean of `p - p'` at each pair of endpoints,
   signed in the direction of travel. At each point take the weighted mean of
   those accumulated offsets to the other points, using the fit weights. Smooth
   just the signed offset up and down each column with link weight
   `(1 - smoothstep(0.03, 0.07, h)) exp(-1/b - h/0.03)`. Count the centre once.
   Store the correction and depth of the even column in `xy` and its odd
   neighbour in `zw`. The vertical scan stops transmission between the two
   packed columns. For each output cell, select its own column and interpolate
   only between the two bracketing rows, dividing each linear weight by
   `0.01 + |u_sample - u_cell|` and renormalising. Add the offset to `z` with
   weight `smoothstep(0, 0.3 r, z)`. A constant tilt correction has zero curvature,
   but varying support, smoothing and the fade can still change local relief.
7. **Shift.** Below `t₀ = 0.02 r`, replace `z` by `t₀ exp((z - t₀) / t₀)` to
   keep the far tail within **Behind**. The disparity in percent for both eyes
   is `d = (B z - P) a`.
   The shift for one eye is `d / 200` as a share of picture width, bounded
   by the renderer's shift limit.
8. **Redistribute steep slopes** (`depth_field_scale_cs.hlsl`). For each cell
   compare its shift `s` with its two horizontal neighbours. For each difference
   `j = W (s - s_neighbour)`, sum the excess
   `(1 - smoothstep(0.6, 1.2, |j|)) (j - clamp(j, -0.125, 0.125)) / W`.
   Gentle slopes and sharp outlines exert no force. Filter that sum along both
   axes with the triangular weights `(b - |k|) / b²` for `|k| < b`, reflecting
   at picture edges. Multiply by `-b²` to obtain the driving term `t`.

   For each input shift compute the distance to the nearer end of
   `[max(-0.18, -P a / 200), 0.18]`. Bound each coefficient in magnitude by
   the minimum of those distances over its filter footprint and by
   `0.125 b / (2 W)`. Start the coefficients at zero. On each row take twelve
   steps of `c[x] = (c_old[x-b] + c_old[x+b] + t[x]) / 3` with reflected
   indices, clamping to the symmetric bounds at every step. The iteration
   contracts by at most 2/3 per step. Filter the result with the same two axes
   and add it to the shift. This smooth correction reduces excessive horizontal
   slope without imposing a hard slope limit. The [outline pass](#limits-at-outlines)
   takes this adjusted field (`spread`) and publishes `Base`.

When fewer than half the sampled depths are finite the picture publishes `authorised = 0`
and is drawn flat. The depth-health record counts it. The range, picture and cut counts
and the depth owner's clock stay unchanged. The next valid picture starts a fresh history.

### Placement from missing coverage

A source point has shared displacement `(m,n)` in depth cells and an opposite
horizontal shift in each eye. Before the final eye constraints the two horizontal
positions are `x + m ± W Base` and the height is `y + n`. Shared movement changes
where a surface appears and how much space it occupies. The opposite shifts give
it disparity. Only a gap in the projected coverage drives shared movement.
If the projection leaves no gaps anywhere, zero displacement solves both axes.
A surface can still expand or contract as the solver distributes a nearby gap.

- **Measure the opening.** `depth_field_pull_cs.hlsl` traces both projected
  eyes along each row before shared placement, joining
  neighbours whose shifts differ by at most 0.6 cells. Each disconnected end
  extends half a cell. Assign the remaining gap to the first crossing in source
  order in that eye. For each subsequent crossing of that same exposed end,
  use the intervening link's outline weight as an upper bound on the exposed
  fraction. Multiply the remaining width by the smallest such bound, or by
  one when there are no other crossings. The owning link receives its own
  outline weight only in the placement equation below.
- **Limit the request.** Measure a gap and an occluder symmetrically.
  For each radius `r = 1, 2, 4, ...`
  with a complete window on both sides, find the largest one-eye shift in each
  window. The smaller of these two maxima minus the centre shift, floored at zero,
  is the depth `h` of the gap. Negating the shifts gives the occluder height `k`.
  The span between opposing peaks is at most `L = 2r-1` cells. Compare both sides'
  demand against one quarter of the gap and one half of the occluder width.
  The budget is the maximum of `(2h / (0.25 L))^4 + (2k / L)^4` over these radii
  and the four cells on each side of the link. The share is
  `(1 + budget + (D/6)^4)^(-1/4)`. This keeps support independent of any depth
  threshold. Multiply the total exposed width assigned to the link by this share
  and cap it at the absolute one-eye shift jump. Call the result `g`.
- **Balance closure against movement.** On an outline let `x = m_left - m_right`.
  The cost `((g - x)² + x²) / 2` penalises the remaining opening and relative
  translation equally. An isolated outline therefore asks for `x = g/2`. The
  surrounding surfaces and their anchors determine how much it actually gets.
  Per-eye slope limits handle the remaining stretch.
- **Preserve shape.** On a smooth surface of firmness `f`, the displacement
  `u = (m,n)` costs
  `f (‖∇u‖² + (∂x m - ∂y n)² + (∂y m + ∂x n)²) / 2`.
  The first term resists changes in size and orientation. The others penalise
  unequal scale and shear. Near surfaces are firmer. For one-eye shift `s`,
  nearness is `p = saturate((s + P a / 200) / (0.0044 max(D, 0.1)))`.
  With maximum nearness `p_max` in the picture, use
  `f = ((1 - p_max)² + 0.05) / ((1 - p)² + 0.05)`.

  Holding one component fixed gives target gradients
  `∇m = (∂y n, -∂x n) / 2` and `∇n = (-∂y m, ∂x m) / 2`.
  On each horizontal link let `o = smoothstep(0.6, 1.2, jump)` with the absolute
  jump in cells, and `A = (1 - o)` times the mean endpoint firmness. For target
  `t` of `∂x m`, the horizontal equation uses weight `2 (A + o)` and step
  `(A t - o g / 2) / (A + o)`. Its vertical links use weight `2 A` with the
  corresponding vertical jump. A negative target can compress a continuous
  surface. There is no separate outward force at the picture sides.
- **Couple the axes.** `depth_field_height_cs.hlsl` averages firmness and shift
  in four-by-four blocks. Start with zero vertical displacement and zero
  derivative targets. Solve for `m` from the gaps. Then make two corrections,
  each using both fields from the preceding solution of this picture. For each
  derivative average the available adjacent differences divided by four.
  Weight each difference by `1 - smoothstep(0.6, 1.2, |Δshift| / 4)` using
  pooled shifts in cells. This reduces the transfer of scale across outlines.
  The vertical solve itself keeps positive links of mean pooled firmness.
  Both axes take their targets from the same derivative estimates. In the
  first correction the horizontal targets are still zero, so the solver can
  reuse its initial horizontal equations. Refine `m` at half and full resolution.
  This finite solve reduces anisotropy without guaranteeing exact similarity.

Both axes use the same boundary condition for the normal component of the shared
displacement. For firmness `f > 0`, reach `R` in the current grid's cells and
`b` the sum of the two visible edge weights on this cell, compute the following
coefficient for a spring towards zero displacement.

    a = sqrt(f) / R² + b * FAR_SOFTNESS * max(1/f - 1, 0) / R

The vertical equation adds `a` to the diagonal. The horizontal equation doubles
both its link weights and its spring, adding `2 a`. The first term anchors every
cell. The second models a continuation of the
displacement outside the solved domain. An exponential decay with length `R`
contributes a boundary spring proportional to `1/R`. Its chosen weight uses
the relative compliance of the surface. A surface with unit firmness has a
free end. A more compliant surface returns towards its original position more
strongly. `FAR_SOFTNESS` is 0.05. The reach is 300 cells on the horizontal grid
and 75 four-cell steps on the vertical grid. A one-cell axis
receives both weights. The producer's 64-byte picture buffer at b0 ends with the
matched picture's four margins in analysis-relative units. Recover integer source
edges before subtracting the analysis origin. Translation alone leaves the margins
unchanged. A new inset on a reused depth triggers the existing placement remap.
Each margin moves the corresponding spring inwards from the outermost grid centre.
Split its weight linearly across adjacent cells. Missing bounds or a zero inset
leave that spring at the grid edge. This affects shared displacement on both axes.
Even at zero shared displacement a horizontal eye shift can cross the frame.

The shared scene passes own temporal filtering and cut detection. Placement uses
only the current depth field, its range and the requested settings. The final vertical solution maps each source row knot to
its displaced height. Bisect the ordered grid indices to bracket the output row,
invert the segment by linear interpolation, then clamp to the source. The end
segments extend the nearest displacement. A local fold can give multiple possible
origins. The bracket selects one and cannot recover hidden content. Neither axis
reads an earlier displacement, including on a setting-only remap of a kept depth.

### One solver

`depth_field_solve_cs.hlsl` solves the three multigrid equations for shape `c` and shared
displacement `m` and `n`. None uses a previous picture's solution. A few turns settle on a
grid what is near, coarser grids what is far. It begins on a grid of a few hundred cells and goes on
to finer and finer ones, each visited together with all the coarser ones below it: up to every second
cell for `c`, up to every fourth for `m` and `n`. The coarsest grid gets twenty turns on every visit.
Their steps go further the longer the grid is, because a wide window takes longer to settle. `m` is
then taken to every second and to every single cell with eight turns each, because a small error in
it is seen as a step in the outline.

A group of threads holds 32 x 32 cells and writes the inner 16 x 16, so all the turns on a grid are
one pass. Within a stage the passes that do not need each other stand side by side
(`chain_t::order`), and the card works on them at the same time.

### The state record

`ParallaxState` holds 23 words (`DepthFieldState`): the contract tag, `authorised`, the pictures and
cuts seen, the time of the picture this depth is of, far end, scale and page factor, the raw tails and
the figures of the cut test, and the setting the fields were made with. A
picture whose depth is reused keeps the fields and the state of the picture the depth was made
from, so the state's clock names the depth's owner. When only the setting changed, the fields are
made again and the clock stays.

A reset of the analysis domain clears the state and everything the passes remember.
Entering or leaving ROI analysis, another authority kind, identity or size, and another input
transfer domain are such resets. Moving the same ROI without changing its size is not. The depth
of a region is measured in the region alone: pixels outside of it say nothing about its range.

For an exact authorized ROI the fields embed into full-source coordinates. Outside the rectangle
a signed boundary value fades out over the shortest collar the slope limits allow and is exactly
zero beyond it, so nearby browser pixels may move smoothly and the rest of the desktop stays on
the screen plane. The interior is not tapered because it approaches an edge. Both eyes sample the
original matched capture. There is no separate browser visibility plane, rim detector, ownership
selector or repeated-column fill.

Foreground can still project beyond the original video rectangle. This continuous warp trades some
nearby browser deformation for a smooth transition. It does not reconstruct video content beyond
the original crop or recover the silhouette of an already-cropped object. The
[dump map contract](../tools/sbsbench/DUMP_FORMAT.md#analysis-domains-and-window-provenance)
records the source coordinates of the very same lookup.

## Color and HDR

Remote-session [stream gamma](stream-gamma.md) is applied only in the final encoder conversion.
It leaves the native warp and Host AI model preprocessing unchanged; its owning document defines
the curve, reference white, live acknowledgement, and optional luma-MRT selection.

The model and the rendered color have different color requirements:

- BGRA8 SDR capture is interpreted as display-referred sRGB for model preprocessing.
- FP16 scRGB HDR capture remains linear Rec.709/scRGB for rendering. DAV2 preprocessing applies
  the luminance-preserving absolute tone map and sRGB transfer to the full highlight range.
- The stereo warp applies no transfer function, gamut conversion, sharpening, or post-warp blur.
  Each eye samples the original scene in its native linear or encoded domain. At partial
  coverage it can include samples on either side of the centre. The optional soft-edge
  pass can then blend in a point on the near surface.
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
  from its own source half. With this exact packed layout, the separate luma pass loads
  the texel at the integer output position before applying the transfer function. Even a
  fraction of a texel of interpolation can make identical highlights differ between eyes.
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

## Text protection and UI plane

The `text_group_planes` shader group consumes native colour, immutable Base with its two companions,
ParallaxState, the R32_UINT matte, the RGBA16F reference band and the SCT6 identity. The b2 geometry and b3
analysis rectangle, generation and colour mode must name the same observation. The
current-colour check runs before grouping. It translates full source coordinates into
the helper's cropped rows using the crop origin. The depth grid still spans the whole
analysis picture, including above and below those rows. What becomes of the text is described in
[Letters](#letters).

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
line is. Text and lines are therefore one opacity and one matte, and nothing after the pass
tells them apart.

**Groups and letters in the bench.** [Letters](#letters) says which marked pixels belong to one
text. `--text-mask-qualification` draws every frame a second time with its letters, checks what the
draw had bound, and compares the result with the scene alone: outside of letters and the holes
behind them no pixel may differ. `--text-groups` exports the groups as well.

`text_groups.json` pairs each frame with its mask by completion, time and hashes.
The two little-endian uint32 arrays pack the live depth grid in 4×4 blocks. For
depth texel `(x,y)`, read both arrays at `(x/4,y/4)` using integer division. Its
group is the label if coverage bit `4*(y%4) + x%4` is set, otherwise zero. IDs are sparse and
local to one frame. The label and coverage of a group below the cutoff become zero together.
Schema 3 records the cutoff.

Run `tools/text_mask/simple/inspect_groups.py <bench-output> --out bounds.json`
to check coverage against the matte and list source pixel counts and half-open
bounding boxes. Boxes include whitespace and must never replace the mask.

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
nothing is loaded into has no such context, nor has a game converted for want of 3D of its own: to
the text chain it is an application like any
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
desktop coordinates. The helper's picture uses client coordinates, so moving a window
changes its origin without changing its texture dimensions. Sample searches stop at the
client and analysis boundaries. A Chromium video region cannot select this path.

Opaque ink hides the background behind it completely, so the shader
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

### Letters

Subtitles, titles and corner logos are the picture's own pixels, cut out with the matte and laid
over the finished scene. They are not redrawn and they never change the scene's depth. At the end
of the ordinary draw each output pixel is read from one of two places: where the matte, moved flat
by its text's depth, covers it, the original letter pixel; everywhere else the scene. Where the
scene's own source lies under a letter, a colour from the clean points around it stands in.

`src/host_sbs/text_groups.h` prepares this for one draw on the GPU, without a readback and with
indirect sizes, so a picture without text costs next to nothing. `include/host_sbs_letters.hlsl` is
the draw's side.

**One text, one flat piece.** A marked source pixel belongs to the depth cell that contains its
centre. Connectivity uses 2×2 neighbourhoods of 4×4 blocks and bridges gaps by local stroke height,
more readily along a line than between lines: rows may stand 1.2 letter heights apart, so the rows
of one subtitle are one text. Texts covering fewer than 128 distinct depth cells stay part of the
scene. No depth value enters this decision.

**Depth.** The right depth of a text is the 95 % point of the scene's shift under its letters.

- A new text, or any text after a cut, takes it at once. Nothing glides from the line or the scene
  before.
- The same letters stand still while their depth fits: at most 0.15 % of the width behind the
  right depth and 0.5 % in front of it. Outside of that they move forward within 0.2 s until they
  have arrived, and back to the edge of the window within 1 s. Letters that are added bring the
  text forward at once.
- The same letters a little further on, or text that is new in every picture, such as credits or a
  title that slides in, glide with the same two times.

Two texts are the same when at least 85 % of the smaller one's letters lie on letters again and
kept their colour, or 95 % whatever the colour does. A text is remembered for 0.4 s after it
vanished. A returning line must still be within this interval at the time of matching.
Continuously visible text keeps its match across a long frame interval. Depth and place
stay in the scene's own scale and follow changes of the setting at once.

**Place.** Exactly where the frame has the letters. Only where the depth under them is even do they
go along with the scene's shared displacement, by the share `1 / (1 + D²)`, with `D` the 95 % point
minus the 5 % point in pixels of one eye at 1920. A text close to a side of the picture moves
inwards by the same few pixels in both eyes, so that no eye loses a letter.

**What it cannot do.** Beside letters a small part of the background is guessed from its
surroundings and differs from the truth on busy backgrounds. Glow, soft shadows and plates stay in
the scene. Letters wider than about 94 % of the picture lose a few letters at one side in each eye.

#### Where text is protected

SCT6 must match the retained depth clock, analysis generation, source, crop, field,
content and recipe. Each draw checks current RGB against the retained band. A repeated
packed frame has no new draw. Suppressed work uses the scene alone.

No pass writes text into a scene field, and there is no separate conditioned Final field. Dump 3D
stores the Base field after the limiter as `base_parallax.f32`.

Live text protection runs only in Host AI 3D with authenticated video context.
The Chromium helper must supply current positive semantic video evidence, including its distinct
fullscreen result; a generic foreground depth ROI or fullscreen geometry alone grants nothing.
For native players, the process owning the selected visible picture must match the full executable path of
a Windows `Software\Clients\Media` registration with a video file-association capability. A bounded
background registry census supplies this application classification without a player-name list.
It proves a registered video-player application, not that media is loaded or playing; an empty or
audio-only window in that application remains eligible. Players without qualifying registration,
including unregistered portable installations, and unavailable evidence fail closed unless the
owner lists that executable in [`sbs_3d_subtitle_apps`](configuration.md#sbs_3d_subtitle_apps).
The list is empty by default, so no application, including the Windows shell, gains subtitle
protection on its own. The selected executable is compared with it on every picture
observation, so the Web UI changes a running stream at once. A listed application is admitted,
when its visible client is authorized for this frame, as a `foreground-app` context keyed by root HWND and
process. It carries no video evidence: the owner's per-application choice is its only authority, and
it changes admission only. The [text mask](#text-mask) and the [letters](#letters) are the same
for every context kind; there is no per-kind text rule. Registration is evaluated first, so a
registered player keeps its kind. A browser window whose helper identity matches still requires
its own video evidence and never falls through to this route. A Game 3D text game the session
converts is a `game-text` context while its picture is selected, whatever the list says. Its text is the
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
and uninterrupted clip identity. The selected root must still be causal, the heartbeat fresh,
the new bounds valid for this output and the captured content at least as recent as the clip.
The host withholds the browser projection and temporarily suppresses text on these frames.
Each geometry change retires positioned output immediately. The host uses full-source depth
until a moving windowed video settles. A first full view, a new fully visible clip and verified
fullscreen have no delay. A first clipped view needs 40 ms of stable extension geometry
or 320 ms of stable accessibility geometry. Once the player moves, a partial view needs
400 ms so pauses between scroll steps do not flash the crop. The extension can restore
a complete picture after 40 ms, including the last few scroll updates before rest. Other
windowed motion needs 120 ms for the extension or 320 ms for accessibility. The latter
allows for three 100 ms checks and scheduling jitter. A return of the same video starts
the timer when valid bounds return. Time without bounds does not count. Unchanged
heartbeats do not extend it. Changes to the clipped video revoke the crop and positioned text immediately.
They preserve the depth history of an unchanged fallback. Changing the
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

The subtitle route uses a [text mask](#text-mask) and [letters](#letters). It does
not run text recognition, language classification, or logo recognition. The generated contract's
`text_mask` section owns the network's artifact and source hashes,
its engine recipe and its preprocessing profile.

## Depth setting

The controls in `src/stereo_depth.h` set the requested scene strength.
**In front** and **Behind** contribute to the total. **Behind** also shifts
the scene back by a percentage of the analysed width. Zero for both is flat.

| | Range | Default |
|---|---|---|
| In front | 0 to 12.0 in steps of 0.1 | 5.0; on a screen wider than 3.56 m `5.0 * 3.56 / width` |
| Behind | 0 to 6.3 % divided by the screen's width in metres, at most 3.1 | 0 |

Both together are at most 12. While the width is unknown the maximum for
**Behind** is 1.7. These limits apply to the visible controls and the numbers sent.

The [depth formula](#from-the-networks-depth-to-a-shift) compresses the scene
span at higher strengths while letting relief inside surfaces keep increasing.
The following values are coefficients before the local shape and projection
constraints. They are percentages of the analysed picture width for a unit
layout or a unit shape correction. They do not predict the physical distance
of a particular object.

| Total strength | Scene span D | Relief coefficient V |
|---|---:|---:|
| 0 | 0.00 | 0.00 |
| 1 | 0.86 | 2.20 |
| 2 | 1.69 | 3.15 |
| 3.5 | 2.81 | 4.06 |
| 4 | 3.13 | 4.33 |
| 5 | 3.72 | 4.85 |
| 8 | 4.93 | 6.38 |
| 10 | 5.37 | 7.39 |
| 12 | 5.64 | 8.39 |

The far tail stays within **Behind**. Near surfaces can reach beyond the nominal
scene span. The [evaluation contract](../tools/sbsbench/METRICS.md#renderer-and-state-conformance)
specifies the final shift limits.

Every screen has one pair for Host 3D and one for Game 3D. Whoever presents a live conversion owns
them and may change them while the conversion runs.

- AR glasses and the shutter monitor: the host keeps their pairs and their width
  ([configuration](configuration.md#local_ar_host_depth_front)). The Web UI's home page reads and
  writes them through [`/api/local-monitor`](api.md#get-apilocal-monitor).
- A headset: its app keeps the pairs, applies the far limit for its own screen and sends what is
  to be shown. The host saves nothing, and every stream begins with the default in both modes. The
  encrypted control message `0x300E`, version 4, has six bytes: the version, the mode (0 for Host
  3D, 1 for Game 3D) and two little-endian `u16`, In front and Behind in tenths of a percent. A
  client sends both modes when it connects and one at every change; the host does not answer. It
  announces the message as `a=x-ss-video.hostSbsDepthLayoutVersion:1` and, in tenths of a percent,
  how far both depths go together as `a=x-ss-video.hostSbsDepthTotalMax:120`. It drops a message
  beyond that, so a client shows and sends no more than the host names, and no more than 8.0 where
  it names nothing. The number has its own line because released clients take only version 1.
  Earlier versions of the message carried other quantities and are ignored; the older announcements
  stay because released clients offer Focus only when they see them.
- Convert Video uses 5.0 and 0. The evaluator uses the same unless `--depth-front` and
  `--depth-behind` say otherwise.

The numbers are percent of the analysed picture's own width. So a video in a window looks exactly
like the same video on the whole screen, only smaller, and its depth on the screen is smaller with it.

A Game 3D export keeps its own 3D. The add-on is given `2.0 * (In front + Behind) / 5.0` as its
[strength](reshade-sbs.md#protocol-and-consumer-declarations), over the whole range of the setting: it
multiplies the strength set in the game, the default asks for `2.0`, and 0 and 0 is flat. The two
numbers are therefore no percent of the picture's width in a game. A text game converted by this
pipeline uses the setting like any other picture.

Changing the setting asks for a new depth root even on a paused capture or an unchanged video
region. During streaming a new slider value can ride the next capture. If a control packet
wakes the encoder between pictures, an edit alone waits until one frame interval plus 2 ms
after the last delivery, capped at 16 ms. A 60 fps video on a 90 Hz display alternates
two refreshes and one between captures. After observing that pair (within 2 ms per gap),
the encoder allows the next real capture two refreshes plus 2 ms, capped at 24 ms from
the last capture. Another one-refresh gap or a pause breaks that pattern. Control wakes
and retained conversions cannot extend that capture deadline.
A fresh capture uses the latest value immediately. A stopped picture still updates, and completion
polls, retries, recovery and independent game exports keep their own deadlines.
While the estimator is busy the latest value stays pending. With authenticated DDup lineage
the ordinary GPU detector may keep the depth. A paused
capture may then present the identical content timestamp and identical nonzero token from the same
history. Focus changes, missing proof, domain changes and forced dumps keep the ordinary
inference path. On a valid reuse the finalizer enables only the passes that depend on the
setting: they start from the kept depth and range and update neither the comparison input nor
its owner. Text observes the resulting Base. Each completed observation names the setting its own
field was made with, and a receipt whose state was laid out with another setting is refused.

## Limits at outlines

A large step in depth cannot be looked up as a single-valued backward warp without bending
something or inventing missing pixels. Sunshine 3D invents nothing. Five rules bound the fields
(`depth_field_limit_cs.hlsl`, `depth_field_eyes_cs.hlsl`):

| Rule | Value |
|---|---|
| Shift of one eye | 0.18 of the picture's width |
| Reach of a near thing's shift beyond it | 2 cells all round |
| Gap above or below that goes along with near things | up to 12 rows between two of them, up to 6 between one and the picture's edge |
| Slope per cell beside a near thing | 1 where it covers the background, 0.5 where background is uncovered |
| Between two rows of the eye fields | the fractional output row gives the same linear weight for both eyes at all columns |

The first limit bounds each eye after adding the shared horizontal displacement.
Increasing strength changes disparity and relief. It need not increase the apparent
size of a surface at every step.

The reach is there because the network's outline often lies a little inside the thing. More of it
carries a strip of background along that is seen as a second edge. A narrow gap between near things
goes along with them, because a few rows of background between two edges are only seen as a tear.
Both operations can only raise a shift. They do not guarantee equal apparent width in
the two eyes. Above and below a thing the background otherwise begins at once. Letting it
lean over to the thing by some cells per row smears it right above tips and ears.

Each eye has its own field in output rows. Beside a near thing it falls from the thing's value to
the background's by the slopes above. Where the thing covers the background, a slope of one makes a
clean cut: the cells between the two all fall on one place, so no output pixel looks into them. A
gentler slope would show them squeezed into a line of stray pixels. On the other side, where the
eye looks behind the thing, the background stretches horizontally by at most 1.5 times
along a row, less where it was pulled in. Shear between rows can produce greater
two-dimensional stretch. The inverse lookup selects one centre origin even where a
span collapses to a point. Several source positions can contribute to the pixel's colour.

The field producer follows the shared vertical displacement and linearly interpolates
both the base shift and the horizontal placement at that fractional source row, even
at large depth steps. It then applies the slope limits separately to each eye.
The inverse draw interpolates the two projected rows with the same fractional output
height at every column and in both eyes. This preserves row order and keeps disparity
between the two rows' disparities. Rounding either lookup at a half-row boundary
could move a contour by the entire displacement. Sharp changes affect colour coverage
through the filter below.

### Subpixel coverage at an occlusion

A covered span projects to one point. As it crosses the centre of a pixel, the source
lookup can jump between two distant positions. A narrow visible interval may even
have a cut on each side inside the same pixel. Choosing just the closer cut makes the
colour jump when the two distances tie.

For each side of the centre sample, take the distance `d` to the first cut in output
pixels. The fraction of the pixel beyond that cut is `a = max(0, 0.5 - d)`. Where that
fraction is positive, sample the other surface at `(1 - a) / 2` pixels from the centre
on that side. The centre and the two outer colours receive weights `1 - aL - aR`,
`aL` and `aR`. The weights sum to one. This integrates constant colours exactly up to
one cut per side. Blending source coordinates would sample hidden material.

The inverse walk remembers the closest collapsed span it visits (absolute projected
slope at most 0.001). Source order selects its side even at zero distance. Starting
at the centre solution, inspect projected endpoints by increasing distance, with at
most 14 more steps in total. Stop a side at the pixel edge, a cut or a reversal of
projected order. A missed cut or further cuts on the same side can still alias.

For a footprint spanning a cut or a steep change in displacement, repeat the horizontal
integration at two independently inverted rows. The filter estimates how well two
translated surfaces explain the samples. This matters at narrow tips, where a distant
row can point to an unrelated highlight.

At the centre's source column `x` take horizontal shifts at offsets
`-2, 0, 2` field rows. Call those profiles `A, B, C`.
All shifts and horizontal positions here are in field cells. Clamp field lookups to
the analysed picture and lookup heights to the visible image where present.
Write `a = A(x)`, `b = B(x)`, `c = C(x)` and `s = -1` for the
left eye or `+1` for the right. The two implied origins are `u = x + s(a - b)` and
`v = x + s(c - b)`. Check both the centre shift and each proposed surface there.

Measure the change in slope with five evenly spaced samples at offsets
`-2, -1, 0, 1, 2` field rows. Translate this measurement window just enough to
fit the visible domain, reducing its spacing only if that domain spans fewer
than four intervals. This preserves the flat side of a step at the frame edge.
The visibility fit and the actual colour samples stay centred on the output row.
For four successive shift increments `δ`, subtract their mean. The residual
vanishes on an affine shear. With unit spacing, a single step spread over at
most three intervals by the two linear interpolations has `sum(δ²) ≥ (c-a)²/3`.
Removing its mean increment leaves at least `(c-a)²/12` of residual energy.
This sets the scale for retaining a step without extending a continuous ramp.
Let `D` be the absolute endpoint difference after the same distance attenuation
used by the inverse walk outside a cropped field. For a whole picture `D = |c-a|`.

```text
e = δ - mean(δ)
J = min(D, |c-a|, sqrt(12 sum(e²)))
E = (B(u) - b)² + (B(v) - b)² + (A(u) - a)² + (C(v) - c)²
ρ = 1 / (1 + E)
r = b - clamp(b, min(a,c), max(a,c))
q = smoothstep(4, 8, J) / (1 + E + r²)
```

The blend towards the two-row estimate is the maximum of `q`, a smooth step over
the first eighth of a pixel of covered width, and a smooth step from 0.5 to 2 in the
sum of squared displacement differences along both axes in output pixels. Exclude
differences across eyes or padding. The two endpoint reads bound `J`. When
`D ≤ 4` and both other weights are zero the centre path suffices. Only a
potentially separated pair needs the slope measurement. It reuses the three
visibility samples wherever the window already fits the image.

Use `q` to interpolate the vertical search radius from a quarter of an output pixel
to two field rows. Invert at both offsets. Let `x₀, x₁` denote the resulting source
columns, `d = x₁ - x₀` and `p` the prior lower-row share. The bounded fit balances
that prior against the error in the horizontal centre of the two origins.

```text
p = 0.5 + ρ (saturate(0.5 + (b - (a+c)/2) (c-a) / max((c-a)², 16)) - 0.5)
w = saturate((p + ρ (x - x₀) d) / (1 + ρ d²))
```

Constrain both lookup rows to the frame or the visible video's texel centres.
Subtract the actual distance travelled to each lookup so clipping at an edge
cannot shift the colour back into the picture. Retain each row's own vertical
lift. Sample its colour at the centroid of its
visible fraction, `-w/2` and `(1-w)/2` output pixels from the centre, and combine
the two colours with weights `1-w` and `w`. Each row keeps its own horizontal
cut fractions. RGB and P010 use this same filter before soft-edge restoration
and lettering. The [scene sample lists](../tools/sbsbench/README.md#scene-colour-evidence)
use the same row positions and weights. The diagnostic centre map, Focus lookup
and letter positions retain the centre sample.

### Visible video and its surround

An observed player can contain an inset picture. The last four floats of the 64-byte
geometry buffer at b2 give its visible left, top, right and bottom in full-source UV.
Zeroes disable the operation. The inference window, tensor fit and both depth fields keep
their previous meaning. A fullscreen player can supply these bounds even while inference
covers the whole desktop. A fit change retires the old positioned draw without changing
the analysis generation for an otherwise unchanged video. If the last pending completion
loses its position, schedule one conversion of the retained source with fresh authorization.
This allows a paused desktop to recover even when no more captures arrive.

Inside the picture, a backward step of magnitude `s` towards an inset edge has `d` units of
room from the output point to that edge. Reduce the step by
`s * max(0, 1 - d / (3s))²` when `s > 0`, separately on both axes. This joins the ordinary
lookup at unit slope and leaves a slope of one third at the edge. First limit the horizontal
step and sample the row field at that visible column. Apply the same limit to the full row
step before clamping to pixel centres. This keeps the vertical displacement in both eyes
even when the initial lookup leaves the analysis rectangle in just one eye. Centre, side and soft
samples stay between the first and last pixel centres. An overlay cannot draw an outside
letter into the image.

For subtitles, fit the visible part of the group inside the inset after looking
up its motion. Keep the same disparity in both views and allow a 0.4% horizontal
margin when space permits. Centre an oversized line to share unavoidable clipping.
The fit correction stays out of the stored letter motion.

Outside, both eyes start with the same original screen pixel. At the top
or bottom of a cropped analysis, extend the last row's displacement. Sample that
field at the clamped column even at corners. Preserve the signed source position
for coverage and clamp only the subsequent colour lookup. Apply
the same per-eye backward map at four rotated subpixel positions. Their
offsets on each axis are the centres of four equal intervals spanning one
output pixel. For each tap, let `r` be the signed distance to the nearest
source picture edge on each axis in source pixels, positive inside.

    coverage = saturate(0.5 + 4*r.x) * saturate(0.5 + 4*r.y)

The projection tap pitch comes from the full-screen triangle's UV divided by
its raster position in the zero-origin packed viewport, adjusted for eye width
and content scale. This works even across a mixed interior/exterior quad.
Reuse the validated picture for all taps and skip pixels horizontally beyond
the inverse search reach plus one output pixel.

Average premultiplied scene colour and coverage over the four taps, then
composite over the stationary desktop. The RGB and P010 draws use the same
function in `include/sbs_video_picture.hlsl`. A fully covered pixel hides the
desktop regardless of the depth profile. Only the projected area sets opacity.
A background surface can extend past the picture when its projection reaches
there. No object label, separate foreground decision or projection history is
used. Geometry authorization, source bounds and physical output clipping
remain in force.

### Colour at a soft horizontal edge

A covered interval can collapse to a point in the forward projection. The inverse lookup can
therefore skip a large part of a photographed blur from one row to the next. The ordinary
renderer can retain that transition in the scene colour on a full picture or a selected region.
This applies to RGB and the P010 luma draw before lettering. Focus and the separate game text
path keep the ordinary lookup. Discovery, depth history and both eye fields are unchanged.

The evidence texture covers the analysed picture. Each axis needs one sample per four source
pixels and at least one per three active depth cells. Round up to a multiple of 64 so six mip
levels halve evenly. This keeps a narrow break from falling between probes or vanishing when
an odd dimension is reduced. The guide and the extra colour lookup clamp to the region's pixel
centres. Only the eye fields include tensor padding. With a video picture, exterior pixels
use the shared screen layer described above. Other scenes retain their ordinary warp.

`sbs_soft_edge_ps.hlsl` checks the current picture. A mipmapped RGBA16F texture holds both
eyes' risks, source detail and evidence of an aligned horizontal break. The risk and row test
must agree at the same location in the same eye before averaging. Along the displacement strip,
use the strongest of nine filtered samples of this joint evidence. A short break on a curved
surface then keeps its support as it passes between probes. The fine contrast probes span at most
one depth cell. Dark or varying backgrounds, bright ramps and sharp texture reduce support.
For scRGB the check uses the converter's SDR white at b1 (203 nits
without a display) and retains contrast above white. This guide never replaces the native colour.

`include/sbs_soft_edge.hlsl` reads that texture at t12. On a supported break it estimates an
additional origin on the near surface from nearby eye shifts. The search contracts horizontally
for small displacements. A single probe moving onto a nearer surface can abruptly change
the weighted origin, and the nonlinear risk response can change opacity within a few rows.
Evaluate both functions at the same fixed row boundaries, dividing the analysed height into
`ceil(active height in cells / 8)` equal intervals. Linearly interpolate both values to the
displayed row before evaluating detail confidence. This keeps the response continuous as a
row crosses an interval boundary. The primary sample and the final colour lookup retain
full resolution. Each eye blends the two scene colours according to its own support.
Both samples respect removed letters. No earlier colour, depth or confidence is added to history.
An unavailable or skipped pass leaves t12 empty, which selects the original scene sample.
If allocation or recording fails, keep the shader, release the failed views and retry no
sooner than 250 ms later. The draw stays usable while the pass is unavailable. A captured
draw records the actual t12 binding, dimensions, mip count and the prepass white level
when it can be verified. A successful initialization alone cannot establish any of these.

The diagnostic warp map and mask describe the centre of the inverse projection.
For scene-only benchmarks the harness records the centre-row side taps, both rows of the
occlusion filter, cubic reconstruction and soft-edge weights in
[sparse sample lists](../tools/sbsbench/README.md#scene-colour-evidence) outside
the timed draw. The evaluator reconstructs colour from the original source. Check
rendered SBS pixels alongside the fields when judging contours, glints and motion.

The trade-off remains visible on hair, glass rims and thin things: the background beside them
bends. Upright lines right beside a near thing bend most. More lookup steps do not help; they only
solve the chosen field more precisely. Any replacement must be judged on hair, shoulders,
transparent rims, thin structures and ordinary content, in both eyes, not on one witness frame.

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
DAV2 graph reuses the previous depth, except on an authenticated change of the depth setting on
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
Embedded subtitles lie over the finished Focus picture as in the ordinary draw
([Letters](#letters)), in their own colour, including HDR highlights. The background pass leaves
out every linear sample that includes a marked texel, with the same observation, source rectangle
and current RGB checks as the letters. Ink that is too small to be laid over the scene as a text
stays sharp where it is.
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

## Lookup and source sampling

Each eye asks its own field where an output place comes from: `out(x) = x - eye_sign * field(x)`.
Between two columns the field is a straight line. A read takes the two columns around the present
guess and solves that line. If the answer lies between them it is exact and the search ends;
otherwise it goes on there, and from the fifth read on the range that is left is halved. At most 14
reads, 2.1 to 2.5 on average, and never more than 0.004 pixels off at 3840 on fields built to be as
bad as possible. The range is 1.07 times the [shift of one eye](#limits-at-outlines) to both sides, so
twice that limit would take one read more. The row comes from the field of shown rows. Both
ordinary RGB and fused P010 start from a bilinear sample of the original texture.

### Colour in magnified interiors

Let `dx` and `dy` be the fine horizontal and vertical differences in the centre lookup,
measured in source texels per output pixel. Let `f` be the two-row filter weight and
`aL`, `aR` the [occlusion fractions](#subpixel-coverage-at-an-occlusion) of the centre row.
The bilinear centre has a remaining share of `c = (1 - f) * max(0, 1 - aL - aR)`.
Replace `w = c * smoothstep(0, 0.2, 1 - (dot(dx, dx) + dot(dy, dy)) / 2)` of the
whole pixel with a separable 4 × 4 Catmull–Rom reconstruction at the same centre.
Clamp each reconstructed channel to the central 2 × 2 range, then add
`w * (cubic - bilinear centre)` to the filtered RGB. This preserves the side and
two-row weights as a cut or shear enters the pixel. Negative values and highlights
remain in linear HDR. Alpha stays bilinear.

The full kernel must fit inside the source, active analysis rectangle and visible video.
A removed letter anywhere in the kernel keeps the bilinear background reconstruction.
Skip the blend at packed-eye and padding transitions, outside the video, during an
unauthorised draw, or when the centre has no remaining weight. Soft-edge restoration
and lettering follow in the same draw. No previous frame enters the filter. Focus
retains its own sampling path.

There is no forward owner, multi-root visibility choice, inpaint pass, or synthetic internal fill
of the scene. Only samples outside the finite source rectangle clamp to its nearest edge; the
diagnostic mask reports that source-boundary condition rather than internal disocclusion.
[Letters](#letters) are laid over the result inside the same draw.

The fields of an ROI remain local to the selected window-region analysis rectangle. Its integer
tensor-content rectangle maps back to the complete uncropped source ROI, and the renderer converts
the field to source units by multiplying it by `ROI_width / source_width`. A half-width video has
half of the full-width depth, as it has half of the size. Color is always sampled from the original
full captured frame; the crop is never stretched back over it.

Renderer geometry is mode-scoped after common state, mode, and reserved-word authentication. The
full-source path ignores dormant ROI floats and tensor-content words and does not query the depth
texture dimensions. An active ROI must first have a finite normalized source rectangle; only then
does the renderer query the depth extent and validate the integer tensor-content rectangle. Any
invalid active geometry renders current color through flat identity.

## Frame attribution and failure behavior

Color, raw depth, the depth state and its fields are bound to an exact completed source-frame
identity. An unusable current field renders the current color flat. The depth state may stay, so
that a later usable frame goes on from the same range, but outside the exact DDup proof below it
never pairs old per-pixel geometry with new color. Only an analysis-domain reset clears it.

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
observation, relabel the geometry completion, or advance the depth state. Any pending completion advances those states at most once under its original exact-frame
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
ordered endpoint tokens (or the identical paused endpoint for a changed setting or a game's late text),
no pending depth work and no native interactive move/size. The completed
color publication supplies the continuity endpoint, while the next GPU request names the actual
depth owner from its receipt. These identities can differ after reuse. Admission checks DDup
history continuity without inspecting rectangle geometry. Exact ROI reuse checks whether any
retained damage rectangle overlaps the ROI after validating the whole interval.

Host AI and Game 3D text games share this admission rule for the depth setting. An edit permits
a raw-depth comparison but requires fresh geometry and output. A Focus
transition or pending retry still forces a refresh. The game supplies its text and any
separated layers afresh even on depth reuse. A DDup endpoint alone cannot authorize
retaining the matte of an independently supplied game scene.
The helper can report text after the picture it is in. Until a submission has followed the
latest report, a finished picture of a text game is not repeated: a still one is submitted once
more, whatever the report says, and its depth may be kept.
Observation ordering must not regress. Damage in the bottom text-mask crop is not admission authority: neither a
clean nor dirty crop changes the host-owned text mask eligibility rule, and either may enter the
GPU-undecided path, with or without eligible current text mask work. Missing, late, stale or invalid completion
proof rejects reuse and returns to the ordinary force-infer path without waiting for a receipt.

If readback explicitly rejects the still-current GPU-undecided root that carried a new setting,
revoke its publication and schedule one forced observation. A newer pending root supersedes the
repair. Never retry on an old generation, delayed receipt, skipped readback or transport failure.
The forced replacement cannot recursively schedule another repair.

Every submitted root selects one of two authenticated fused programs for one full-grid dispatch,
writing the same canonical NCHW tensor. The direct `fused_domain_main`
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
- `sum(max(M_i - A_i / 4, 0)) <= max(64, A / 1024)` over those supported tiles,
  where `A_i` and `M_i` count admitted texels and medium changes in tile `i` and
  `A` counts all admitted texels. The shader compares in quarter-texel units.
- `4 * sum(max(S_i - 4, 0)) <= M + 64`, where `S_i` counts strong changes in a supported
  tile (at least `64` admitted texels) and `M` counts all medium changes across the frame,
  including strong ones and changes in unsupported slivers.

The local medium test detects a moving surface even when no change reaches the strong
threshold and the rest of the picture is still. Only the excess above quarter occupancy
contributes, so scattered noise and small isolated updates can still reuse depth. Motion
below the color threshold or too sparse to exceed this allowance can still be missed.
All tests compare against the input that produced the retained depth.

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
authority holds depth and subtitle temporal and ownership state.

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

An inference receipt triggers the [depth passes](#depth-formula) and then the history pass
(`depth_field_history_cs.hlsl`), which keeps the model input for the next comparison, names its
owner and writes depth health.
Ordinary subtitle work consumes text mask output with complete `RQST`/`CBRG`/`OOCR` proof and writes the
matte or publishes an unavailable mask. The identity binds the observation and depth owner.

A reuse receipt preserves the depth state and model-input history byte for byte, and the fields
too unless a changed setting asks for them again as above. Its subtitle work runs as on an inference, against the current Base. It writes the
matte or marks it unavailable and records both clocks in SCT6.
Native USER32 suppression produces no text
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
root and unmaps, D3D submits the complete depth, history and subtitle publication. Only after that unit does the host enqueue a compact completion snapshot. The existing
CBRG/RQST transaction, history-owner record, SCT6 identity, V2 state and depth-frame
state share a 145-word/580-byte receipt. One D3D event covers it. SCT6 starts at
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
or depth observation. Capture/presentation identity is required, not merely the desktop-content
timestamp: a cursor-only capture must still present its new composited color. An exact retained WGC
image may consume its matching completion without a desktop-content timestamp or DDup damage
metadata; this retires pending conversion without granting reuse authority for a new WGC image.
Dump, reprocess, interactive move/size, route or transfer changes, missing identities, and producer
failure reject this redelivery shortcut. A new captured source follows ordinary unchanged-input or
changed-source admission.

The tagged 8-word depth-health state (`DepthHealthState`, schema 9, contract
`tools/sbsbench/contracts/sbs-adaptive-state-v9.json`) is CPU-initialized to its tag and zeros at
creation and on input-domain reset. Word 0 is the contract tag, words 1 and 2 are the empty and
collapsed raw counts, word 3 is reserved zero, and words 4--7 are the valid-depth fraction,
effective raw range width, `range_collapsed` and `depth_ready`. The history pass
(`depth_field_history_cs.hlsl`) is its only GPU producer; receipt, harness and Dump 3D readers
reject a non-zero reserved word. The history owner and the text identity fail closed without the
tag. SCT6 word 3 is reserved zero, and the shared text-matte include, receipt and Dump 3D readers
require it.

Routine depth-health state is collected with each completion receipt. An external Stats subscription
throttles publication of new samples at the requested interval. Repeated output with the same
frame ID and copy time does not allocate another health sequence; the control loop sends the
unchanged snapshot as a heartbeat, preserving client chart history and sample age while performance
counters update independently. Failure publication and pipeline-generation reset clear the sample
identity so recovery remains visible. Its frame ID identifies the completed transaction, which may
retain an older real depth owner. Health snapshots and aggregate outcome counters remain diagnostic-only; they cannot
substitute for exact rendering proof, seed cache lineage, select the detector branch or authorize
another observation. Packed-image redelivery does not advance that completed-transaction identity.
An authenticated infer advances requested model-input history when the depth passes authorised
their state. The history pass copies the three NCHW planes for every cell of the padded target
domain. A picture without a valid depth holds the comparison tensor and clears the depth-owner
tag. One thread refreshes owner metadata and commits its tag only under the stricter
depth-health-tag/domain/work proof. Completion of the direct or indirect dispatch and unbinding
its UAVs publishes the history and owner.
An infer without a valid owner forces the next candidate to infer. An authenticated reuse
dispatches no group of it. The next candidate still compares against that older infer owner. Neither changed-source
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
preparation state. Flat presentation does not request it, and streamed Game presentation only for a
game that the host converts. The process-scoped owner admits
one background sequence of depth, then the optional text mask, under its own live GPU workload reservation and
joins that worker before logging teardown. A denied reservation leaves the request unconsumed
and the global preparation state unchanged. Ready depth remains usable without another request.
First AI use streams flat during depth preparation, context creation and depth warmup. Each fixed
depth profile pays a first-enqueue cost. The live worker warms all 25 profiles serially on the
single checked-out context, ending on the desktop grid before publishing readiness. This moves
the one-time cost out of window changes and scrolling. The optional text mask worker does the same
for all seven supported text profiles before handing off each isolated context. Its private stream
can warm up while depth is running without holding the live submission lock. Direct offline estimators
warm the default profile only. Readiness belongs to the individual execution context, so live
preparation upgrades a returned direct context once, with the same quarantine and synchronization
requirements as a new context. A missing
depth engine cache can make this wait take minutes. Healthy engines and pooled contexts remain
resident for later AI use until process exit. Context isolation, physical limits and quarantine are
unchanged. Depth and text mask cache lookups have separate locks. Cold builds still run one at a
time. Loading a subtitle plan does not hold the per-frame TensorRT submission lock.

Live Host AI starts rendering as soon as its depth pipeline is ready. While the startup worker is
still preparing the optional plan, it owns pending stream checkouts until preparation finishes.
Retired streams skip queued checkouts. Later requests use an independent tracked worker to check
out an isolated, warmed text mask context. The stream can produce ordinary depth observations
throughout that wait. Only the render owner attaches the checkout, between joined roots. It registers
the network buffers on its own D3D11 context and preserves the depth context, depth state and depth history.
Eligible stationary content requests one new observation with a fresh subtitle generation. A first
eligible root captures the text child before adaptive reuse resumes. Missing or failed optional
preparation leaves depth running, and a retired stream releases any unclaimed checkout back to its
pool or quarantine. Offline conversion and evaluation prepare the optional network synchronously.
Live text group programs prepare on the tracked per-device
background build worker before its future becomes ready; the encode thread only adopts the
prepared handles.
When the output supports Focus, that same worker authenticates the optional person matte
engine and creates the estimator's private TensorRT execution context. Ordinary flat frames
can keep streaming during this step. The render owner only attaches a prepared model.
An unavailable model disables Focus for the stream while leaving ordinary depth available.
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
The live warp SRV is Base. `warp_map.f32` records the place in the source, x and y, that the scene
shows at each output pixel. In `warp_mask.png` red marks places beside the picture and green the
letters. The letters' own textures are stored with `actual_draw_evidence.json`. `source.png` remains a preview;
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
The current harness schemas are control `34`, treatment `33`; fused single-high diagnostics use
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
joins depth and matte, while the depth setting is moved or for 100 ms after an eligible change.
Host AI and text games use the same budget. The reserve may drop to 1.5 ms during
a gesture after four consecutive 90 Hz submissions each complete and draw their
own new warp with more than 1.5 ms to spare. A timeout, repeat, fallback, older
completion, cached warp, insufficient margin or expired gesture breaks the streak.
The original eligibility check,
8 ms absolute cap and query fuse still apply. If conversion finishes within 0.5 ms
of the target or later, the normal reserve applies for at least 250 ms. Focus and
changes of the setting share this backoff. Dumps and local presentation keep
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
nonblocking query.

A B that the conversion has just retired and can still draw has not been shown, so it is
delivered first and every frame is shown once and in order. The remote encode loop then submits
no C in that conversion. On the card, a network launched together with B's drawing holds that
drawing up: B's encoding starts late, C queues behind it, and from there on every picture would
stay one frame interval late. The loop converts the same capture again at once, and that
conversion submits C and waits for it as for any new capture, which usually catches up within one
picture. A local presenter submits C in the same conversion. That C gets one immediate query,
because waiting for it would hold B back, and it counts as cadence-ineligible busy.

If B remains busy, returns no valid completed frame or reports an unknown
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
it to the converter. After a conversion that drew an older picture and left its own capture
unsubmitted it returns at once, so that the loop converts that capture again.
A Dump 3D request leaves the step to that conversion. A capture that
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
The depth passes report one interval per stage: `depth_field_scene_gpu` (cut, calm and range),
`depth_field_shape_gpu` (relief, layout and fitted tilt), `depth_field_limit_gpu` (slope
redistribution and outline reach), `depth_field_place_gpu` (sideways, up and down)
and `depth_field_eyes_gpu`. The passes of a stage overlap, so nothing smaller has a time of its own.
`depth_history_gpu` covers copying the three padded NCHW planes into model-input history and
publishing the depth owner and health. `depth_parallax_gpu` spans all of them. The cadence
diagnostics report `roi_direct_inputs/dump_copies`; the first counts admitted direct ROI inputs,
while the second can
increase only for an explicit Dump 3D diagnostic reconstruction after live timing has closed.

`depth_parallax_subtitle_gpu` covers the text observation, and the enclosing
`depth_postprocess_gpu` everything after the network.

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

Offsets 28..39, 44..47 and 64..75 are reserved and always zero. Validity bits 1, 3, 8 and 9 and
runtime bits 4, 5 and 8 are reserved and never set; protocol 13 clients still parse those offsets and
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

Windows Host SBS selects at most one analysis region for each matched Desktop Duplication frame.
A verified Chromium `<video>` has priority in Host AI. The native route can use a registered
video player, an application the owner explicitly enabled for Host 3D text, or the current
host-converted Game 3D window. Its client or a confirmed content child supplies the bounds.
The game can qualify without a text helper. Ordinary desktop apps use full-source depth
before, during and after a drag. An unverified browser page, including one waiting for its
first video report, also uses full-source depth. The host still checks window geometry to
discover players. Focus discovers a new window. The selected picture can then keep its
region and depth history when focus goes to a different application, the desktop or another
monitor. Initial discovery and the check after copying pixels both reject an active window
outside the captured output. Otherwise a window on a second monitor could repeatedly
invalidate the depth of an unchanged desktop. In this contract and in diagnostics,
`foreground-client` names that native route and its selected root even after focus moves.
The native player can remain a discovery candidate after another window moves away until
the host sees fresh desktop pixels. This retains only the HWND and process ID. Moving an
unrelated window does not invalidate a stationary browser's geometry report.

The host checks the current picture against the top-level windows above it before and after
retaining the frame. Even a one-pixel overlap by another application counts as coverage. A window
over a sidebar can disqualify the larger client while leaving the video eligible. Hidden,
minimized, cloaked and provably invisible windows do not cover the picture. Visible frame
bounds exclude invisible resize borders. Unknown transparency can conservatively count as
coverage. This bounded check cannot reconstruct hidden pixels or detect every overlay drawn
inside one window. A covered picture loses positioned authority. The host can remember its
window and process to check again after uncovering, but must establish a new geometry run
before attaching a crop to fresh desktop pixels. Host-converted games use the same check.
The direct Game 3D add-on and setup detection retain their separate foreground rules.

Moving the pointer into a Chromium player can create separate popup windows for its controls.
The video and client checks both include those controls in the picture while they stay inside
the verified video. They must be inactive, borderless Chromium widgets or tooltips owned
directly by the browser root in the same process. Each control may occupy up to 5% of the
video. Together they may cover up to 20%, counting overlapping pixels once. The same rule
applies anywhere inside the player regardless of how many controls appear. The visibility
check continues past those controls to catch unrelated windows.

The foreground observer resolves the top-level root, uses its client rather than the title bar or
DWM frame as the outer authority boundary, and validates physical screen geometry under per-monitor
DPI awareness. Screen rectangles are compared against raw
`DXGI_OUTPUT_DESC::DesktopCoordinates`, including negative virtual-desktop origins, rather than a
pointer-normalized offset. Distinct `HMONITOR` values from a duplicated output are equivalent only
when `GetMonitorInfo` reports an `rcMonitor` exactly equal to those selected-output coordinates.
Without an eligible retained picture, no rectangle is published for a null foreground, the shell
or desktop, Sunshine's own window, an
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
Chromium route checks the actual video for coverage by a dialog as by any other window.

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
browser window identity and coverage.

### Chromium semantic source

Windows Host SBS can bind a Chromium `<video>` observation to one matched color/depth frame. A
supervised helper prefers an optional local browser extension and otherwise obtains semantic
element and foreground-client rectangles through Chromium's IAccessible2 tree.
Sunshine never performs accessibility traversal or waits for the helper on the
capture, inference, encode, or render thread. The host accepts only a fresh, identity-bearing result
from the selected Chrome or Edge root, maps its half-open authority rectangle to an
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
tab on every sample. The first report binds the focused browser window to its process and
document. V4 carries the same layout as V3 for subsequent unfocused updates. Only the same
active tab, document, browser window and native bridge can continue the existing binding.
A different focused browser window takes over a live or suspended binding only after
its actual viewport and player pass the same native selection used for capture. Until
the receiver accepts it, the old document can still refresh. A tiny player, an ambiguous
layout or a clipped strip in another window cannot cancel it. A negative sample in
the retained window still withdraws its own geometry. When a browser takes focus
and covers the player, the helper drops the old geometry and invalidates the
accessibility walk. The document keeps its original refresh deadline. Resumption
requires a new sample from the same document, bridge, process and window.
While a sibling browser covers the player, fresh reports maintain its binding
without interrupting the sibling's accessibility scan.
The host checks actual window coverage on every crop. A confirmed page change
retires the binding for that window. The bridge echoes the numeric
document token, sample time and acceptance bit for focused reports. Releases include
the document token so a late cancellation cannot revoke a different window.
A visible player can supply geometry during network loading,
before metadata arrives. An existing element keeps its player ID across media loads.
Each report checks its current layout, including clipping and visibility. A page
hide releases the document. Moving keyboard focus to the address bar leaves a
visible player eligible. The worker validates each document independently so an
outgoing tab's late release cannot cancel the incoming tab's validation. Tab
activation requests a sample immediately and again after 80 ms to cover a late
Windows page event. Existing tabs still require a refresh after extension reload.

When the last visible player scrolls away, the worker immediately withdraws all
geometry. Only the `no-visible-player` release can retain the document binding
for up to four seconds. The worker, native bridge and receiver check that binding
independently. A new sample in the same active tab can then restore a visible
player without keyboard focus. A hidden page, another rejection, a changed tab,
document, window, process or bridge, or expiry requires a fresh focused binding.
An unfocused continuation cannot initialize a new receiver.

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
Changes to a single player's ancestor styles and a pointer entering its controls can
wake a dormant player. Pointer crossings are coalesced for 250 ms. While the worker
checks the active tab, more samples from that document update the pending geometry.
The check keeps its original deadline, so steady scrolling cannot starve delivery.

An emptied element with no media source withdraws its bounds. During a new load,
a visible player reports clip ID zero. This revokes subtitle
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

The helper independently checks the selected process, client and renderer viewport.
The extension reports physical offsets relative to the top-level viewport. The
browser message includes both the full element and its visible intersection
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

For an ordinary opaque overlay the same HTML element must precede the player
at all five points and its visible background must span the whole fitted picture.
The check requires a single axis-aligned box with an opaque sRGB background
and no uncertain clipping, masking, rounding or compositing. It keeps the
player in the ranking with an empty picture until the cover disappears. Small
controls, translucent layers and missing hit-test evidence leave it eligible.
Layers excluded from hit testing by `pointer-events: none` can go undetected.
When an iframe or a tie requires accessibility verification, a fresh empty
picture also vetoes the matching top-level accessibility rectangle for that
window. A replacement with identical bounds can still qualify when IA2 verifies
a nested document and a reported iframe contains its visible player. The helper
applies that distinction when ranking a tie and when refreshing cached geometry.

The extension applies the same visibility check to embedded frames and reports
up to sixteen distinct visible iframe rectangles without reading their contents.
Each layout sample shares point queries across layers and uses at most eighty
additional queries for iframes. With more than sixteen frames, the script can
skip rectangles below the minimum possible client area threshold. Unproven
coverage keeps the frame as a constraint. More than sixteen distinct surviving
constraints require accessibility verification. For one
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

The private helper's V3 geometry records include the verified physical browser client
bounds and whether the usable rectangle clips the player. The media field is the
extension's clip ID or `ia2` for accessibility, which has no clip identity. V1 negative
observations and older V1/V2 geometry remain readable. On capture, a changed client
rectangle invalidates V3 geometry even when the old crop still fits in the new window.
Fullscreen must cover precisely the verified client. This check also applies to cached
accessibility observations.

Extension 0.6.3 sends V5 (focused) or V6 (continuation) geometry to the native bridge.
Each player also reports its visible video pixels. Fit the intrinsic media size into the
CSS content box using `object-fit` and `object-position`, snap the origin and extent to
device pixels, then intersect with the visible player. Paint containment clips both axes.
Fitting before clipping avoids a change in scale while scrolling. Four zeros mean unknown
geometry. Four minus ones mean the visible box contains no video pixels, for example
when only matte remains after scrolling, a poster is still visible or an opaque
overlay covers the picture. Rank the player
before withdrawing its video geometry so a smaller ad cannot take its place.
The helper checks containment and passes the selected
picture in screen coordinates in a V4 positive record. V3 records remain usable when
the inner rectangle is unknown. A confirmed player can then use its own visible rectangle.
The extension cannot distinguish encoded mattes from the rest of the decoded image.
After a helper heartbeat timeout, even identical geometry needs a fresh capture.

A visible Chromium rendering child must match the viewport dimensions within two pixels, or
the viewport must match the complete client. The ordinary selection rules below
choose among up to sixteen videos. A new report can interrupt an accessibility walk.
The extension sends heartbeats every 250 ms while active. A release, expired report
(800 ms), tab change or failed validation retires extension authority.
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
uses full-frame depth until the player is visible again.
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
semantic identity and publishes the client rectangle. The helper keeps querying the established
browser after focus moves. Only its active document is eligible. A paused video can keep its
identity. An audit that discovers smaller videos leaves the same unique winner in place when
its document, element and bounds are unchanged.

Within the tracked browser window, a confirmed tab selection on the browser root or a
hidden Chromium render widget revokes the previous video. The helper pumps these events
during the normal refresh wait. It discards any in-progress census and forgets the window's
retained objects, since the previous tab can still report its old geometry. Ordinary page controls and unrelated child
visibility changes remain advisory. The helper logs the event type and age at revocation
as a diagnostic note. This measures time since the Windows event, excluding display latency.

For the four most recent established documents the helper keeps child indices from the
browser root to the video, the owning document's depth, both identities and the verified
viewport. These hints expire after ten minutes. On a tab switch it skips the outgoing
document and follows matching paths from a freshly opened browser root in the same
window, process and client geometry. It checks the live document and video identities,
availability, tag, viewport and fullscreen classification. The search has a 50 ms budget
between provider calls. A browser root or page change during the lookup vetoes the result.
On success the next tick runs immediately and must independently refresh the provisional
selection. The helper publishes that result before auditing the whole page, logging
`returning tab verified` and the age of the switch event. The host still requires fresh
desktop content. A miss takes the ordinary complete census route. A complete negative
census revokes live authority and removes hints for the documents it inspected, including
nested documents. Visiting a page without video preserves paths to other tabs in the same
window. Returning to one of them still requires fresh verification from the selected root.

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
complete no-video or windowed ambiguity revokes an existing selection immediately. Browser
root changes veto the selection, while unrelated descendant-object churn only requests a coalesced
three-second audit. When the same document loses a verified video or clips it to a narrow strip,
the next audit requested by page activity can start after 200 ms. Activity during the census
counts. Another empty result restores the ordinary cadence. On the first uncached provider failure,
the helper schedules a retry after
100 ms. Repeated failures and other incomplete traversals use a one-second retry. Confirmed
accessibility unavailability retains the 15-second backoff.

A selection that had been established is not forgotten when it is dropped for a browser root or
geometry change or a failed refresh: the helper keeps it, with its retained document and video
objects, for each of the last four browser windows and for at most ten minutes. When such a
window is in front and nothing is selected, the helper asks those objects again before any
census. If they are the same available document and video, it stages the selection from them
with the geometry they have now, exactly as a census stages one: provisional, published only
after the next tick's exact refresh, and followed at once by a census as its audit, which keeps
it, replaces it or revokes it by the rules above. After a browser root change the remembered
objects have one attempt. A census that finds no video to select also forgets what was
remembered for its window. A selection staged again three times in a row without
being established, as on a page whose geometry never rests, is not remembered again: the census
takes over.

When the same page loads a new clip, the established player can briefly lose its bounds
or accessibility state. The helper revokes the old selection immediately. After a failed
poll it retries the player after 20 ms. If a full scan is running, its regular checkpoints
can retry the player while the scan continues. Each retry requires the same browser root
generation, window, process, document and video. If the retained objects stop answering,
the helper can reopen the saved path from the live root for that exact identity.
It recomputes the visible rectangle and independently refreshes the provisional selection
before publishing. The host still requires a fresh frame for the new geometry observation.
The helper logs `same-page player verified` with attempts and elapsed recovery time.
A retry series ends after two seconds or twenty attempts. A page change or complete
negative census vetoes recovery. Partial candidates from the scan remain private.

If a complete scan sees the same document and no video nodes after a sole windowed
player disappeared, the helper can retain its child indices and IDs separately for five
seconds. It drops the video rectangle, live objects and tab history for the inspected
document. Fresh activity can trigger a lookup from the current root every 200 ms at
most. This also works during the next scan. It must find the same window, process,
client, document and player. A page switch or a competing player cancels the lookup.
The helper computes the current visible bounds, checks them independently before
publication and immediately audits the page. An audit that already visited a player
before it moved can re-read that candidate's own live objects before ranking the
complete set. A cached rectangle alone cannot restore a crop.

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
`warming` until the complete census and next-tick exact refresh succeed. Browser root changes abort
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

Immediately before attribution, the host checks that the helper HWND still exists, matches the
visible picture root and belongs to the reported process. The post-copy observation must be
fresh at attribution and the geometry run must predate the captured content. No COM traversal
runs on the stream thread.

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
HWND, selected content rectangle}` run. A newly selected, moved, resized, or structurally changed
client cannot authorize content presented before that run began; the Desktop
Duplication content timestamp must be at least as new as the run. The root and geometry must still
be current when bound. This one-observation continuity gate prevents an Alt-Tab or window move from
attaching new geometry to old pixels while avoiding a blocking drain or second capture. The current
root/client is also sampled while inference is busy. Every ROI matched slot carries that exact live
observation generation. Coverage, movement, resize and monitor changes revoke older pending
completions and cached ROI output before warp or dump. A pure translation may reuse the DAV2
analysis history for a newly authorized source at the new position.

During the native USER32 interactive move/size loop, Host SBS withdraws window-region authority and
continues full-source 3D for the current captured display instead of chasing a moving client
rectangle. DAV2 and the depth passes keep their normal full-frame behavior. The optional subtitle branch is suppressed as described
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

The client also exposes Dump 3D in Game 3D. For a game that shows its own 3D it uses a separate
[native-game diagnostic package](reshade-sbs.md#dump-3d-diagnostics) containing the add-on's
actual inputs and SL/NGX observations; the AI-specific schema and authentication below do not
apply to it. A Game request never initializes the AI estimator to manufacture a dump. While the host
itself converts the game in front, the button gives the package described here.

Dump 3D records one matched current-contract frame: source/model/public raw-model evidence,
authenticated analysis-region placement, the depth fields and the drawn map, the depth-health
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
  therefore bend the background beside them unless temporal or synthesized fill is added.
- 98 % of 1200 clear cuts in 13 films are found in the very picture. A missed one leaves the depth
  0.1 to 0.4 % of the width off, and it settles within a second. A false one, about one in 37 s and
  almost always in flashes, lets the depth and the letters jump to their new place.
- The calming sees movement only in the picture. Where a surface and its surroundings have no
  structure at all, its relief lags behind when it moves. So does the depth of a thin thing that is
  as bright as what is behind it.
- Flat drawings and patterns get less depth from the page factor.
- The ROI route uses at most one current-output region. Chromium accessibility exposes a semantic
  element box, not exact composited visibility. When that route is unavailable, the generic
  foreground-client route analyzes either its high-confidence structural content child or the
  complete client. Single-surface/custom-drawn chrome, overlays inside the selected content child,
  and ambiguous layouts remain included. It does not classify applications or reconstruct pixels
  hidden by other windows. Shell, desktop, invalid, stale, spanning and covered-window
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
  that marked text is dialogue. Text the mask misses gets no protection, and scene pixels it marks
  become part of a flat piece. A logo outside the model's supported corners may be missed.
- Texts can merge or split as the matte changes. Joined for one picture, the farther one jumps to the
  depth of the nearer one and takes one to two seconds to go back.
- A line can stand behind the scene for a moment when something comes forward quickly, and further in
  front than it needs to for a second or two when something near has left the place under it.
- Deterministic synthetic fixtures and native GPU sequences establish bounded implementation
  behavior; they do not measure the real-video distribution or a production false-positive rate.
  HDR, fades, stylized subtitles, false positives, cross-GPU timing, and Galaxy XR visual acceptance
  still require real-video qualification. Host SBS does not reconstruct unoccluded video behind the
  subtitle.
- Unsupported model or fitted-tensor setup is rejected before Host SBS starts. A bad per-frame
  shader/state/field identity renders that current frame flat rather than attempting a best-effort
  geometry fallback.
