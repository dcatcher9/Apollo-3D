# SBS 3D status and roadmap

Current Host rendering uses the [shared Game 3D pin-band warp](host-sbs-review-followups.md#p15-production-shared-ui-warp).
Original RGB moves through one pinned displacement field instead of subtitle background reconstruction.
The shipped subtitle route is the [text mask](host-sbs.md#text-mask): one network reads the whole
analysed picture and marks the pixels of text and corner logos drawn over it, and every marked
pixel is protected. There are no lines,
boxes or rectangles. Live Host 3D and Convert Video use the same configuration. There is no
rule-based fallback; when the mask is unavailable, the picture is ordinary Base stereo.
Browser admission distinguishes an ordinary full-client video from a full-monitor client and maps
semantic video independently of a spanning browser's nearest monitor. These fixes do not establish complete decoration recovery or semantic rejection
of every scene object.

The only manual development launcher is `E:\ApolloDev\run-dev.cmd`. Physical monitor
recovery, live XR acceptance and live FPS remain unqualified by the headless checks. Texts
can join or fall apart as the mask changes: a joined text stands where the nearer one stood, and
each part then goes back to what fits it.

Sunshine 3D ships one host-side geometry pipeline: Depth Coordinate V2. This document describes
only the current product, its known limitations, and work that may still be justified.

## Current product boundary

| Path | Geometry owner | Status |
|---|---|---|
| Host SBS live stream using Sunshine depth | Sunshine 3D on Windows/NVIDIA | V2 production pipeline, including a causally attributed foreground window-region ROI route with Chromium-video priority |
| Streamed Game 3D | Depth3D in the game; Sunshine receives final SBS | Negotiated discovery starts mono, then enters exact full SBS through an acknowledged transition; D3D11/D3D12 SDR/HDR handoff has controlled-runtime coverage; live game/device acceptance remains |
| Offline Host 3D conversion | Sunshine 3D isolated worker | Same causal V2 estimator/renderer, unpaced source-order processing, and compressed H.265/AV1 output |
| Client SBS | Moonlight 3D on Android XR | Separate client pipeline; unchanged by Host V2 |
| Local AR glasses | Sunshine 3D local presenter | Uses Host V2 or Game 3D, chosen by the local-only `local_ar_mode` setting, without network encode/decode |

The [ReShade source](reshade-sbs.md) keeps the game and virtual display at normal resolution and
shares a separate full SBS texture. A compatible headset selects Game 3D without a host provider
toggle or restart. Resolution, FPS and Bandwidth belong to its own client pane. The stream remains
mono until source readiness and a confirmed transition; later source loss uses duplicate-eye
fallback while retaining packed geometry. Failed automatic widening stays latched until explicit
re-entry or a deliberate quality change. Host AI 3D remains the Sunshine depth provider.

Setup, HDR handling and outstanding device checks are documented in the ReShade guide. Exporting
original color plus depth for warping in Sunshine remains future work. Automatic Movie SBS image
detection is not part of Game provider discovery. The geometry and ROI behavior below describe
Sunshine's V2 provider.

Host V2 uses an authenticated DAV2 Small backbone with frozen ZipDepth convex-2x reconstruction,
one high-resolution model input/output and one high-resolution downstream grid. Its sole pipeline
follows the range of each scene, lays it out between two numbers, [In front and Behind](host-sbs.md#depth-setting),
adjusts shared placement where projecting the two eyes exposes gaps at outlines, and lays the
picture's own letters over the finished scene, each text at one depth. The
[depth formula](host-sbs.md#depth-formula) and its [limits](host-sbs.md#limits-at-outlines) let
the inverse lookup select one centre origin per eye and pixel. At an occlusion, several visible
intervals can contribute to the colour. Invalid or unauthenticated scene geometry renders flat.

On Desktop Duplication, a fresh exact matched-frame rectangle may replace full-frame analysis with
one source rectangle. A verified visible `<video>` in the active Chrome or Edge document
has priority. Registered players, explicitly enabled Host 3D apps and host-converted games
can also use their visible client or confirmed content child. Ordinary apps retain full-desktop
depth through dragging and release. The
rectangle is addressed directly inside the complete matched capture and fitted without cropping
or stretching into a centered integer content rectangle in the current authenticated tensor.
Edge-replicated synthetic padding is
excluded from analysis. A selected client that exactly covers the capture
canonicalizes to ordinary full-frame V2 with no crop or domain reset. Null/shell/desktop/self,
hidden/minimized/cloaked/excluded-style windows, missing content timestamps, invalid or stale
geometry, non-identity rotation, unauthenticated tensor geometry, and other-monitor/partial/spanning
rectangles all retain ordinary full-frame analysis. The host never changes the capture monitor for
this route; an internal base-V2 authentication failure still renders flat.

The live DDup path may also reuse authenticated geometry for an already-authorized, exactly
positioned ROI when a complete contiguous dirty/move sequence proves that every intervening desktop
change was outside that crop. This optimization changes neither ROI selection nor analysis
semantics: uncertainty returns to normal inference, while continuously proven unchanged input
does not require periodic refresh. WGC has no damage-reuse authority.

The complete implementation contract is in [Host SBS pipeline](host-sbs.md).

## What is intentionally absent

- No control beside the two numbers, no depth curve that follows the single picture, no plane
  anchored to a guessed main subject.
- No damage-driven ROI selection, image-tracked ROI, hidden-tab ROI, or second-inference
  ROI. The foreground window-region route replaces that frame's full analysis with at most one
  causally attributed crop. DDup damage can only retain an independently authorized exact route;
  it cannot create or alter one.
- No application/media classifier, allowlist, Z-order compositor, occlusion reconstruction, or
  automatic capture-monitor switch in the foreground-client route.
- No forward-owner render, multi-root visibility selector, post-warp blur, or synthetic hidden-pixel
  fill.
- No CPU depth fallback or best-effort use of an unauthenticated model/shape.
- No timer-forced refresh of a kept depth. Geometry adaptation consumes genuine depth
  observations. Exact DDup/redelivery or an authorized changed-frame reuse can keep a depth, and
  with it an unfinished adaptation to the range of a scene, indefinitely. Text does not decide about depth: the text
  of every submitted frame is observed, against the frame's own depth or the kept one.
  The text mask network is the optional child of the conditional root; no text is recognised.

The extra model, routing and renderer exclusions are architectural boundaries. The formula is owned
by [Host SBS](host-sbs.md#depth-formula).

## Known limitations

### Monocular framing dependence

DAV2 is a relative monocular model. Frozen convex reconstruction improves its spatial realization
but does not add metric depth or a second independent depth estimate. Fullscreen, windowed, or
differently surrounded versions of the same image can produce materially different raw depth. More
tensor pixels on the main subject do not guarantee a better boundary. Synthetic context must not
influence monocular analysis. The
window-region route therefore uses only the exact client/video pixels: its edge-replicated tensor
padding is excluded from depth statistics, history comparison/authority, and
the text mask's band, although the fused map copies the complete raw padded tuple with exclusion `1`.

### Foreground window-region ROI boundary

Desktop Duplication uses one selected root on the captured identity-oriented output and one
causally matched frame. The host keeps an uncovered browser video, player or game after focus
moves, including a paused video. It checks the selected picture against higher windows and
rechecks after the copy. An overlap confined to the sidebar can withdraw the whole-client
fallback without withdrawing the video. Covered, hidden, minimized, cloaked
or excluded windows, stale geometry, WGC, unauthenticated tensor geometry, and spanning or
other-monitor rectangles use full-frame V2, as does a client more than slightly off the monitor.
The route does not switch outputs. The small overhang whose visible part is still analysed, and
the owner that stays the root under its own dialog, are defined in
[Foreground window-region ROI](host-sbs.md#foreground-window-region-roi).

Independently, a semantic Chromium video covering the complete foreground client can authorize true
fullscreen even with overscan, document clipping, or duplicate full-cover clones. The host accepts
it only when that client maps exactly to the capture. The generic foreground route also
canonicalizes an exactly full-capture client to full-source V2. Chromium-video and foreground-client
ROIs are distinct analysis authorities, so switching between them resets temporal lineage even if
the rectangles match.

The helper reports strict windowed evidence as `ok` and relaxed full-client evidence as
`ok-fullscreen`. The latter can never authorize a mapped subrectangle as an ROI and canonicalizes to
the full-source domain only after exact capture mapping.

The route has no compositor-visible-region oracle. The subtitle treatment is the
[text mask](host-sbs.md#text-mask) over the whole analysed picture, whose ink is grouped on the
depth grid anew for every frame. It keeps no line, box or cover record. Only the depth and place
of each text are remembered, for up to 0.4 s after it vanished ([Letters](host-sbs.md#letters)).
Unsupported identities and shapes preserve ordinary V2 exactly. Dump and replay accept only the
current schema. The host does not reconstruct hidden video.

The draw lays each text over the finished scene at one depth. The scene is not changed by it, and
an unavailable or unauthorized mask leaves the scene with its text in it. The right depth of a
text is the 95 % point of the scene shift under its letters; it is not the maximum scene depth, a
guarantee of clearance for every glyph, or a comfort qualification. The rule is owned by
[Letters](host-sbs.md#letters). A reuse keeps the depth and
observes its own frame's text. There is no second subtitle pipeline.

The mask is a learned estimate and does not identify semantic dialogue. Text it misses gets no
protection, and a scene pixel it marks can be drawn as a letter. Each text has one depth of
its own, so a caption and a corner logo far apart in the picture do not share a depth; ink that
the grouping joins does. Broader font, color, HDR, transition and false-positive qualification remains
required for the current policy.

The earlier subtitle routes (the line finder with its covers and contour passes, the rule-based
masks, and the earlier Direct Glyph model) have been removed from the host. Their recorded outcomes
remain in the repository history.
The CUDA branch receipt commits only after both conditional children complete.

Damage reuse is deliberately DDup-only and fail-open. Dirty and move metadata is semantic only as a
proof that the exact current ROI pixels did not change: damage outside the crop may save inference,
whereas an intersecting move source or destination, a sequence gap, metadata failure, protected
content, route movement, authority change, or WGC forces the wrapper's inference path. Reuse freezes the
depth and camera observation state, observes the current frame's text against that depth, and always
warps the current capture color rather than
repeating a packed SBS frame. This exact-current DDup proof is distinct from the presentation-only
fallback below, which is eligible only when no matched completion reaches the render deadline.

When changed B keeps the depth owned by A through the GPU-undecided route and then stays static,
exact continuity from B's authenticated publication may retain A's depth indefinitely. There is no
idle-tail correction or periodic refresh. B remains the completed color and the owner of its own
text observation, and A remains the depth owner; the next changed candidate compares against A. Local and remote display conversion share this behavior.

GPU adaptive reuse is always part of the Host SBS depth pipeline. Exact cache reuse remains higher
priority; otherwise host-only route, identity and complete DDup history classify a changed frame as
either force-infer or GPU-undecided. Text mask work does not change that classification: a frame
the mask network runs on, or one with a given mask, may be GPU-undecided like any other. The
classification uses host-owned resource, work-mode and source-geometry facts, without reading
image-derived text mask evidence. No host motion-size/shape heuristic applies. The dense atomics-free model-space detector
compares every admitted current NCHW texel with the authenticated state-1 history and applies finite,
global medium/strong, and supported-tile local bounds. For GPU-undecided work, the GPU selects the
DAV2 infer/reuse branch without a CPU decision poll or wait. Only after final D3D publication may a
nonblocking receipt report the completed outcome to the CPU. Depth and subtitle use one joint
observation policy. Current-ready text mask (`1`) or current
ineligible abstention (`2`) publishes on a valid infer and on a valid reuse alike; native USER32
suppression (`0`) publishes no observation. Reuse preserves raw depth and observes
its own frame's text: identity, band and matte. No mode relabels
a retained mask as a new observation, and there is no adaptive text-band or localized subtitle
veto. A changed depth setting makes the fields of a retained depth again without advancing
the depth owner or the state's clock. Other reuse preserves the state and its fields.

Reprojection consumes the complete atomic final field directly with current capture color. A
validated completed-publication receipt distinguishes completed color from the actual depth and
subtitle owner. Only that exact current proof may establish reuse authority; missing, stale or
invalid proof requires ordinary force-infer. Pending work and known completed lineage replace the
former persistent opaque barrier and separate follow-up anchor. The device compares cumulatively
against the actual infer input even when a newer color publication reused it. Reuse never moves
that fixed comparison baseline, and neither elapsed time nor hold count forces inference.

Without receipt proof, a completed draw may retain its already-rendered packed SBS pixels only for
bounded presentation continuity. If the next root misses the same-frame completion budget, that
image can be redelivered on the unchanged route/domain instead of flashing flat; packed pixels alone
carry no depth, text-protection, damage or adaptive-submission authority. Invalid ownership, route/proof
failure, or interop-signature drift still forces CPU-known inference. Diagnostic traces and aggregate
outcome counters remain separate from production receipt authority.

Coherent GPU temporal state is not synthetically reset. Every post-bootstrap DAV2 submission,
including force-infer, uses the same conditional wrapper; wrapper/capability/interop failure is
terminal flat rather than a hidden raw-TensorRT fallback. The canonical thresholds, ownership,
sub-threshold depth-reuse risk and reset matrix are in
[Host SBS frame attribution](host-sbs.md#frame-attribution-and-failure-behavior).

The depth disposition has no time/count expiration, and the text of a frame is observed on
either branch. Current-ready text mask work uses `1`; an ineligible text mask input/interop/child,
and a frame whose mask is a given one, use `2`: on a valid root the first publishes that no mask is
usable, the second its given mask. A suppressed completion cannot authorize ordinary
joint reuse without a complete ordinary owner under the current route. Exact unchanged DDup proof
bypasses admission and submits no root.
Dump 3D always forces a complete ordinary observation.

### Adaptive completion status

The presentation-only packed-SBS fallback is deliberately narrower than semantic cache reuse:
already-rendered packed pixels may provide bounded continuity after a missed render deadline without
becoming DAV2, text-protection, damage, telemetry, or adaptive-submission authority. Same-frame polling is
therefore a freshness/latency optimization rather than a geometry-correctness boundary.

Completed in schema 67: the schedule-coupled three-phase display recurrence was removed and the
complete atomic final field is rendered directly. The recurrence was introduced for the
earlier infer/reuse clocking hypothesis; removing it eliminates a persistent full-field resource and
pass, effective field lag, and rendering semantics coupled to reuse-owner age. Keep the GPU history
owner and diagnostic trace. The subtitle route is the [text mask](host-sbs.md#text-mask); its
groups are made anew for every observation, and the depth and place of each text are held over time. Historical compatible-handoff
fading from an old depth field remains retired.

The current policy is schema 7: the detector alone decides whether depth is kept, legal work is
`0`/`1`/`2`, and text is observed for every submitted frame whether its depth is inferred or
kept. The earlier independent due-text work `8`/`16`, host age/count budget and
stable-tail forced observation have been removed. Live and offline replay share the same detector
admission and joined completion proof. Every candidate compares cumulatively against the real last
infer owner; reuse does not advance it. The offline replay authenticates long changed-source holds
and their exact retained fields, but supplies no live DDup idle-tail evidence. A small semantic
change may remain unobserved indefinitely while the detector approves it.
Do not restore the retired host motion-size, text-band, localized-tile or plane-state inference vetoes.

The completed-publication receipt reuses existing finalized GPU records through bounded nonblocking
copies, with no new shader pass, model call or calibration change. Local presentation, remote
streaming and the offline estimator share its wire authentication. Exact publication generations
prevent late receipts from authenticating overwritten borrowed resources. The design removes
post-completion branch uncertainty from host ownership bookkeeping; it does not promise a faster
GPU inference or higher FPS. Receipt readiness, saturated-slot fallback, final SBS latency and
weak-GPU contention still require measurement under the shared qualification workflow. The full
transport contract is owned by [Host SBS](host-sbs.md#gpu-owned-near-identical-transaction).

For latency, keep DAV2 and text mask as siblings of the same CUDA root; do not add another stream or graph.
Diagnostic-only parent event nodes now measure both sibling conditional completions from one common
post-setter start. They include scheduling and skipped bodies, are consumed only after exact current
root completion, and do not establish isolated model time or text mask slack. Their semantics are owned
by [Host SBS performance observations](host-sbs.md#performance-observations). Keep shared
RGB-to-NCHW and similarity work before the root, and keep the text mask, text identity, text group
and warp passes after the join.
Saved common-start observations show earlier text mask conditional completion, but a source audit finds
that both text mask interop release and the shared transaction proof remain behind the full graph on
the existing host stream. An earlier diagnostic event alone therefore cannot publish a D3D-readable
current text mask result. The observations do not qualify independent release, current-mask readiness or
an end-to-end latency saving.

The policy no longer forces an inference after four deliveries or `100 ms`. Qualify prolonged
comparison against the fixed real-inference owner with shared-replay, exact-trace, cumulative-drift,
subtitle-transition, weak-GPU-tail, and live-XR evidence.
The acceptance metric is final SBS readiness and presentation continuity, not the raw CUDA-root
event time or a promised reuse percentage.

### Subtitle maintenance and player controls

The November 2 subtitle review is tracked in
[Host SBS review follow-ups](host-sbs-review-followups.md), including original confidence labels,
priority repairs, rejected findings, and the ordinary evaluator's live-composite coverage gap.
Geometry-sensitive subtitle identity, missing-detector failure isolation and native-player caption
references are qualified there separately from interactive move/size and glyph-quality work.

Subtitle pixels are selected by the [text mask](host-sbs.md#text-mask). The line finder, the
contour passes and the earlier glyph model were removed with it. The mask protects all level
text the network marks in the band, not only captions; whether that is right for on-screen text
that is not a caption is a question for live viewing. Complete glyph recall, temporal stability,
live latency and GPU speed of the current route remain unqualified by headless checks; the
file-fed [qualification](../tools/sbsbench/README.md#text-mask-qualification) is the only
harness evidence for it.

Normal subtitle quality takes priority over player-control overlap. A simple local compatibility
fallback may cover controls as well as text, but must leave ordinary no-controls output unchanged;
the [pipeline owner](host-sbs.md) records its evidence and regression requirements. This lower-priority
case remains deferred while no reliable current-controls visibility signal is available.

### Observations from the first live text mask session

One live session on 29 November 2026 (Galaxy XR, browser video, `diagnostics = enabled`) finished
with no invalid result, busy drop or wait failure, and the owner judged the picture good. Three
observations from its log were traced on 30 November and changed in the code; none of the changes
has been seen on a stream yet.

- **Late pictures in one stretch (3-9% of outputs repeated the previous picture).** Not the
  window's place and not the depth job, which took 4.4 ms throughout: a later stretch with the
  browser in the same half of the screen was clean. In the bad stretch about a tenth of the new
  desktop pictures reached the encoder 9 to 11 ms after Windows presented them (`Video capture:
  new content age at handoff` averaged 1.05 ms against 0.2 ms), which leaves no budget to wait
  for the picture's depth (`cadence_ineligible_busy`, `eligible_timeout`). The paced capture
  took one capture for each frame interval, and a pointer update that was waiting at its wake
  was that capture; the picture presented a moment later then waited for the next wake, and so
  did the pictures after it. The capture now keeps the interval for the picture and follows the
  pictures' own present times (see [Virtual desktop](virtual-desktop.md)). That pointer updates
  were the trigger in that stretch is inferred from the timing, not shown by the log: the next
  live log's `Capture pacing:` line and the handoff age confirm or refute it.
- **The browser-video context switched off and on when playback started and ended.** The page
  resized or moved its player. The browser helper answered a changed video rectangle by dropping
  its selection for two of its ticks (about 0.2 s), during which the host has no browser
  authority and text is unprotected. It now stages the moved video again in the failing tick, so
  the gap is one tick. The context still changes across that tick: the analysed region is a new
  one, and its text is observed anew.
- **Flat pictures in the report that contained the first arming of the mask network.** One was
  the first armed root capturing the network's CUDA graph inside its own submission, which used
  up that frame's wait budget (`flat_pending_miss`); the stream's first forced root now captures
  it. The other is the flat output after any subtitle-context change, which is intended
  ([Host SBS](host-sbs.md)) and also appeared at two later context changes in the same log.

### Foreground crowns and disocclusion

A single source image contains no observation of background hidden behind a shifted foreground.
V2 preserves foreground continuity while limiting the slope required by its inverse warp. On a
large raw cliff this converts one discontinuity into a wider safe ramp. Hair crowns, transparent
glass rims, and small near-object tops can therefore bend or stretch differently in the two eyes.

The [tilt fit](host-sbs.md#depth-formula) and inverse projection retain the W105 + Perf106
geometry. The [two-row colour filter](host-sbs.md#subpixel-coverage-at-an-occlusion)
uses the variation in slope to separate a depth step from a continuous shear. This
keeps a slanted stripe from splitting into two copies. It cannot undo a horizontal
stretch already present in the inverse coordinates, as seen near a moving fingertip.
A thin moving feature can hold its width yet still move in depth. A broad object
can keep nearly the same overall width in both eyes while a narrow band along its outline
stretches in one eye and shrinks in the other.

#### Evidence and open questions

- In the 4K-per-eye synthetic test, moving an eight-cell step from row phase 0.4999 to
  0.5001 reduced the marker's horizontal jump from 17.954 px in the previous Z build to
  0.0036 px. A smaller six-cell step still left up to 25.7% of the marker in a region
  expected to be hidden.
- On a seven-pixel line moving by a quarter pixel per frame, the RMS change in visible
  width fell from 0.409 to 0.075 px with point-sampled depth. The RMS change in the
  disparity of the colour centroids rose from 0.517 to 0.576 px. With area-sampled
  depth the latter fell from 0.638 to 0.507 px. Test both inputs during motion and
  after a stop. The model's subpixel edge position is uncertain.
- The sampling optimisation preserved W105's eye fields, centre maps and final RGB.
  Median warp time fell in two runs, but the slower frames did not consistently improve.
  At front strength 12 and behind strength 0, the production build reproduced the
  W105 + Perf106 output byte for byte on 40 hand frames, 24 synthetic frames and 48
  camera frames with people. The separate `near_mid_stop_return` screen against Z was
  neutral. Headset comfort and sustained streaming performance still require a live check.
- Further changes to cross-row shear reduced counts of extreme stretch without reliably
  reducing single-row highlights. With the geometry then held fixed, three independent
  blind reviews found no clear winner among the colour variants. A fingertip can still
  show a short horizontal streak. These later variants remain experimental.

Defer further edge changes until the failure can be measured separately in projected
coverage and final colour. With a planar four-pixel wire and a 2.5 px depth offset,
the projected widths were already 5.75 and 1.72 px before colour filtering. Reversing
the offset reversed the asymmetry. Check local bands as well as full silhouettes and
preserve legitimate perspective differences on slanted surfaces. These controlled
measurements do not establish how often the problem occurs in camera footage.

### Unsupported identities fail flat

Live Host SBS, production conversion, and the maintained evaluator accept only the authenticated
DAV2 Small calibration, required fused DAV2/ZipDepth composite identity, preprocessing closure,
supported [resolution fit](host-sbs.md#authenticated-resolution-fitting), producer/state contract,
and renderer closure. There is no Host SBS model selector or unauthenticated fallback.

### Live telemetry is sampled

Routine depth-health and cumulative outcome samples share the completion receipt's nonblocking
copy/event/map transport. Their validity remains separate from rendering proof and from each other;
capture-time age and publication ordering prevent delayed samples from appearing fresh. Samples may
be missing under GPU load, while offline traces are complete. A live/offline discrepancy must first
be aligned by exact source-frame identity before it is interpreted as a controller difference.
Dump 3D, performance timing and GPU safety queries retain their own lifecycles.

## Qualification priorities

Before changing V2 geometry:

1. Reproduce the issue with a current Dump 3D package and identify whether it begins in the fused
   raw depth, candidate mapping, cliff conditioning, or the inverse warp.
2. Run an exact same-input offline A/B. Do not compare independently captured frames as if they
   were pixel-identical.
3. Run the canonical core and extended evaluator suites and inspect both hard gates and diagnostic
   stereo/artifact movement.
4. Check hair, shoulders, transparent rims, thin structures, flat pages, HDR, scene cuts, invalid
   depth, and all authenticated aspect families. For the window-region route, also check Chromium
   priority, pause, foreground translation and resize, authority changes, desktop/minimized focus,
   other-monitor and spanning fallbacks, exact full-capture canonicalization, multiple videos,
   portrait/square/ultrawide contain-fit padding, and both signs at every ROI edge. For DDup damage
   reuse, separately check dirty and move rectangles inside, outside, and touching each half-open ROI
   edge; repeated and missing sequences; metadata/protected-content failure; WGC fallback; and
   continuous clean proof beyond the retained history ring versus an evicted unchecked interval.
5. Confirm the result in Galaxy XR at the intended depth setting before changing the production
   contract or baselines.

Galaxy XR window-region and subtitle scenarios, each exercised for at least 20 seconds and finished
with five seconds of a static image; the [pipeline contract](host-sbs.md) owns the rules they test:

- Enter and leave both window-region ROI authorities, including Chromium priority, and acquire and
  release a structural content child.
- Move focus from a playing video to the desktop and to a side-by-side app. Verify that the
  video crop and depth history continue. Cover only the sidebar, then the video, and remove
  the obstruction without refocusing. Check native players and host-converted games too.
- Move a same-sized foreground window without changing its content, then resize it across an
  analysis-domain boundary and switch between Chromium-video and foreground-client authority.
  Pure translation must not reacquire the camera; an analysis-domain change must reset state
  instead of comparing incompatible history.
- Enter both the semantic Chromium fullscreen and the generic exact-full-capture foreground-client
  routes; each must keep ordinary full-frame continuity instead of creating an ROI transition.
- Land an input-domain reset on visible static subtitles. The mask must protect the text in the
  first observation, and the plane must take its goal at once without pre-reset state.
- Keep a subtitle on screen across an editorial cut. Its plane must persist.
- Let a caption disappear. A genuine newer valid-empty observation must clear hidden controller
  state; repeated clocks and reuse must hold rather than spend time or manufacture a reset.
- Introduce moving scene text and static non-subtitle text anywhere in the picture. Scene pixels the
  mask marks remain a declared false-positive boundary.
- Append and remove a second line, and repeat an observation. An observation that protects
  nothing must return exact Base, and a repeated observation must change nothing.
- Replace one real subtitle cue with another, including similarly colored glyphs and a genuine
  disappearance. A pixel must lose protection when the mask no longer marks it or the picture no
  longer shows the band's colour there.

Repeat representative cases in SDR and HDR and across authenticated landscape, ultrawide, and
portrait tensor shapes.

The immediate priority is to qualify the single-high fused adaptive pipeline
across paired dumps and Galaxy XR, including high-grid temporal/reuse behavior and the
small-source bilinear-upscale exception. The producer shares its raw histogram traversal with private
normalization while preserving both populations and quantile policies. These are
work reductions requiring paired output and timing evidence, not a new distortion or gain policy.

The frozen ZipDepth branch already uses guarded FP16 feature/mask weights with FP32 public I/O and
convex reconstruction, projection-before-resize, and exact block-diagonal dense replacements for
grouped pointwise convolutions. The accepted graph, measured evidence and rejected alternatives are
owned by [the production fused-model document](host-sbs-prod-zipdepth-convex2x.md#model-only-optimization-result).
Further model/kernel rewrites require fresh evidence of a remaining latency bottleneck; the earlier
attention-GEMM and generic precision experiments are not unfinished production work. Geometry work
remains a precision-first reduction of
ambiguous small-object crown distortion: a candidate must improve glass-rim and small-near-object
witnesses without reintroducing the hair/shoulder discontinuity or hand-boundary halo.

## References

- [Host SBS pipeline](host-sbs.md)
- [Offline Host 3D conversion](whole-clip-sbs-pipeline.md)
- [Local AR glasses](sbs-local-ar-glasses.md)
- [sbsbench evaluator](../tools/sbsbench/README.md)
