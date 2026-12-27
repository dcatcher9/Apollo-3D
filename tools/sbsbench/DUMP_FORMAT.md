# Dump 3D format

Dump 3D is one atomic, matched-frame diagnostic package for the authenticated Host SBS V2 path.
The canonical geometry/metric reader accepts schema 55 only. Schema 55 records the rows a frame's
text mask covers (`subtitle_conditioning.mask_rows`), which are the text's own rows when the host
was given the mask, and its GPU trace no longer names a held reuse. Schema 53 and every earlier
schema are historical artifacts and are rejected by the current reader; schema 52 and earlier
describe subtitles as lines and rectangles, which the host no longer produces. Retired
SLR3--SLR9, GST/OGR/ORS, and offline overlay-detector packages are intentionally unsupported.

## Game 3D text layers

For a Game 3D draw with separated text, schema 55 records
`subtitle_conditioning.mode = game-text-layers-v2` and protection `ink-p95-overlay`.
The reader also accepts v1 with its original `screen-plane-overlay` protection.
The depth source and the
inverse warp use the cleaned scene (`source.png` and native `render_source.bin`).
`depth_input_source.png` shows the exact analysis rectangle. The final `sbs.png`
includes the text composited after the scene warp. In v2 the shared text disparity is
the signed nearest-rank P95 of post-limit Base at visible, successfully separated ink
centres, in analysis-local U before embedding. The inverse map
describes the scene only. Ordinary group replay cannot recreate this last blend.

The optional full-source snapshots `game_original.bin` and `game_ink.bin` use
the render source's transfer and native format. The latter stores premultiplied
RGBA in that format, including coverage. The corresponding PNGs preview the original
capture and text over black. The helper's visible matte stays in band coordinates.
`game_background_kind.u8` has one byte per full-source pixel in row-major order.
Zero means unchanged, one estimated from nearby scene pixels, and three left
unresolved. The GPU counts are reported
under `background_pixels` in `subtitle_conditioning.json`. A null count means
the map could not be collected. Only an older package can hold two, recovered using
a pre-text copy that the game's helper offered, or a true `native_input`, which alone says
that it offered one. Check artifact availability in
`actual_draw_evidence.json` before reading optional files.

## Current package

`dump_manifest.json` binds the exact source frame, analysis domain, model/preprocess provenance,
Depth Coordinate V2 contract and shader closures, renderer selection, dimensions, artifact
availability, and SHA-256 hashes of numeric and state authority files. `capture_status` is
`complete` and `published_atomically` is `true`; a later frame never impersonates an unavailable
requested frame. The manifest's V2 state summary is an exact authenticated mirror of the required
`v2_state.json`, whose frame-valid bit is cross-checked against the required same-frame
`v2_frame_stats.json`, including mandatory P05/P95 histogram authority. The root
`matched_observation_timestamp_us` is a positive uint64 source-transaction clock from the completed
publication; it must match the optional ring's matched record. It is independent of GPU state and
never inferred from the camera or subtitle accepted clock.

The core package contains:

| Artifact | Authority |
|---|---|
| `source.png` | Matched full-source color preview |
| `depth_input_source.png` | Exact full-source preview, or post-completion reconstruction of the logical window-region analysis source; diagnostic only |
| `depth_input_region.json` | Required half-open analysis-domain and ROI/full-source placement |
| `model_input.f32`, `model_input_shape.json` | Exact fused public model input and calibrated high-resolution preprocess authority |
| `raw_depth.f32` | Exact fused `refined_depth` output on the same high grid as `model_input` |
| `v2_coordinate.f32` | Required exact unbounded canonical-coordinate diagnostic; never renderer authority |
| `v2_candidate_parallax.f32` | Pre-limiter V2 candidate |
| `v2_vertical_majorant.f32` | Vertical upper-envelope diagnostic |
| `v2_vertical_conditioned.f32` | Fixed vertical-share result |
| `v2_final_parallax.f32` | The scene's field after the limiter: the one final field, and the field the ordinary mapping reads. Text is never in it |
| `v2_state.json`, `v2_frame_stats.json` | Typed V2 state and current-frame statistics |
| `warp_map.f32` | Legacy analytic selected pre-saturation source-U diagnostic; dimensions, layout, validity, clamp, and derivation semantics live in manifest `warp_map_contract`; required for ROI packages. Shared-warp packages explicitly deny it actual-render authority. |
| `warp_mask.png` | Authenticated finite-source boundary evidence; required with `warp_map.f32` for ROI packages |
| `window_region.json` | Required semantic observation for ROI packages |
| `sbs.png` | Packed stereo preview |
| `subtitle_conditioning.json` | Required descriptor of what protects text in the frame: canonical `none`, or `text-groups-v1` |
| `text_identity.u32` | Only when active: the 32 words that name the observation the text mask is of |
| `text_band.rgba16f` | Only when active: the band the mask was made from, at native size, as display colour |
| `render_source.bin` | Only when active: exact tightly packed rendered native color; the manifest keeps its format and dimensions |
| `actual_draw_M.u32` | Optional native text matte used by group preparation |
| `actual_eye_field.f32` | Optional actual t15 grid, left eye above right eye |
| `gpu_trace_ring.u32` | Optional raw diagnostic history of the last 300 accepted-root completions; available only when diagnostics was enabled before reproduction |
| `gpu_trace.json` | Optional chronological decode of the authenticated raw GPU trace |
| `gpu_trace_contract.json` | Optional exact trace offsets, enums, receipt ABI, and shader provenance |

Scalar `.f32` files are little-endian float32; `.u32` and `.rgba16f` contain raw little-endian
uint32 and float16 RGBA respectively. Schema 55 accepts the canonical inactive descriptor or the
one current `text-groups-v1` package. An active descriptor binds the exact current generated Depth
Coordinate V2 identity and producer closure, the mask's maker (the text mask network's
provenance and its passes, or for a mask the host was given the passes that make its matte, with
their own source closure), the mask rows and three artifact roles (identity, band,
scene field) with typed dimensions, exact byte counts and SHA-256
hashes. The generated contract
is the sole owner of those live identities and numeric policy values, and
[Host SBS](../../docs/host-sbs.md) is the sole owner of the runtime behaviour; this dump-format
document copies neither. No retired layout is preserved or reinterpreted: a manifest that names
an artifact of the line-and-rectangle chain is rejected.

The current typed `v2_frame_stats.json` schema `3` binds twelve words: the existing eight
statistic words and a four-word P05/P95/validity/bin-width tail. The generated geometry contract
owns their exact names, order and meaning. The tail is the GPU histogram result, not a percentile
recomputed by the dump writer; unavailable tail authority is canonical zero. This frame-statistics
schema is separate from the shared `warp_map_contract` schema described below.

Schema 55 authenticates one capture grid across `model_input`, `raw_depth`, and every V2 field. A
production package uses one exact supported convex-2x high shape; halving both dimensions must
recover an exact calibrated embedded DAV2 shape. The capture-time model provenance continues to authenticate that embedded DAV2
identity and derived coarse calibration, while the public numeric artifacts remain high-resolution.
A split coarse/high package, an arbitrary enlarged grid, or a high package without this exact
half-shape relation is rejected rather than reinterpreted.

## Selected map and the scene's field

The ordinary inverse uses the same t15 eye grid for colour, `warp_map.f32` and
`warp_mask.png`. The normalized pre-clamp U and finite-source boundary retain their
existing encodings. `render_enabled` records eligibility for text processing. A valid
matte can have no groups after filtering, and a group can have zero weight.

The producer's immutable `v2_final_parallax.f32` remains the calibrated Base
field verified against the limiter. When present, `actual_eye_field.f32` records the
draw's stacked per-eye grid, including any group conditioning. It does not replace
Base in the producer contract.

### Focus subtitle diagnostics

On a Focus request, inspect `actual_draw_evidence.json` → `focus`. The observed
`focus-v2` program sets `applied` to true. A fallback records the actual program,
`applied=false` and no Focus counters. `sbs.png` shows the actual packed draw
before encoding, using the standard SDR or HDR preview transfer. `source.png`
remains the draw input. `focus_text.png` visualizes the optional second render
target `focus_text_routes.u8` at packed resolution. Black (0) means no marked
sample, red (1) a rejected observation identity, orange (2) no marked texel
passed the reference colour check, and green (3) preserved original colour.
The diagnostic concerns embedded text. A separated game overlay is added later.

`focus_text_counts.u32` contains ten little-endian words. The first two count
marked and verified native matte texels. The next two triples count samples
rejected by identity, rejected by colour and protected, first left then right.
The last two words report a bound enabled mask and valid identity. The JSON
`counts` object mirrors these values. A missing readback is null. With no mask
bound the zero counts say nothing about detection. Native counts and packed
samples have different grids and can differ even for a perfect match.
The same live counters are sampled asynchronously in the `Focus subtitles` log.

### Actual scene draw observation

`actual_draw_evidence.json` schema 3 records the pixel shader, b2/b3, the optional
matte consumed at compute t3 and the eye field bound at pixel t15. A group shader
closure identifies the preparation when the observed field matches its output.
The ordinary renderer attribution remains schema 2. Legacy pin-band draws are no
longer accepted by the current dump reader.

## Text protection

The mask marks native pixels as text or corner logos. The depth grid supplies connectivity
and the 128-cell size filter. Only marked native pixels that still match the source band
contribute bilinear Base samples to a group's P05 and P95. Only these pixels receive the
target before the ordinary slope limit and inverse warp.

A Game 3D text game gives the host its own text instead ([Host SBS](../../docs/host-sbs.md) owns
that route). Its package is the ordinary Host package: the same records, artifacts and checks,
with no file or renderer kind of its own. Only the rows differ. The given mask covers the rows
its text is in, not the whole picture, so `mask_rows.given` is `true`, the identity names those
rows, and the band and the matte have that many rows. The mask network does not run for such a
frame: its root asks for an observation without the network.

Active packages use `text-groups-v1`.

- **The mask's rows**, `subtitle_conditioning.mask_rows`: `top` and `count` are the first row
  and the number of rows of the analysed picture that the matte and the band cover, and `given`
  says whether they are the rows of a mask the host was given. When `given` is `false` they are
  the mask network's band, the whole picture, and the reader requires exactly that band. When it is `true`
  they must lie inside the picture, and the picture must be one that can have a band. An
  inactive package has `mask_rows` null.
- For a network mask, the input and output shapes must agree with the analysed picture's
  aspect ratio under the [host's shape selection rule](../../docs/host-sbs.md#text-mask).
  A single dump can establish which profiles could be held at a boundary. It cannot prove
  which one the preceding frame selected. A given mask has no network profile.
- **The identity** in `text_identity.u32` contains 32 words (schema 6, tag SCT6).
  Words 2 and 23 indicate a current mask. Words 4–7 bind frame and analysis
  generation, 8–13 the source, crop and field and 16–19 the tensor content.
  Words 20–21 are the depth owner time, 22 the recipe, 24–25 the publication time,
  26 the scene readiness and 27 the helper mask's ink bit. Words 3, 14–15 and 28–31
  are reserved zero. An empty current matte is valid.

The optional native matte reports actual coverage. The verifier checks the matched
observation, tensor content, scene owner and exact byte sizes of the source and band.
A reused depth owner can predate the text publication.

## Diagnostic GPU completion trace

Schema 55 may carry a diagnostic-only 300-slot GPU completion ring. It records completed accepted
depth roots, not source frames, presentation frames, busy drops, or every captured desktop update.
Each 122-word (488-byte) record binds an exact trace ordinal, matched frame, analysis generation,
analysis-domain tag, transaction token, analysis-source and live-field extents, the immutable
64-word postprocessed transaction snapshot and the 32-word text identity.
The authenticated RQST/CBRG token, cookies, work disposition, optional OOCR
marker, and submission class determine `infer`, `reuse`, or `invalid`; a force-class reuse receipt
is invalid, never inferred as reuse. Legal work is `0` for a completion that does no subtitle
work, `1` for a root whose mask network runs, or `2` for a root without it. `OOCR` is valid only
for work `1`, on infer and on reuse alike, and is absent for work `0`/`2`. Retired independent
due values `8`/`16` are invalid. Subtitle disposition is cross-checked against expected work,
host outcome, raw flags and the authenticated device receipt. A reuse is classified like an
infer: `optional_text_mask` when the mask network's child ran, otherwise `abstention`, with the
text identity of its own frame. The value `5`, once a reuse that held the
earlier frame's text, is retired: it has no name, nothing writes it, the trace contract lists it
under `enums.retired_subtitle_disposition_values`, and the reader rejects a record that carries
it. `invalid` stays `6`. Only a GPU-undecided root can reuse, so a reuse cannot claim a
host-proven subtitle publication.

The trace format keeps its names. The flag `text_mask_record_submitted` says that the mask network's
child of the root was consumed. The disposition and work value named `optional_text_mask` is the root
whose mask network ran, and `abstention` is the root without it. The mask network's abstention
cannot claim a current network mask. A root
that asked for an observation without the network (work `2`) can instead have been given its
mask, and that abstention can hold text. The ring does not record that a mask was given. The
reader therefore holds the dump's own record to the package: its abstention may be usable or
hold text only when `mask_rows.given` is `true`, and a package with given rows requires work
`2`. An earlier record is held only to the work it asked for, because a text game's frames have
a given mask only while the game shows text.

The shared live/offline policy lets the near-identical detector decide depth reuse without a time
or hold-count expiry, and text never forces an inference. Every changed candidate names the true
infer owner, never the newer completed color publication. Known completed lineage requires an
exact current completion receipt and valid route/time ordering. Exact unchanged DDup deliveries
submit no root; if B reused A's depth and remains static, it may keep A's depth and its own text
observation indefinitely without a final refresh. Offline changed-source replay does not cover
that idle behavior. Replay request policy schema `7` authenticates this policy; the dump and
trace record layouts are unchanged. Long reuse chains must still preserve the depth and the
scene's final field exactly, while every reuse records its own text observation.

The ring writer invalidates the header tag before overwriting any slot, commits payload before the
record tag, then updates the cursor and republishes the header tag last. The reader reconstructs
wrap from `next_sequence`, `next_slot`, and `committed_count`, rejects torn/non-consecutive records,
and requires a record matching the dump frame, generation, full analysis-domain hash, analysis
extent, field extent, and domain-reset bit. `dump_forced_at_enqueue` is perturbation provenance:
it is false when a dump request harvests a root that was already pending, and is therefore not a
requirement for the matched record.

Ring schema 6, contract schema 8 and decoded schema 10 carry the completed text identity
at words 88–119 and source timestamp at 120–121. Suppressed records ignore the identity
section. The raw ring, decoded JSON and trace contract are SHA-256-bound.


Trace setup, staging, validation, or publication failure makes all three artifacts canonically
unavailable and never rejects or weakens the core Dump 3D package. With diagnostics disabled the
trace shader/resources are not created and no append, copy, or dispatch runs; enabling Dump 3D
afterward cannot recover prior history. With diagnostics enabled, the trace still adds no per-frame
CPU map, readback, query, or synchronization and has no rendering authority.

## Group planes

Groups are rebuilt for each observation. A group uses the P05 and P95 of the Base
parallax sampled at its marked source pixel centres. The native per-eye field gets
the weighted P95 target at those pixels before the ordinary slope limit and warp.
Trace records describe the mask and its owner. Use the benchmark's `--text-groups`
and `--text-group-planes` sidecars to check actual membership and quantiles.

## Analysis domains and window provenance

A full-source package uses analysis generation zero. A window-region package binds a nonzero
analysis generation, the exact uncropped source rectangle, tensor extent, centered integer
contain-fit `tensor_content_rect_px`, edge-replicated excluded padding fraction, unit conversion,
and outside-only video-inverse collar in `depth_input_region.json` schema `4`. The source rectangle is never
stretched or trimmed: a wider region pads above/below and a taller region pads left/right. Padding
does not participate in model statistics or in group statistics;
ordinary published fields extend the nearest content boundary through it. The renderer clamps
sampling to centers of the real-content rectangle, so synthetic padding cannot change edge-video
geometry. Crop-local depth must never be interpreted as a full-source field. Ordinary required
full-source inverse maps prove that samples beyond the conservative collar return to identity.

Parallax fields are signed one-eye U offsets in the analysis source's coordinate system. A window
ROI field value becomes source pixels by multiplying by the inference/source-ROI width, not the
padded tensor width or full captured width. Its embedding into full-source U uses the authenticated
`full_source_parallax_scale`. In contrast, `warp_map.f32` and the native ownership diagnostic's U
channels are normalized full-captured-source coordinates; multiply their signed difference from
destination identity by the full captured width to measure one-eye source pixels. A binocular
separation is twice a symmetric one-eye offset; these units must not be mixed.

The sole adaptive policy (diagnostic identity3) defaults to the linear Candidate
`clamp(mapping_gain*((raw-zero)/D + zero_adjustment), -0.04, +0.04)`.
Current packages record `parallax_v2_volume` in `meta.txt` (0 or 1). When enabled, the
[local relief correction](../../docs/host-sbs.md#local-volume-experiment) enters before the
clamp. Tune 12 and later use depth, camera state, analysis domain and pad settings independently
of Focus. Earlier Volume producers also required the matching RVM matte. Check the
producer identity before comparing packages.
The coordinate artifact remains the unmodified camera coordinate. In both cases
the stored Candidate is the limiter replay input.
The camera's requested gain remains tied to pad strength. The mapping stage multiplies it
by the [window multiplier](../../docs/host-sbs.md) before limiting. New live dumps record
`parallax_v2_window_multiplier`, `parallax_v2_mapping_gain` and the matched observation's
`parallax_v2_zero_adjustment` in `meta.txt`. Older dumps without the adjustment cannot
establish the vertical pad position. State word 26 (`gain_pending_floor_ratio_bits`) is normally zero.
On an initialized, disarmed camera it can carry the previous floor ratio as FP32 bits
until a valid observation applies the pending horizontal adjustment.
Earlier dumps used a multiplier of one.
Candidate and the post-limiter field remain separate actual numeric artifacts.
The signed hard endpoint is in analysis-source U; it does not bypass the native slope/shear guards.
Older with-curve experiment artifacts retain their original geometry identity and mapping and
cannot be relabeled as the linear candidate.

All current ROI packages use `warp_map_contract` schema `3`.
The map is the ordinary authenticated Base inverse embedded into the full capture.
Base retains its slope-limited outside-only collar. `warp_mask.png` red marks finite-source
boundary extrapolation; green and blue are zero. There are no source-kind or visibility flags,
static-rim samples, or synthetic interior fill paths. Nearby browser pixels may move within the
collar; only samples beyond its bounded support must be at zero displacement.

Both eyes sample one coordinate from the original full matched source, preserving source V. Positive
foreground can project outside the video rectangle without being flattened at the ROI boundary.
Continuous sampling can stretch browser background into a retracted edge; it cannot recover source
video pixels or a foreground outline cut off by the original image. Historical layered schema 3/4
packages retain their original identities and must be verified using their frozen original source;
they cannot be relabeled as the current selected-map renderer.

For a fused ROI, validate the full capture and select the calibrated DAV2 grid from the measured
window rectangle. Maximize the integer contain-fit area fraction over the authenticated profiles.
Ties prefer the full capture grid, then calibration order. A square can use 434×434. For a fused
package, each half-open content-rectangle coordinate is then multiplied by exactly two; padding
fraction is inherited from the coarse plan. Independently rounding a second fit on the high grid is
not an accepted equivalent.

`window_region.json` schema `1` is the matched-frame provenance behind that planner input, not an
independent geometry or renderer authority. Its `authority_kind` is decisive:

- `chromium-video` requires HWND, PID, observer generation, and nonzero Chromium document/video
  identities. Its freshness is the age of the latest semantic observation.
- `foreground-client` requires HWND, PID, and observer generation, while document/video identities
  are exactly zero because a native foreground window has no DOM identity. Its freshness is the age
  of the latest native foreground-window observation.

Both kinds bind the same half-open matched-source rectangle, source extent, causality checks, and
exact deterministic integer contain-fit planner validation. An authoritative window-region package requires
observer status `ok` and mapping status `ok`; diagnostic full-source packages may additionally
carry available Chromium `ok-fullscreen` provenance. Non-authoritative/unavailable statuses remain
diagnostic strings and never grant ROI authority.

## Strict verification

The maintained reader:

1. rejects every manifest schema except the current one;
2. checks exact DVC2 contract/tag/source-closure bindings;
3. verifies every required content hash and numeric extent, including one common calibrated coarse
   grid or exact supported convex-2x high grid and its derived embedded-DAV2 half shape;
4. replays the schema-selected limiter from the candidate over the full tensor: serial float32 for
   lines up to 32 elements, otherwise conservative Q30 upper/lower envelopes and horizontal
   majorant with the authenticated 75/25 float32 share, using content width for both steps;
5. requires `v2_final_parallax.f32` to be that exact limiter replay, with or without text, and
   binds the selected-map schema and exact boolean draw permission;
6. validates ROI placement, authority-specific window identity, inverse-map geometry, and the exterior
   zero-plane evidence; and
7. validates canonical inactive metadata, or the exact current text-mask descriptor: mask network
   provenance, the mask and identity passes, the mask's rows (the whole picture, or given rows
   inside the picture), artifact roles, dimensions, byte counts and hashes;
8. when text protection is active, checks SCT6 against the completed frame, generation,
   source, mask rows, field, content and scene clock. The retained scene clock can predate
   the current observation on depth reuse.
9. validates the band's and the exact native render source's layout and bytes without substituting
   preview equality, and reports the actual draw's matte against the dumped observation; and
10. when the optional GPU trace is available, authenticates all three hashes, the exact trace shader
   closure and ABI document, chronological wrap/commit structure, raw branch/mask-network proof,
   matched analysis domain, that an abstention holds text only for a given mask, and bit-for-bit
   decoded JSON. An unavailable trace remains valid optional state.

Use `.f32` artifacts for quantitative work. Schema 55 does not package scalar/heat preview PNGs or
per-field shape sidecars. The sole retained shape sidecar, `model_input_shape.json`, is calibrated
preprocess authority rather than a preview description. On a fused capture it describes the sole
high input; the embedded DAV2 calibration is derived from its exact half shape. Float dimensions live in
`dump_manifest.json`; inverse-map semantics live in its `warp_map_contract`. The package retains
the color/evidence PNGs `source.png`, `depth_input_source.png`, `sbs.png` and, when available,
`warp_mask.png` and `focus_text.png`.

A production package carries `composite_runtime_provenance` schema 2 and authenticates the frozen fused
ONNX, embedded DAV2, ZipDepth checkpoint, preprocess closure, engine recipe/artifact, and active
engine manifest as one record. Missing or stale composite evidence rejects a high-grid package.
The reader also recognizes the calibrated one-grid DAV2 diagnostic shape under the same current
schema and provenance checks; it is not a live or conversion runtime fallback. Historical schema-40
packages require their original evaluator snapshot and are rejected by the current reader.

Generate a non-authoritative diagnostic preview outside the atomic package when needed:

```powershell
E:\ApolloDev\modelopt-py312\Scripts\python.exe tools/sbsbench/generate_dump_previews.py `
  E:/ApolloDev/sbs_dump/dump_2026... v2_final_parallax.f32 `
  --output-dir E:/ApolloDev/sbs_dump_previews/dump_2026...
```

The generator first verifies the complete required geometry/state package and the requested
artifact's manifest SHA-256. A model-input preview additionally authenticates
`model_input_shape.json` before using its normalization parameters. It then derives scalar
grayscale/heat views with finite p2--p98 normalization. Independently stretched previews are
diagnostic and must not be compared as absolute depth values.

## Commands

Validate the Python contract and geometry reader from the repository root:

```powershell
E:\ApolloDev\modelopt-py312\Scripts\python.exe -m unittest tools.sbsbench.test_depth_coordinate_v2_dump_contract
```

Score a capture set with `tools/sbsbench/sbsbench.py`; see [README.md](README.md) for the maintained
evaluation commands and [METRICS.md](METRICS.md) for metric authority.
