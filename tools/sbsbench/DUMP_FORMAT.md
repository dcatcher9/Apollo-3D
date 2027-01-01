# Dump 3D format

A Dump 3D package holds one picture of a Host AI 3D stream and what the host used and made for it:
the captured picture, the depth network's input and answer, the depth fields, the record they were
laid out with, what the draw had bound, and the finished stereo picture. It records what the host
did. Nothing in it is calculated a second time.

This document owns the format. [Host SBS](../../docs/host-sbs.md) explains how the parts are made
and used. The package schema is `57`. Earlier schemas are rejected.

A package is a folder `dump_<date>_<time>_<id>`. The host writes it under the name `.partial_...`
and renames it when it is complete, so a `dump_` folder is never half written. All numbers are
little-endian. Fields and pictures are stored row after row from the top, without gaps.

## Files

`W x H` is the size of the depth field, and of the network's input and answer. `w x h` is the part
of it that holds the picture, `tensor_content_rect_px`. It is smaller than `W x H` only when a
[window](#analysis-domains-and-window-provenance) was fitted in with padding around it. Divisions
round down.

Every package has these files:

| File | Contents | Numbers |
|---|---|---|
| `dump_manifest.json` | [What the package holds](#manifest): sizes, formats, the setting, identities and the list of files | |
| `meta.txt` | A short summary for people, one `name=value` per line | |
| `source.png` | The captured picture | |
| `depth_input_source.png` | The part of it that the network was shown | |
| `depth_input_region.json` | [Where that part lies](#analysis-domains-and-window-provenance), and how the fields belong to it | |
| `model_input.f32` | What went into the network: a red, a green and a blue plane | float32, 3 x `H` x `W` |
| `model_input_shape.json` | Its size and how its colours were prepared | |
| `raw_depth.f32` | The network's answer | float32, `W x H` |
| `base_parallax.f32` | [The scene's shift for one eye](#fields) | float32, `W x H` |
| `eye_shifts.f32` | Each eye's own shifts, the left eye's field above the right eye's | float32, `W x 2H` |
| `shown_rows.f32` | Which row of the picture is shown | float32, `(w + 3) / 4` x `(h + 3) / 4` |
| `v2_state.json` | [The record the fields were laid out with](#state) | |
| `subtitle_conditioning.json` | [What protects text](#text) | |
| `sbs.png` | The finished stereo picture, the left eye on the left | |

These are there when there was something to record:

| File | When | Contents | Numbers |
|---|---|---|---|
| `warp_map.f32` | The extra map pass ran. Always for a window | [The place in the source](#map-of-the-draw) that each pixel of `sbs.png` shows | 2 float32 per pixel |
| `warp_mask.png` | Together with `warp_map.f32` | Red marks samples beside the picture. Green is letter coverage. Blue is exterior video coverage. | |
| `window_region.json` | A window was observed. Always for a window | [The window](#analysis-domains-and-window-provenance) | |
| `text_identity.u32` | The picture was looked at for text, even if it has none | Which observation the text mask belongs to | 32 uint32 |
| `text_band.rgba16f` | As above | The rows the mask was made from, as display colours | 4 float16 per pixel |
| `render_source.bin` | As above | The captured picture in its native format | `dimensions.render_source` |
| `actual_draw_evidence.json` and the files it lists | The draw was observed | [What the draw had bound](#actual-scene-draw-observation) | |
| `adaptive_state.json` | The counters could be read | How usable the network's answers were, in the words of `contracts/sbs-adaptive-state-v*.json`. No picture is made from it | |
| `gpu_trace_ring.u32`, `gpu_trace.json`, `gpu_trace_contract.json` | Diagnostics were on before the problem | [The last finished requests on the GPU](#gpu-trace) | |

`artifacts` in the manifest has an entry for every file: `available`, `required`, `sha256` of the
file's bytes, and for people `stage` and `description`. There is no `sha256` for `meta.txt`,
`dump_manifest.json`, `adaptive_state.json`, for the `window_region.json` of a package without a
window, and for the previews: every PNG file but `warp_mask.png`. The text files and the files of
the draw's evidence also have a `byte_count`.

Use the `.f32` files for measurements. The PNG files are previews: HDR pictures are tone-mapped.

## Manifest

`dump_manifest.json` has these keys:

| Key | Meaning |
|---|---|
| `schema` | `57` |
| `capture_status`, `published_atomically`, `host_sbs_mode`, `capture` | Always `complete`, `true`, `ai` and one sentence |
| `trigger` | What asked for the dump: `button`, `file` or `button+file` |
| `matched_frame_id` | The frame that everything in the package belongs to, never 0 |
| `matched_observation_timestamp_us` | When this frame was captured, in microseconds of the host's clock, never 0 |
| `depth_setting` | The setting the fields were made with: `in_front` and `behind` in percent of the picture's width for both eyes together |
| `depth_state` | `artifact`, the `observation_timestamp_us` of the picture that the depth is of, and `kept`: whether that is an earlier picture than the one shown. A dump asks for fresh depth, so `kept` is normally `false` |
| `final_parallax` | The names of the three fields (`artifact`, `eyes_artifact`, `rows_artifact`) and the coordinate contract's rules for them |
| `selected_map` | The contract's rules for the draw, and `render_enabled`: whether the draw was allowed to use text |
| `dimensions` | Size and format of `source`, `analysis_source`, `model_input`, `raw_depth`, `base_parallax`, `eye_shifts`, `shown_rows`, `packed_sbs`, `eye`, `warp_map`, `warp_mask` and, with text, `render_source`, `text_band` and `text_identity`. Textures have `width`, `height`, `format` (the DXGI name) and `format_value`. `content_fit` is the share of an eye's picture that the source fills, `scale_x` and `scale_y` |
| `warp_map_contract` | [Map of the draw](#map-of-the-draw) |
| `renderer` | `live_shader_source`: the identity of the draw's shader and of the two shaders that write the map and the mask |
| `depth_model`, `raw_model_provenance`, `composite_runtime_provenance` | [Network identity](#network-identity) |
| `raw_depth_statistics` | `finite_count`, `sample_count`, `finite_fraction`, `minimum` and `maximum` of `raw_depth.f32` |
| `depth_input_region`, `window_region`, `subtitle_conditioning`, `gpu_trace` | A short form of the file of that name, or its whole contents for `subtitle_conditioning` |
| `color_mode` | `srgb`, `linear_sdr` or `scrgb_hdr` |
| `color_preview_transform`, `hdr_preview`, `float_previews` | How the PNG files were made, and what makes pictures of the `.f32` files |
| `cuda_graph_active`, `config` | How the network ran, and the configuration (schema `4`) |
| `artifacts` | [The list of files](#files) |

## Fields

A shift is a share of the analysed picture's width, for one eye. Positive is in front of the screen.
Multiplied by the width of `inference_rect_px` it is in pixels of the source.

- `base_parallax.f32` is the scene's own shift, before near things are drawn larger and the
  background beside them is pulled in. Between the two eyes a point is apart by twice this shift.
- `eye_shifts.f32` is what the draw looks the picture up with. A number belongs to a column of the
  source and a row of the output: the left eye shows column `x` at `x + shift`, the right eye at
  `x - shift`.
- `shown_rows.f32` has one number for every 4 x 4 cells of the picture, the same for both eyes: the
  row of the source that is shown minus the output row, as a share of the picture's height. It
  belongs to a column of the source and a row of the output as well. Point `i` stands at
  `(4 i + 2) / h` from the top, but not below the middle of the last cell.

Text is in none of them. In the padding of a window the first two repeat the number at the
picture's edge.

This holds in every package, with `2e-6` for rounding. The limits are in `field_limits` of the
[coordinate contract](contracts/depth-coordinate-v2-v1.json).

- Every number is finite, and no shift is larger than `shift_limit`.
- From one cell of a row to the next, a shift of the left eye falls by at most `covered_slope / w`
  and rises by at most `seen_slope / w`. For the right eye it is the other way round. So every
  output place shows exactly one place of the source.
- Every row shown lies between the middles of the picture's first and last row of cells, and none
  lies above the row that the point before it shows.

### State

`v2_state.json` (schema `22`) has the 23 words of the record under `named_values`, by their names
in `v2_state` of the coordinate contract: `uint32` words as integers, `float32` words as numbers.
[The state record](../../docs/host-sbs.md#the-state-record) explains them. `coordinate_contract`
names the contract, and the source closure of the shaders that made the fields.

In every package the record is that of a usable depth: `tag` and `authorised` are the contract's
tag. `in_front` and `behind` equal `depth_setting`. `clock_low` and `clock_high` are the
time in `depth_state`.

### Map of the draw

`warp_map.f32` has two numbers for each pixel of `sbs.png`: the `x` and the `y` of the place in the
source that the scene shows there, both 0 to 1 across the whole source. A second pass of the draw's
own lookup writes it. An `x` below 0 or above 1 lies beside the picture; the draw repeats the
picture's edge there. Pixels of `sbs.png` outside the picture hold 0, 0.

The way from the output place to the source place, in pixels of the source, is
`(x - ((c + 0.5) / eye_width - 0.5) / content_scale_x - 0.5) * source_width` at column `c` of an
eye's picture. In front of the screen it is negative for the left eye and positive for the right.

The map is that of the scene. Letters lie over it at their own place. The green of `warp_mask.png`
says how much of a pixel is letter, the red is 255 where `x` lies beside the picture.

For video with `renderer.video_picture_uv`, blue records projected video coverage
outside the visible image. It is the average of four rotated subpixel areas, rounded
to eight bits. At each tap the area comes from the distance to the picture edges before
clamping the colour lookup. An exterior centre can therefore have some coverage even
when it projects outside the video. The rest of the pixel shows the unchanged desktop.
At unrounded coverage of at least one half the map names the clamped centre projection.
Otherwise it names the desktop. The centre cannot reconstruct the four colour samples
at a cut. Exclude mixed pixels from single-surface disparity comparisons. Blue is zero
inside the image and for draws without a video rectangle.

`warp_map_contract` (schema `4`) in the manifest gives `width` and `height`, `eye_width` and
`eye_height`, `source_width` and `source_height`, `content_scale_x` and `content_scale_y`, `dtype`,
`layout` and `channels` (`source_x`, `source_y`). Without a map it has only `available: false`,
`schema` and `artifact: null`.

## Analysis domains and window provenance

The network is shown the whole captured picture or a window in it: a video in a browser or the
program in front. `depth_input_region.json` (schema `6`) says which. A rectangle has `left`, `top`,
`right` and `bottom`; the last two are the first column and row outside it. A size has `width` and
`height`.

| Key | Meaning |
|---|---|
| `mode` | `full-source` or `window-region` |
| `coordinate_space` | `source_extent_px`, the size of the source; `inference_rect_px`, the part that was analysed, in pixels of the source; `semantic_rect_px`, the window as it was observed, or `null` |
| `analysis` | `tensor_extent_px` (`W x H`) and `tensor_content_rect_px`, the picture's cells inside it; `padded_area_fraction`; `analysis_generation`, 0 for the whole source and never 0 for a window; `input_domain_reset`; and in words how the picture was fitted |
| `renderer` | `full_source_parallax_scale` turns a shift into a share of the whole source's width. `outside` says how the page around a window follows it, `null` for the whole source. `inverse_iterations` is the limit of 14 steps in the horizontal inverse search |
| `authorization` | Who named the window, or `null` |

The optional `renderer.video_picture_uv` lists normalized full-source left, top, right and
bottom bounds of the visible image. It may occur in either analysis mode. `outside` still
describes the underlying horizontal field. The final lookup also applies the
[visible video rules](../../docs/host-sbs.md#visible-video-and-its-surround).

The reader also accepts schema `5` with its recorded limit of 13 and, for video,
its original sampling description. These labels do not identify the exact projection
used by earlier shaders. Some applied a foreground test, so a schema `5` mask cannot
certify that all projected video area was painted. Package, contract and shader identity
checks still apply.

A window is never stretched or cut. It is fitted into the field in the middle, and what is left
over above and below, or on both sides, is padding. The padding repeats the picture's edge for the
network, and counts for nothing else.

The size of the field follows from the window's shape. Of the network's
[calibrated sizes](contracts/depth-coordinate-v2-v1.json) the host takes the one that the window
fills best; if several are equal, the one it takes for the whole source, then the first. It fits
the window into that size in whole cells. The field is twice that size, and the window's cells in
it are exactly twice those numbers. Fitting the window anew into the doubled size can give other
numbers and is wrong.

The page around a window follows the window's edge and comes back to its own place. Its shift is
that at the edge less a loss: `loss_per_rectangle_width` for each width of the window to the side,
and `loss_per_rectangle_height` for each of its heights up or down. To the side the loss is taken at
the middles of the cells, as if the field went on there, and runs straight between them. A shift
never goes past zero, and from a loss of `in_place_from_loss` on the page stays exactly where it is.
Rows move only inside the window.

`window_region.json` (schema `1`) tells how the window was found. It is evidence, not an authority
of its own. `authority_kind` is one of:

- `chromium-video`: a video in a browser. The window, its process, the observer's generation, the
  document and the video all have an identity that is not 0. The age is that of the last look at the
  video.
- `foreground-client`: the program in front. The document and the video are 0. The age is that of
  the last look at the window.

With a window, `observer_status` and `mapping_status` in the manifest are `ok`, and the window's
rectangle, frame and source size agree with `depth_input_region.json`. With the whole source the
file is for information, and the two can say something else, such as `ok-fullscreen`.

## Text

`subtitle_conditioning.json` says what keeps text in one piece. Its `mode` is one of:

- `none`: this picture was not looked at for text. `protection`, `mask_rows` and `mask` are `null`,
  and `artifacts` is empty.
- `text-letters-v1`: a mask marks the pixels of letters, and the draw lays these pixels over the
  finished scene, each text at one depth ([Letters](../../docs/host-sbs.md#letters)). The scene and
  its fields are the same with and without text.
- `game-text-layers-v2`: [a game's text was taken out](#game-3d-text-layers) and laid over the
  scene.

With `text-letters-v1`:

- `protection` is `text_mask.geometry_authority` of the coordinate contract.
- `mask_rows` are the rows of the analysed picture that the mask covers: `top`, `count` and `given`.
  `given` is `false` for the mask network, which always covers the whole picture. It is `true` for
  the text that a Game 3D [text game](../../docs/host-sbs.md#given-text-mask) reports itself.
- `mask` says how the mask was made. For the network: its files, the shapes of its input and output,
  and the shaders before and after it. The shape must be one that the host can take for a picture
  of [these proportions](../../docs/host-sbs.md#text-mask); near a boundary there are two, and one
  package cannot tell which it had to be. For a given mask: the shaders that make it.
- `artifacts` names the files: `identity`, `band` and `scene_field`.

`text_band.rgba16f` is as wide as the analysed picture and has `mask_rows.count` rows. A picture
wider or higher than `band_max_extent` of the contract gets no mask; its band is 1 x 1 and word 2 of
the identity is 0.

`text_identity.u32` names the observation. Numbers of two words have the low word first.

| Words | Meaning |
|---|---|
| 0, 1, 22 | `schema`, `tag` and `recipe` of `text_mask.identity_policy` in the contract |
| 2, 23 | 1 when the mask is current, else 0. Both are equal. A current mask can mark nothing |
| 4-5 | `matched_frame_id` |
| 6-7 | `analysis_generation` |
| 8, 9 | Width and height of the analysed picture |
| 10, 11 | `mask_rows.top` and `mask_rows.count` |
| 12, 13 | `W` and `H` |
| 16-19 | `tensor_content_rect_px`: left, top, right, bottom |
| 20-21 | The time of the depth that the mask was seen with, the same as in `depth_state` |
| 24-25 | `matched_observation_timestamp_us` |
| 26 | 1: the depth was usable |
| 27 | 1 when a given mask has text. Always 0 for the network |
| 3, 14, 15, 28-31 | 0 |

### Actual scene draw observation

`actual_draw_evidence.json` (schema `5`) lists what the draw had bound just before it ran. It is
evidence only. When nothing could be observed, `captured` is `false` and `unavailable_reason` says
why. `program` is `ordinary-v2`, `focus-v2`, `flat-identity`, `other-observed-draw` or
`not-observed`. `binding_roles` says which file was bound where. Sizes are those of the analysed
picture.

The `soft_edges` observation is null for an uncaptured draw. On a captured draw
`t12_bound` records the actual scene binding. The texture's `width`, `height` and
`mip_levels` describe that view. `white_nits` records the verified prepass white level
and can be null. A reader can still parse schema `4`, which lacks this observation.
That compatibility does not waive any version or shader identity check. A live dump
does not contain the offline harness's per-frame sparse sample lists.

`conversion_frame` is the number of the draw. `model_frame` and `observation_us` are the frame whose
colours it showed and that frame's time. `colour_key` repeats these three, with the time in
nanoseconds, and adds the colour mode as in `b3`. Addresses only tell objects of one run apart.

| File | Bound as | Contents | Numbers |
|---|---|---|---|
| `actual_draw_M.u32` | `t3` of the letters' passes | The mask: 1 text, 2 a corner logo, else 0 | uint32, width x `mask_rows.count` |
| `letter_map.u32` | `t8` | Which text is seen there, one number for 2 x 2 output pixels, the left eye above the right eye. Low 16 bits: the text's number, counted from 1, or 0. High 16 bits: the larger, the nearer | uint32, half the width x twice half the height, halves rounded up |
| `letter_ink.u8` | `t9` | How much of a pixel is letter, 255 is all of it | uint8, width x height |
| `letter_behind.bin` | `t10` | The colour that stands in where letters were, multiplied by its fourth number: how much of the pixel is replaced | width x height, `R8G8B8A8_UNORM` as display colours, or `R16G16B16A16_FLOAT` when the source is linear |
| `letter_shifts.f32` | `t11` | How far a text is moved, in pixels: left eye `x`, `y`, right eye `x`, `y`. Row `k - 1` is text number `k`; rows of numbers that the map does not have mean nothing | float32, `shape` in its entry |
| `actual_geometry_constants.u32` | `b2` | Eight float32 values for the two content scales, window flag, reserved zero and normalized analysis rectangle. Four uint32 values for the window's cells in the field (zero for full source). Four float32 values for `video_picture_uv`, or four zeroes when absent | 64 bytes |
| `actual_subtitle_constants.u32` | `b3` | 1 when text is on; the colour mode, 0 `srgb`, 1 `linear_sdr`, 2 `scrgb_hdr`; `analysis_generation`; left, top, width and height of the analysed part | 8 uint32 |

A picture without text binds none of `t8` to `t11`. The entry of a file that is not there has an
empty `sha256`, a `byte_count` of 0 and an `unavailable_reason`.

When the host recorded `b2`, the reader compares its bytes with the content fit, analysis
and all four picture coordinates. Schema `5` of `depth_input_region.json` also allows a
48-byte buffer without the last four floats when there is no video rectangle. An unavailable
observation supplies no independent evidence of the bound coordinates.

### Focus subtitle diagnostics

For a Focus request the evidence also has `focus`. `applied` is `true` when `program` is `focus-v2`.
If another draw took its place, `counts` is `null` and none of the files below is listed.
`text_context` says in a word whether the text in the picture was looked at, or why not. `sbs.png`
is what the draw made, `source.png` what it was given.

`focus_text_routes.u8` has one byte for each pixel of `sbs.png`: what became of the marked pixels it
shows. `focus_text.png` shows it in colours.

| Byte | Colour | Meaning |
|---|---|---|
| 0 | black | No marked pixel |
| 1 | red | Marked, but the identity did not fit |
| 2 | orange | Marked, but no pixel has the band's colour any more |
| 3 | green | The original colour was kept |

`focus_text_counts.u32` has ten numbers, repeated by name in `focus.counts`: the marked pixels of
the mask and those whose colour still fits; the bytes 1, 2 and 3 of the left eye, then of the right
eye; whether a mask was bound; whether its identity was accepted. The first two count pixels of the
source, the others pixels of the output, so they differ even when everything fits. `counts` is
`null` when they could not be read. Without a mask the zeros say nothing. All of this is about text
in the picture, not about a game's text that is laid over it afterwards.

## Game 3D text layers

When a Game 3D game's text could be taken out of the picture, the scene is converted without it and
the text is laid over the result. Then `mode` is `game-text-layers-v2`, `protection` is
`ink-p95-overlay`, and `source.png` and `render_source.bin` are the cleaned scene.
[Game text layers](../../docs/host-sbs.md#game-text-layers) explains how it is done. The map and the
mask are those of the scene, and the draw has no letters.

`subtitle_conditioning.json` names the additional files. The first two have the format of
`render_source.bin`; all are of the source's size. They are optional: look at `available`.

| File | Contents |
|---|---|
| `game_original.bin`, `game_original.png` | The picture as it was captured |
| `game_ink.bin`, `game_ink.png` | The text alone, multiplied by its alpha. The PNG shows it on black |
| `game_background_kind.u8` | One byte per pixel, as in `background_kind_codes`: 0 the pixel is unchanged, 1 the scene behind the text was estimated from around it, 3 it could not be |

`background_pixels` counts the bytes 1 and 3. It is `null` when they could not be read.

## GPU trace

With diagnostics on, a ring on the GPU keeps the last 300 finished depth requests. Not every
captured picture makes one. The ring's three files are there together or not at all, and the
package is complete without them. Turning diagnostics on after the problem gives no history of it.
[What the ring records](../../docs/host-sbs.md#gpu-owned-near-identical-transaction) is explained
with the requests themselves.

`gpu_trace_ring.u32` is the ring (schema `6`), `gpu_trace.json` its records in the order of time
(schema `10`), and `gpu_trace_contract.json` (schema `8`) gives every offset, number and name and
the shader's identity. A record has 122 words: the frame and its region, the 64 words of the request
and the GPU's receipt, the 32 words of the text identity and the time of the picture.

- The writer clears the ring's tag, writes the record and its tag, moves the position on and sets
  the ring's tag again. A ring without a tag or with a gap in its numbers was read while it was
  being written, and is rejected.
- The record of `matched_frame_id` must be there and agree with the package: generation, region,
  sizes, `input_domain_reset` and time.
- The request and the receipt decide whether depth was made (`infer`) or kept (`reuse`). A record
  whose receipt does not fit its request is `invalid`.
- `expected_work` is 0 without work for text, 1 for a request that runs the mask network and 2 for
  one that looks at text without it. Only a request with 1 has the mask network's own receipt.
- `subtitle_disposition` is `optional-text-mask` when the mask network ran and `abstention` when it
  did not. An `abstention` has text only when its mask was given. The ring does not say so; for the
  package's own frame `mask_rows.given` does, and then `expected_work` is 2. The number 5 has no
  meaning, and a record with it is rejected.
- With the flag `subtitle_suppressed` the words of the text identity are left over and mean nothing.
- `dump_forced_at_enqueue` is `false` when the dump took a request that was already under way.

## Network identity

`raw_model_provenance` names the depth network and how its input was prepared, and repeats the
SHA-256 of `raw_depth.f32`, `model_input.f32` and `model_input_shape.json`. The network and the
preparation must be one of `model_calibrations` in the coordinate contract.

The network that runs is this one joined with a second stage that doubles its size.
`composite_runtime_provenance` (schema `2`) names the joined network, both parts and the engine; the
[frozen contract](contracts/prod-zipdepth-convex2x-v2.json) holds the expected values. So `W x H` is
exactly twice a calibrated size of the depth network, for `model_input.f32`, `raw_depth.f32` and the
fields alike.

## What the reader checks

`depth_coordinate_v2_dump_contract.py` accepts a package only if

1. its schema is the current one and its documents have the keys described here;
2. every required file is there with the size and the SHA-256 that the manifest gives;
3. the contract, the shaders and the networks are the current ones;
4. everything under [Fields](#fields) and [State](#state) holds;
5. the region, the window and the padding follow from each other as described;
6. the text files belong to this frame, region and depth;
7. a trace that is there is complete and its decoded form agrees with the ring;
8. the map of the draw follows from the fields, within 0.02 pixels of the source and within 0.002
   outside a video's window, and the red of `warp_mask.png` follows from the map.

For schema `6` video the reader checks blue at each exterior pixel, including zero, against
the four projected tap areas within rounding bounds. It checks the dominant origin in the
map separately. Where quantization leaves the half-coverage decision ambiguous, either
the desktop or the clamped centre projection can be valid.

It does not repeat the depth formula: whether the fields are right for this depth is a matter of the
native tests and of the [evaluation](README.md).

## Commands

`$SbsbenchPython` is the interpreter from the [sbsbench guide](README.md#required-evaluation-loop).

Make pictures of a number file. The tool checks the package first and writes outside of it:

```powershell
& $SbsbenchPython tools/sbsbench/generate_dump_previews.py `
  <dump folder> base_parallax.f32 --output-dir <folder for the pictures>
```

It stretches each file between its 2 % and 98 % points, so two of these pictures cannot be compared
as depths.

Test the reader:

```powershell
& $SbsbenchPython -m unittest tools.sbsbench.test_depth_coordinate_v2_dump_contract
```

Score a set of packages with `sbsbench.py`, as the [sbsbench guide](README.md) describes.
[METRICS.md](METRICS.md) owns the metrics.
