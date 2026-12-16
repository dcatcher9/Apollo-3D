# Dump 3D format

Dump 3D is one atomic, matched-frame diagnostic package for the authenticated Host SBS V2 path.
The canonical geometry/metric reader accepts schema 54 only. Schema 54 records the rows a frame's
text mask covers (`subtitle_conditioning.mask_rows`), which are the text's own rows when the host
was given the mask, and its GPU trace no longer names a held reuse. Schema 53 and every earlier
schema are historical artifacts and are rejected by the current reader; schema 52 and earlier
describe subtitles as lines and rectangles, which the host no longer produces. Retired
SLR3--SLR9, GST/OGR/ORS, and offline overlay-detector packages are intentionally unsupported.

## Current package

`dump_manifest.json` binds the exact source frame, analysis domain, model/preprocess provenance,
Depth Coordinate V2 contract and shader closures, renderer selection, dimensions, artifact
availability, and SHA-256 hashes of numeric and state authority files. `capture_status` is
`complete` and `published_atomically` is `true`; a later frame never impersonates an unavailable
requested frame. The manifest's V2 state summary is an exact authenticated mirror of the required
`shadow_state.json`, whose frame-valid bit is cross-checked against the required same-frame
`shadow_frame_stats.json`, including mandatory P05/P95 histogram authority. The root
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
| `shadow_coordinate.f32` | Required exact unbounded canonical-coordinate diagnostic; never renderer authority |
| `shadow_candidate_parallax.f32` | Pre-limiter V2 candidate |
| `shadow_vertical_majorant.f32` | Vertical upper-envelope diagnostic |
| `shadow_vertical_conditioned.f32` | Fixed vertical-share result |
| `shadow_final_parallax.f32` | The scene's field after the limiter: the one final field, and the field the ordinary mapping reads. Text is never in it |
| `shadow_state.json`, `shadow_frame_stats.json` | Typed V2 state and current-frame statistics |
| `warp_map.f32` | Legacy analytic selected pre-saturation source-U diagnostic; dimensions, layout, validity, clamp, and derivation semantics live in manifest `warp_map_contract`; required for ROI packages. Shared-warp packages explicitly deny it actual-render authority. |
| `warp_mask.png` | Authenticated finite-source boundary evidence; required with `warp_map.f32` for ROI packages |
| `window_region.json` | Required semantic observation for ROI packages |
| `sbs.png` | Packed stereo preview |
| `subtitle_conditioning.json` | Required descriptor of what protects text in the frame: canonical `none`, or `text-mask-v1` |
| `subtitle_plane_state.u32` | Only when text protection is active: the 40 words of the text plane's state |
| `subtitle_condition_params.u32`, `subtitle_condition_params.json` | Only when active: the six words the draw reads, and the sidecar that binds them to the identity |
| `text_identity.u32` | Only when active: the 32 words that name the observation the text mask is of |
| `text_band.rgba16f` | Only when active: the band the mask was made from, at native size, as display colour |
| `render_source.bin` | Only when active: exact tightly packed rendered native color; the manifest keeps its format and dimensions |
| `actual_draw_M.u32` | Optional: the text matte the actual draw read (1 where a pixel is protected as text, 2 only as a corner logo); see [Actual shared UI warp observation](#actual-shared-ui-warp-observation) |
| `gpu_trace_ring.u32` | Optional raw diagnostic history of the last 300 accepted-root completions; available only when diagnostics was enabled before reproduction |
| `gpu_trace.json` | Optional chronological decode of the authenticated raw GPU trace |
| `gpu_trace_contract.json` | Optional exact trace offsets, enums, receipt ABI, and shader provenance |

Scalar `.f32` files are little-endian float32; `.u32` and `.rgba16f` contain raw little-endian
uint32 and float16 RGBA respectively. Schema 54 accepts the canonical inactive descriptor or the
one current `text-mask-v1` package. An active descriptor binds the exact current generated Depth
Coordinate V2 identity and producer closure, the mask's maker (the text mask network's
provenance and its passes, or for a mask the host was given the passes that make its matte, with
their own source closure), the plane's passes, the rows the mask covers, and five artifact roles (plane state,
condition, identity, band, scene field) with typed dimensions, exact byte counts and SHA-256
hashes. The generated contract
is the sole owner of those live identities and numeric policy values, and
[Host SBS](../../docs/host-sbs.md) is the sole owner of the runtime behaviour; this dump-format
document copies neither. No retired layout is preserved or reinterpreted: a manifest that names
an artifact of the line-and-rectangle chain is rejected.

The current typed `shadow_frame_stats.json` schema `3` binds twelve words: the existing eight
statistic words and a four-word P05/P95/validity/bin-width tail. The generated geometry contract
owns their exact names, order and meaning. The tail is the GPU histogram result, not a percentile
recomputed by the dump writer; unavailable tail authority is canonical zero. This frame-statistics
schema is separate from the shared `warp_map_contract` schema described below.

Schema 54 authenticates one capture grid across `model_input`, `raw_depth`, and every V2 field. A
production package uses one exact supported convex-2x high shape; halving both dimensions must
recover an exact calibrated embedded DAV2 shape. The capture-time model provenance continues to authenticate that embedded DAV2
identity and derived coarse calibration, while the public numeric artifacts remain high-resolution.
A split coarse/high package, an arbitrary enlarged grid, or a high package without this exact
half-shape relation is rejected rather than reinterpreted.

## Selected map and the scene's field

The required `selected_map` object binds schema 2's ordinary authenticated Base inverse.
It describes `warp_map.f32`, which is an independent Base diagnostic when the actual draw uses
the shared subtitle field. Its required boolean `render_enabled` records the observed shared
subtitle permission independently of the dumped text-protection records; it does not add a
selector to ordinary rendering. `warp_map_contract` schema 3 retains the normalized pre-clamp U
encoding, and `warp_mask.png` classifies the boundary from that same ordinary Base U.
Registration metrics retain their existing geometry and image-quality checks.

There is one final field. `shadow_final_parallax.f32` is the scene's field after the limiter, and
the `final_parallax` object names it as both `artifact` and `warp_input_artifact`. The verifier
replays the limiter from the candidate and requires this field bit for bit, with or without
text: text is never written into a field. A package holds no second "Base" field, and a manifest
that names one is rejected.

### Actual shared UI warp observation

Schema 54 requires version 2 of `renderer.actual_draw_renderer`. Its `ordinary-base-v1`
kind names the authenticated ordinary Base diagnostic. The kind `shared-ui-pin-completed-v2`
binds its production shader closure. When `actual_draw_evidence.json` captures the draw, its
schema-2 `program` repeats the kind. The canonical reader rejects every package of schema 53 or
earlier, and `shared_ui_pin_dump` rejects unversioned attribution and every shared draw of
another kind or shader closure. The per-eye shaders require two bands in left-then-right order.
The draw's own geometry (`actual_shared_pin_geometry.u32`) names the rows of its band, so the
same readback serves the mask network's band (the whole picture) and the rows of a given mask.

A completed text mask draw has one prepare stage, in the draw's own shader closure, and no
receipt: the identity (`text_identity.u32`) authorizes the draw. Its
`actual_draw_evidence.json` has no `shared_pin.model_prepare_source_closure_sha256`, no `t7`
binding role and no `actual_selected_receipt.u32`, and `shared_ui_pin_dump` rejects a draw that
names a prepare stage of its own.

For the shared kind, `mapping_artifacts_match_selected_renderer` is false because `warp_map.f32`
remains the independent Base diagnostic. Its geometry-chain and ROI exterior checks cannot score
or explain the actual shared render.

Schema-2 draw evidence removes the unused `t8` role and `actual_original_legacy_M.u32` artifact.
Current schema-2 evidence also omits the retired `t9`/`t11`/`b4` background roles, their
`actual_background*` artifacts and `background_*` fields, the never-bound `actual_source_C24.u32`
copy with its `source_C24_*` comparison, and `transport_serial`. No draw shader reads those slots.
Readers ignore these keys in older schema-2 captures.
`actual_draw_M.u32` is the only copy of the text matte in the package.
Failure to prepare shared subtitles, or invalid selected authority, preserves usable ordinary Base
with subtitle permission disabled. Invalid or unavailable depth retains the independent flat path.

The actual recorder observes PS bindings immediately before Draw. Requested dumps stage these
additional immutable operands on that same immediate context, before the next draw can overwrite
them. The existing completion event and bounded CPU collection apply; normal streaming performs
no diagnostic readback or additional queue wait.

| Artifact | Observed role |
|---|---|
| `actual_shared_pin_weights.f32` | t12, authorized current native binary pin weights |
| `actual_shared_pin_field.f32` | t13, actual native band after the shared pin scan |
| `actual_shared_pin_rows.u32` | t14, one row flag per native band row, then one header word: 1 when the draw's pin is selected |
| `actual_shared_pin_geometry.u32` | b6, four uint32 words: full-source width/height, native band top/height |
| `actual_shared_pin_map.rgba32f` | Dump-only invocation of the actual shared inverse, packed-output RGBA: pre-clamp source U, source V, contributing pin row, content-valid bit |
| `actual_shared_pin_boundary.rgba32f` | Same inverse's finite-source boundary, RGBA: boundary bit, zero, zero, one |

Fields and weights are `R32_FLOAT` at full-source width by twice the native band height: the
band as the left eye is drawn, then as the right eye is drawn, each built from that eye's field of
the eye-specific limiter ([Host SBS](../../docs/host-sbs.md)). The reader requires both copies
and reports `eye_copies` as 2. Rows are
`R32_UINT`, width one by band-height-plus-one. Map and boundary are `RGBA32F` at the exact packed
output dimensions. Invalid content map pixels carry `(-1,-1,0,0)`; boundary pixels always have
alpha one. The row header records whether the state, SCT, SCP and source authorized the pin for
that immutable draw; the per-pixel colour check still decides each pixel. The reader reports it
as `pin_authorized`. Every diagnostic has its own availability,
byte count, layout and SHA-256. Optional staging failure is recorded as unavailable and never
authorizes substitution of the legacy map.

`shared_ui_pin_dump.verify` joins the manifest, observed draw identity/clock/closure, all readback
hashes, shapes, binary weights and row flags, and actual map/boundary channels. Its
`load_actual_map` returns the authenticated shared source-U plane for numeric inspection and
rejects incomplete readbacks. It does not implement a CPU pin-scan replica or claim missing
background truth. `replay_depth_mapping_v2.py` remains a fresh raw-depth experiment, not an exact
replay of this captured compositor; its capture summary retains the shared-renderer attribution.

## Text protection

Text is protected per pixel. The text mask network marks the pixels of the whole picture
that are text, and the matte made from its output holds 1 where a pixel is protected as text and 2
where only a corner logo protects it. Every
marked pixel is protected directly by the draw, which holds it at one plane in front of the
scene. There are no lines, boxes or rectangles anywhere in the package, and no record of text
positions other than the matte.

A Game 3D text game gives the host its own text instead ([Host SBS](../../docs/host-sbs.md) owns
that route). Its package is the ordinary Host package: the same records, artifacts and checks,
with no file or renderer kind of its own. Only the rows differ. The given mask covers the rows
its text is in, not the whole picture, so `mask_rows.given` is `true`, the identity names those
rows, and the band and the matte have that many rows. The mask network does not run for such a
frame: its root asks for an observation without the network.

The plane comes from the scene under the protected pixels: each protected source pixel reads the
scene's field at the cell its centre falls in, and the plane is the first level that leaves few
enough of those pixels behind the scene. [Host SBS](../../docs/host-sbs.md) owns that rule.

An active package (`subtitle_conditioning.mode` is `text-mask-v1`) records:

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
- **The plane's state**, `subtitle_plane_state.u32`: 40 little-endian words, tag `UIP4`.
  Word 2 is 1 when the observation's mask and depth are both usable. Word 3 is 1 when at least
  one pixel is protected and held at the plane, otherwise 0. Words 4..19 are the observation's
  identity: frame, analysis generation, source time, source extent, field extent, two reserved
  words (14 and 15, zero), and the content rectangle. Words 20..23 are zero. The 16-word tail from
  word 24 follows the plane over time: in-use word, flags, goal level, plane applied, the clock
  it was applied at, the bound, and three counts. The counts are **source pixels**: protected
  pixels, protected pixels no plane level clears, and protected pixels whose scene sample is
  not a number. The picture they are a share of is the analysed source, source width times
  source height (words 10 and 11).
- **The condition the draw reads**, `subtitle_condition_params.u32`: six words, tag `SCP4`.
  Word 2 is 1 when text is held at the plane and 0 otherwise, word 3 is always 0, word 4 is 2
  when active, and word 5 is the plane as float bits. An inactive payload is zero under a fresh
  schema and tag. `subtitle_condition_params.json` binds the six words to the identity artifact.
- **The identity**, `text_identity.u32`: 32 words, schema 5, tag `SCT5`. Word 2 is 1 when the
  observation's mask is current (the mask network ran for it, or the host was given its mask);
  it can be 1 while nothing is protected. Word 3 is 0. Words 4..7 are the frame and the analysis
  generation, 8..9 the source width and height, 10..11 the mask rows' first row and count
  (`mask_rows.top` and `mask_rows.count`), 12..13 the field width and height, 16..19
  the content rectangle, 20..21 the clock the draw compares with the scene's state, word 22 the
  recipe, and word 23 repeats word 2. Words 14..15 and 24..31 are zero. That clock is the
  observation's own source time when its depth was inferred, and the kept depth's source time
  when it was reused.
- **The band**, `text_band.rgba16f`: the band the mask was made from, at native size, as
  display colour (`R16G16B16A16_FLOAT`). It is the analysed source's width by `mask_rows.count`
  rows. A source wider or taller than 5120 pixels has no band: the artifact is then one texel
  and nothing is protected.
- **The rendered source**, `render_source.bin`: the exact native colour the draw sampled.

The matte itself (`R32_UINT`, 1 text, 2 logo only, the band's size) is part of the actual-draw
evidence: `actual_draw_M.u32`. The draw reads it together with the identity of the observation
it is of.
Because that evidence is optional, the reader reports instead of rejecting: how many pixels the
matte marks and, when the dumped observation's mask and depth are usable, whether that is the
count the plane state recorded.

The reader checks that the plane state is canonical and belongs to the completed frame, that
the condition agrees with the plane state, that the identity names the same frame, generation,
source, mask rows, field and content and carries the completed frame's source time or, on a reuse, the
kept scene state's, and that the plane state says "usable" exactly when the identity says the
mask is current and the scene's state carries the identity's clock. A missing mask network, a missing mask or an unusable
scene leaves the condition inactive and the picture unprotected; it never moves the scene's
field.

A completion that reuses the previous depth still observes its own frame's text, against the
depth that is kept. Its plane state, condition and identity name the completed frame, and the
plane state carries the completed frame's source time. The scene's state and the identity's
clock carry the source time of the earlier frame whose depth is kept, which is never newer than
the completed frame's. The package needs no GPU trace for that: the scene's state is in every
package, and the reader accepts the earlier clock in the identity when it is the scene state's.
A trace that holds the completion must call it a reuse, and when it still holds the earlier
completion the reader counts the scene as usable only if its clock is that completion's source
time.

## Diagnostic GPU completion trace

Schema 54 may carry a diagnostic-only 300-slot GPU completion ring. It records completed accepted
depth roots, not source frames, presentation frames, busy drops, or every captured desktop update.
Each 136-word (544-byte) record binds an exact trace ordinal, matched frame, analysis generation,
analysis-domain tag, transaction token, analysis-source and live-field extents, the immutable
64-word postprocessed transaction snapshot, all 40 words of the text plane's state, and all six
condition words. The authenticated RQST/CBRG token, cookies, work disposition, optional OOCR
marker, and submission class determine `infer`, `reuse`, or `invalid`; a force-class reuse receipt
is invalid, never inferred as reuse. Legal work is `0` for a completion that does no subtitle
work, `1` for a root whose mask network runs, or `2` for a root without it. `OOCR` is valid only
for work `1`, on infer and on reuse alike, and is absent for work `0`/`2`. Retired independent
due values `8`/`16` are invalid. Subtitle disposition is cross-checked against expected work,
host outcome, raw flags and the authenticated device receipt. A reuse is classified like an
infer: `optional_text_mask` when the mask network's child ran, otherwise `abstention`, with the
plane state and the condition of its own frame. The value `5`, once a reuse that held the
earlier frame's text, is retired: it has no name, nothing writes it, the trace contract lists it
under `enums.retired_subtitle_disposition_values`, and the reader rejects a record that carries
it. `invalid` stays `6`. Only a GPU-undecided root can reuse, so a reuse cannot claim a
host-proven subtitle publication.

The trace format keeps its names. The flag `text_mask_record_submitted` says that the mask network's
child of the root was consumed. The disposition and work value named `optional_text_mask` is the root
whose mask network ran, and `abstention` is the root without it. The mask network's abstention
cannot claim a usable observation: its plane state is not usable and protects nothing. A root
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

For non-suppressed subtitle publications, the plane state and the condition are captured after
the passes that write them. A reuse records its own pair exactly as an infer does, with its own
frame and source clock; the pair need not equal its predecessor's, because the plane keeps
following over time. The raw ring is schema5, its contract schema7, and the decoded
JSON schema9. A trace row carries the plane state and the condition of its observation and
nothing of the mask itself; the matched package separately joins the identity, the band and the
scene state's clock.

A dispatched condition always has its schema and tag. Its payload is either count one, kinds
zero, full-strength value2 and the bit-identical applied plane, or positive-zero words2..5 when
nothing is held at a plane. Protected pixels over a scene sample that is not a number keep the
observation's identity while nothing is held; an unusable scene clears the usable word. The
plane's accepted clock is distinct from the current source clock. Suppression freezes the
subtitle records and publishes the scene's field unchanged; trace subtitle sections are marked
unused. The raw ring, decoded JSON and trace contract are SHA-256-bound, including the shader
closure, offsets, enum values, receipt cookies and embedded state schema.

Trace setup, staging, validation, or publication failure makes all three artifacts canonically
unavailable and never rejects or weakens the core Dump 3D package. With diagnostics disabled the
trace shader/resources are not created and no append, copy, or dispatch runs; enabling Dump 3D
afterward cannot recover prior history. With diagnostics enabled, the trace still adds no per-frame
CPU map, readback, query, or synchronization and has no rendering authority.

## Plane state over time

The plane's 16-word tail is the only state the plane state keeps between observations; the count
pass also keeps the previous matte, which no dump carries. Text that appears takes its goal at
once, and so does a new line (the rule's `new_line`, defined in
[Host SBS pipeline](../../docs/host-sbs.md#new-line)). While the same text stays, the plane follows its goal both ways, smoothed
over the contract's time constant and no faster than the contract's slew, and never past the
goal; the goal and the plane applied are therefore separate words and the reader does not treat
one as a bound of the other. A newer usable observation that protects nothing clears the plane,
its goal and its counts while keeping its accepted clock; an observation without a usable mask
or scene keeps the plane and the goal and drops the clock, so the next usable observation only
rearms it. A repeated or missing source time cannot spend time. The tail's known flag mask is
`28`; flags `1`/`2` and relative words 6..11 are canonical zero. Relative word 2 and decoded
`current_entry_requirement_level` describe the current goal level.

The reader validates the exact frame, generation, source time, source and field extents and
content identity, the zero words 14..15 and 20..23 and the state's `control_reserved_0`, the
protected word, the complete tail, and the condition words. Historical trace rows carry the
plane state and the condition only, so they prove the plane over time and nothing about which
pixels were protected.

## Analysis domains and window provenance

A full-source package uses analysis generation zero. A window-region package binds a nonzero
analysis generation, the exact uncropped source rectangle, tensor extent, centered integer
contain-fit `tensor_content_rect_px`, edge-replicated excluded padding fraction, unit conversion,
and outside-only video-inverse collar in `depth_input_region.json` schema `4`. The source rectangle is never
stretched or trimmed: a wider region pads above/below and a taller region pads left/right. Padding
does not participate in model statistics or in the text plane's counts;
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

The sole adaptive policy (diagnostic identity3) uses the authenticated linear Candidate
`clamp(requested_gain*(raw-zero)/D, -0.04, +0.04)`, with no depth curve or soft envelope.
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
5. requires `shadow_final_parallax.f32` to be that exact limiter replay, with or without text, and
   binds the selected-map schema and exact boolean draw permission;
6. validates ROI placement, authority-specific window identity, inverse-map geometry, and the exterior
   zero-plane evidence; and
7. validates canonical inactive metadata, or the exact current text-mask descriptor: mask network
   provenance, the mask's and the plane's passes, the mask's rows (the whole picture, or given rows
   inside the picture), artifact roles, dimensions, byte counts and hashes;
8. when text protection is active, validates the plane state against the completed frame, whether
   its depth was inferred or kept; validates the condition against the plane state and the
   identity against the same frame, generation, source, mask rows, field and content, with the scene
   state's clock (on a reuse the kept depth's, which the GPU trace proves when it still holds
   that completion); and requires the plane state's usable word to agree with the identity's
   mask word and the scene's state;
9. validates the band's and the exact native render source's layout and bytes without substituting
   preview equality, and reports the actual draw's matte against the dumped observation; and
10. when the optional GPU trace is available, authenticates all three hashes, the exact trace shader
   closure and ABI document, chronological wrap/commit structure, raw branch/mask-network proof,
   matched analysis domain, that an abstention holds text only for a given mask, and bit-for-bit
   decoded JSON. An unavailable trace remains valid optional state.

Use `.f32` artifacts for quantitative work. Schema 54 does not package scalar/heat preview PNGs or
per-field shape sidecars. The sole retained shape sidecar, `model_input_shape.json`, is calibrated
preprocess authority rather than a preview description. On a fused capture it describes the sole
high input; the embedded DAV2 calibration is derived from its exact half shape. Float dimensions live in
`dump_manifest.json`; inverse-map semantics live in its `warp_map_contract`. The package retains
only the color/evidence PNGs `source.png`, `depth_input_source.png`, `sbs.png`, and, when available,
`warp_mask.png`.

A production package carries `composite_runtime_provenance` schema 2 and authenticates the frozen fused
ONNX, embedded DAV2, ZipDepth checkpoint, preprocess closure, engine recipe/artifact, and active
engine manifest as one record. Missing or stale composite evidence rejects a high-grid package.
The reader also recognizes the calibrated one-grid DAV2 diagnostic shape under the same current
schema and provenance checks; it is not a live or conversion runtime fallback. Historical schema-40
packages require their original evaluator snapshot and are rejected by the current reader.

Generate a non-authoritative diagnostic preview outside the atomic package when needed:

```powershell
E:\ApolloDev\modelopt-py312\Scripts\python.exe tools/sbsbench/generate_dump_previews.py `
  E:/ApolloDev/sbs_dump/dump_2026... shadow_final_parallax.f32 `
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
