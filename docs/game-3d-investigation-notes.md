# Game 3D investigation notes

This file holds the dated history of Game 3D: superseded behaviour ("Until <date> ..."), per-game
investigations and measurement logs that were moved out of the
[ReShade stereo input](reshade-sbs.md) specification and the add-on's README. Nothing here is a present contract; the
specification owns the current rules, and the [setup guide](game-3d-setup.md) is the end-user
guide. Dates without a year are 2026 (month-day).

The passages are grouped by the heading they came from: one of the specification's or, for the
closed defects of the continuity tests, the [add-on README](../tools/reshade/README.md#found-defects)'s.
Each group links to that heading, and a passage that needs it names the sentence it followed there.

Some dated history could not be separated from a present rule without rewording (a parenthesis
inside a rule's sentence, or a measurement that states the reason for a current number). That
text stays in the specification.

## Index by game

| Game | Sections with dated notes |
| --- | --- |
| Assassin's Creed Shadows | [Temporal hold](#temporal-hold), [Frame Generation depth ownership](#frame-generation-depth-ownership), [Holding depth across Presents](#holding-depth-across-presents), [In-progress nominations and pool retention](#in-progress-nominations-and-pool-retention) |
| Clair Obscur: Expedition 33 | [Timing, present-gap and VRAM log lines](#timing-present-gap-and-vram-log-lines), [Admission and command-list observation](#admission-and-command-list-observation) |
| Dead Space | [Admission and command-list observation](#admission-and-command-list-observation) |
| Hogwarts Legacy | [Streamline UI tags and HUD-less pairing](#streamline-ui-tags-and-hud-less-pairing), [Temporal hold](#temporal-hold), [Admission and command-list observation](#admission-and-command-list-observation), [Generations and slots](#generations-and-slots) |
| Stellar Blade | [Layer cross-queue fence](#layer-cross-queue-fence), [Provisional remembered acceptance](#provisional-remembered-acceptance), [Offscreen UI layer](#offscreen-ui-layer), [The layer's pre-UI proof](#the-layers-pre-ui-proof), [Removed hidden-scene rules](#removed-hidden-scene-rules), [Fence-driven conversion and encode pacing](#fence-driven-conversion-and-encode-pacing), [Pictures in flight](#pictures-in-flight) |
| The Witcher 3 | [Direct candidate binding](#direct-candidate-binding), [Layer cross-queue fence](#layer-cross-queue-fence), [Offscreen UI layer](#offscreen-ui-layer), [Generic status line and capture tickets](#generic-status-line-and-capture-tickets), [Freshness limit](#freshness-limit), [Admission and command-list observation](#admission-and-command-list-observation) |

## Timing, present-gap and VRAM log lines

*Present contract: [Timing, present-gap and VRAM log lines](reshade-sbs.md#timing-present-gap-and-vram-log-lines).*

*Followed: "Since 10-22 the render section has steps of its own: `stereo render section` (the export lock, the UI input's ..."*

Before, E33 10-22 logged a 47 ms render
section that no hitch line named.

## Diagnostics switch and per-Present cost

### Diagnostics switch

*Present contract: [Diagnostics switch](reshade-sbs.md#diagnostics-switch).*

*Followed: "The switch's own cost was not measured separately: Verify found no renderer-level GPU difference with it on ..."*

Before selection revision 9 the switch
also gated S3's frame-identity shadow (its clocks, stamps, proposals and log lines) and H2's own
evidence passes, both removed, and with it on candidates were copied rather than bound directly.

### Owed conditioning

*Present contract: [Owed conditioning](reshade-sbs.md#owed-conditioning).*

*Followed: "A probe frame and an armed dump always record both."*

Until the 10-05 review every held generated Present
re-recorded them on unchanged inputs (about 0.25-0.4 ms at 3840x2160).

### Direct candidate binding

*Present contract: [Direct candidate binding](reshade-sbs.md#direct-candidate-binding).*

*Followed: "A Present that renders nothing still binds (a copy into the renderer's slot recorded at acquisition may read ..."*

Before 10-07 only
a rendered Present signalled: a run of Presents that acquired without rendering (depth lost) kept
each read entry busy until the next render and could fill the ring, and a renderer released before
it rendered again (a swapchain recreated at the same size on the same device, or a cached renderer
dropped) left its entry busy until the ring was retired.

*Followed: "The readiness report's `UI layer copies` check warns on a streamed window whose gap exceeded one stream frame ..."*

The Witcher 3's exit screen (10-07)
presented about 590 times a second when the ring first filled; its skips were never counted, so
their cost is unknown.

### Layer cross-queue fence

*Present contract: [Layer cross-queue fence](reshade-sbs.md#layer-cross-queue-fence).*

From 10-05 to 10-06 (5b83f8a5, fcb47ad0, 19fa56a6) the presenting queue instead waited on the GPU
for that value before reading the copy, bracketed by marker signals of its own, with a 1 s CPU
watchdog that released a stalled wait from the CPU and revoked the queue. Live in Stellar Blade
with frame generation on (10-06 13:45:44) the presenting queue was blocked at that wait for 1078 ms
with no fence progress and the game froze for a second: the copy's queue may be paced by, or wait
for, presenting-queue work queued after the Present, so any GPU wait of the game's queue for
evidence can close a cycle. The wait, its reuse for re-offered copies, the marker fences, the
watchdog, the queue revocation, the teardown drain and the timing line's `layer_fence_waits` were
removed.

*Followed: "Census rows record their own `read_order` and `fence_value`; a census copy without proof is omitted, never ..."*

Refusing cross-queue
copies was considered and rejected: the Stellar Blade (SDR, FG off) and
The Witcher 3 (FG on) dumps of 10-04 both record their layer copies as run on another queue than
the presenting one, so a refusal would remove their layer protection; before this fence such a copy
was read with no ordering at all (a torn or next-frame mask, both queues touching the texture).

### Depth handoff

*Present contract: [Depth handoff](reshade-sbs.md#depth-handoff).*

*Followed: "Any real evaluation within those 250 ms is live, Streamline SR's (logical source 0) included; only the ..."*

Until the final review a live evaluation needed a nonzero source, so FG Off in
a game that runs SR and FG through Streamline fell back to Generic for a Present while SR's first
capture was pending.

*Followed: "A shape that comes back sooner (dynamic resolution between two render sizes, an FG toggle and back, an API ..."*

Until 10-31 the inactive entry stayed until a third shape evicted it, so
after 4K then 1080p both displays stayed allocated.

## UI protection

### Source acceptance

*Present contract: [Source acceptance](reshade-sbs.md#source-acceptance).*

*Followed: "The lit count is the layer's own, so a layer that is not comparable with the presented colour is refused the ..."*

Before 10-23 the lit pixels were counted at the layer's pair threshold with the
presented frame, so such a layer counted none and nothing was refused.

### Provisional remembered acceptance

*Present contract: [Provisional remembered acceptance](reshade-sbs.md#provisional-remembered-acceptance).*

*Followed: "A full menu can neither earn nor refute a source (only a selective sample earns), so counting it lapsed ..."*

Until 10-05 a
remembered inferred source kept a plain clock through its invalid samples, and a HUD-less pair's
clock ran through full change sets; until the 10-05 review the clock was wall time from a testable
sample to the next sample that offered the source, so a source absent for a minute (Stellar Blade
SDR with frame generation on, an HDR toggle) lapsed at its first offer back.

### Offscreen UI layer

*Present contract: [Offscreen UI layer](reshade-sbs.md#offscreen-ui-layer).*

*Followed: "While no mask decides and no layer is offered within a second of a refusal, the panel's UI protection line ..."*

Before 11-03 (Stage 3 fix 3, 10-24) every simultaneous-access target and every target
in an enhanced layout was refused, with one line logged once and nothing counted: The Witcher 3
Remastered with frame generation off, whose only UI source is this layer, lost UI protection (the
log report blamed the 100% current alpha left as the only candidate).

*Followed: "Otherwise every clear returns before it resolves its view or takes a lock, and Presents skip the output ..."*

Before WP1b clears and Presents were tracked
with no reader.

*Followed: "UI that moves in the layer can therefore show an edge or tear of as many frames."*

A motion margin, the alpha dilated by 6 texels in rows and in columns, was removed on 2026-10-02
after a live Stellar Blade test: its 13x13 window flattened a band of scene about 13 texels wide
around thin UI strokes in both axes, most visibly around horizontal lines. Replaying Stellar
Blade's equipment menu, its HUD and The Witcher 3's notice board with both shaders
(`--pin-metrics` below, glyphs moved against the unmoved layer), the raw alpha flattened 17%, 47%
and 29% less scene than the margin and less than the binary pin on all three. Its scene tear
stayed below the binary pin's (286, 273 and 392 against 467, 576 and 540), though on the menu it
rose from the margin's 206. The cost is torn glyphs. Moves of 1 to 4 rows or 4 columns, which the
margin tore not at all, tore about 1.2 to 1.4 times the binary pin on the menu, up to about 600
times on the HUD, whose faint halos the binary pin had pinned fully, and up to 429 pixels on the
notice board, where the binary pin tore 0 to 95. Moves of 8 to 16 texels tore about 1.1 to 11
times the binary pin. These are rigid shifts of the whole layer, so real exposure is limited to
UI that animates, such as scrolling lists, slide-ins and compasses; how often the tear is visible
in play is unmeasured. Tagged sources belong to the presented frame and never had a margin.

### Streamline UI tags and HUD-less pairing

*Present contract: [Streamline UI tags and HUD-less pairing](reshade-sbs.md#streamline-ui-tags-and-hud-less-pairing).*

*Followed: "Under frame generation, since 10-05, every later offer of the same snapshot pairs with its own Present's ..."*

Before, every later offer compared the color retained from the Present after the tag, the
interpolated one, so the real frame was never compared, and at 4x the last offers were too old to
pair at all; and until the WP1a review a late first offer was compared with retained color too, so
at 2x a capture one Present late reached only the real Present and compared it with the generated
one, never a valid pair.

*Followed: "Without frame generation every offer counts from its tag, a re-offer included: the Present after the tag, the ..."*

Until the review an FG-off re-offer was compared with the current, newer frame, a pair of two frames
that V2 can pass at low motion (a still camera over animated foliage), so one frame's mask could pin
scene patches.

*Followed: "The pairing reads no frame generation multiplier, only whether frame generation is active."*

Until 10-05 it expected the real frame `generated_frames + 1` Presents
after the tag, held the Presents before it as generated and counted pairs exact with FG off.

*Followed: "The pairing reads no frame generation multiplier, only whether frame generation is active."*

Hogwarts Legacy on 10-05 (Epic launch, DLSS-G 4x multi-frame generation) tagged only HUDLessColor,
with no Backbuffer and no UI color: with FG off, counted pairs that belonged to another frame changed
about every pixel, decided an exact full change set and showed whole seconds of gameplay flat
(source 6) while D read the scene visible (0.45-0.65); with FG on the game tagged its next frame
before the counted real Present, so every Present read as generated and held a decision no real
frame had made, 49 s without a UI mask.

### Temporal hold

*Present contract: [Temporal hold](reshade-sbs.md#temporal-hold).*

*Followed: "So UI and depth take one decision: the next frame's first evaluation (a silent FG scope's refused FG tag call ..."*

Until 11-01 the UI counted its own window of the reported generated
count from that Present, so where the next frame's evaluation began inside it (DLSS-G presenting
earlier frames inside the next frame's recording, Assassin's Creed Shadows' pattern; multi-frame
generation) the next frame's Presents held the earlier frame's decision (HUD edges with parallax
for a moment; session row `fg-on-ui-window-ends-at-next-evaluation-hitch` and five fixed-set seeds, judged by
`ui_frame:held` where depth presented a frame at the Present that offered the tag, and since 11-01 the
other way by `ui_frame:dropped`: a generated Present of that frame within its generated count that
offers no input must hold, where the frame supplied an FG copy and the UI tag is younger than the
evidence age, session row `fg-on-ui-generated-hold-kept`).

*Followed: "Any other Present that offers an input of its own is real, a HUD-less image (offered on every Present it ..."*

Until the 10-05 review only
Present counting held, which fires only once snapshots expire, so every re-offering generated
Present reran the full detection (tiles, reduce, mask and samples) on its real frame's inputs.

*Followed: "A Present carries no real-frame id."*

Until 10-05 the HUD-less tag's present generation was one, and the HUD-less
pairing classified Presents as generated, which held every Present of Hogwarts Legacy's 4x frame
generation (above).

### Informative full claims and H1

*Present contract: [Informative full claims and H1](reshade-sbs.md#informative-full-claims-and-h1).*

*Followed: "Reused or generated depth (`0x40000`) keeps H1 active: the held verdict comes only from samples with current ..."*

Until
the 10-05 review reused depth disabled H1, so under frame generation every generated Present that
re-offered the real frame's inputs fell back to its own S1 decision (often none) and a full menu
over a hidden scene alternated flat and warped at the Present rate.

### The layer's pre-UI proof

*Present contract: [The layer's pre-UI proof](reshade-sbs.md#the-layers-pre-ui-proof).*

The proof replaced S2b's D similarity, which never held where it was needed. S2b proved a layer when
a valid sample read the presented frame visible or ambiguous and the two D within 0.03 of each
other, withdrew it when they differed by more, and cleared it with the guard on an identity change.
In a Stellar Blade SDR session with FG at 2x, FG-on gameplay proved the layer (layer D 0.358 and
0.384 against presented 0.364 and 0.405), but opening a menu suspends FG, which moves depth from
Streamline (viewport 1) to NGX (viewport 0): that identity change cleared the proof, and a fade-in
sample (presented D 0.453, visible, against the layer's 0.538) withdrew it again. The settings page
then read hidden (presented D -0.001 and -0.002) with the layer visible (0.544 and 0.569) and claim
`0x80` on every sample, but unproven, so H1 never applied.

**Shadow statistics for a future dark pre-UI image rule.** *Followed: "Shadow statistics for a future dark pre-UI image rule: removed."*

Selection revisions 4 to 8
also counted in texel 11 the lit presented pixels and those of them that differ from the layer at
the same bound, which nothing acted on. They measured screens that no claim covers, such as Stellar
Blade's SDR loading screen: the layer without coverage is an almost black scene image (invalid on
only 0.2-0.4% of pixels, so V1-valid), the presented frame reads hidden and the layer only weakly
(D 0.15-0.22), so H1 (d) does not apply and it stays 3D.

### Guard refutation, clearing and evidence cost

*Present contract: [Guard refutation, clearing and evidence cost](reshade-sbs.md#guard-refutation-clearing-and-evidence-cost).*

*Followed: "Stellar Blade in SDR measures every sample once its layer is proven, since its target always holds the scene, ..."*

Before fix 1 a set-aside layer (offered, V1-invalid) ran them, not
actionably, for the D proof.

### Removed hidden-scene rules

*Present contract: [Removed hidden-scene rules](reshade-sbs.md#removed-hidden-scene-rules).*

**The first-run shadow.** *Followed: "The first-run shadow: removed."*

Until selection revision 9 a session could run the evidence
passes on every sample frame whatever the claims and log the result without changing a decision
(the first-run shadow, the per-game `UISceneShadow` key, absent meaning the game's first session),
reporting `shadow_hidden_ms`, the run of consecutive samples reading the presented frame hidden while
no source decided. It found Stellar Blade's SDR settings page with FG suspended hidden for about
9 s per visit, which is flat through claim (d) once its layer is proven since fix 1.

**Still screens without a UI source (H2, fix 2).** *Followed: "Still screens without a UI source (H2, fix 2): removed."*

Fix 2 (selection revision 5) added
rule H2: in SDR Auto, a screen on which no UI source decided, that read hidden (D at most 0.05) and
kept 95% of the D grid's cells still for 2 s was shown flat as source 11, behind the per-game
`UIFlattenStillScreens` switch (a shadow that only logged by default).

**Pre-UI change sets (fix 3) and pin only UI (fix 4).** *Followed: "Pre-UI change sets (fix 3) and pin only UI (fix 4): removed."*

Fix 3 offered the offscreen
layer proven the pre-UI scene image as a change-set provider (candidate `0x100`, source 12, the
`UIPinChangedPixels`/`UIPinOnlyUI` switch, the refine rule and its change-set shadow), and fix 4
added rule P2's darkening passes under the same switch.

### Detection passes, status sample and log line

*Present contract: [Detection passes, status sample and log line](reshade-sbs.md#detection-passes-status-sample-and-log-line).*

*Followed: "Stellar Blade with FG tags its Backbuffer on real Presents only; a key that changed with it discarded every ..."*

Before S2a the status key also held acceptance bits and stored flags, and a change of it
discarded the pending sample.

### UI counters

*Present contract: [UI counters](reshade-sbs.md#ui-counters).*

**UI counter word layouts.** *Followed: "Tools use the named indices; no log, dump or replay tool reads the words themselves."*

From 180f1842 until this layout shaders wrote 26 words, `decided` with eleven, sources 0-10 by
index, the retired 7 and 9 as zero words. Shaders through dc7e3c77 wrote 31 words (29 before fix 3, 28 before fix 2):
`decided` had thirteen, sources 0-12 with the removed H2's 11 and fix 3's 12 kept as zero words,
words 14 and 18 were S1's invariants (zero by construction, no longer written since selection
revision 10) and word 30 fix 3's `refined`; S3's identity verdict words 31-35 (a 36-word texture
from a shader with `SUNSHINE_UI_IDENTITY`) were removed with S3.

### Offline detection replay

*Present contract: [Offline detection replay](reshade-sbs.md#offline-detection-replay).*

*Followed: "Without it the layer makes no claim (d) and its pre-UI image never acts."*

Before fix 1 it had the guard observe a
synthetic gameplay sample at tick 800 that proved the layer by D.

## Panel controls and calibration display

*Present contract: [Panel controls and calibration display](reshade-sbs.md#panel-controls-and-calibration-display).*

**Previous ray renderer: component removals.**

The following component-removal results are historical evidence for the previous ray renderer.

The first component removal was delayed-color-frame rendering in SunshineGame3D. Its export
already required the current color frame; the unused history textures and copy passes are now
removed. That version rejected legacy `Delay_Frame_Mode=1` requests, including profile defaults,
even with export disabled. Its depth temporal filtering was separate. The original
SuperDepth3D reference retains its own output modes. This removes source complexity, not work
that previously ran in supported full-SBS export.

The external SunshineGame3D milestone became dedicated to full-SBS export and mono game presentation. Legacy anaglyph,
interlaced, checkerboard, frame-sequential, frame-packed, compressed display, VR-distortion and
REST output paths have been removed. That milestone rejected unsupported display opt-ins and
`SUNSHINE_SBS_EXPORT=0`, and overrode `DoubleBuffer_Mode=0`. A later cleanup removed those
compatibility definitions entirely. Current native Game 3D is enabled or disabled in the add-on panel.
At that milestone original ray search,
internal depth filtering, sharpening, HDR and export annotations remained. The separately supplied
original SuperDepth3D reference retains its own final-AA option.

SunshineGame3D no longer exposes or runs final image AA.
The add-on and Home editor both omit this option; old `USE_AA` preset entries are inert.
Packing retains the exact AA-off texel fetch. At that milestone internal ray de-artifacting and
depth-edge filtering remained; the sole Sunshine warp has since replaced them. The AA removal favors fine-detail contrast over the modest shimmer reduction
observed with the final filter; it does not claim to fix disocclusion halos. The installer
no longer requires AXAA for current Game3D sources; explicit original SuperDepth3D reference
installations retain their matching dependency.

The earlier final-AA removal had exact default and stronger Manual renderer comparisons covering static and moving
inputs. Their test-only fixed clock preserves the original adaptation while giving both versions
the same startup and capture sequence. A combined production add-on plus shader 4K PQ comparison
also preserves complete source/depth, mono and final AA0/AA1 output bytes. These bounded regressions
are historical evidence for that removal, not acceptance of later shader changes. They do not
establish halo improvement or a frame-rate gain; most removed modes were already inactive
in full-SBS export.

## Source resolution and aspect fit

*Present contract: [Source resolution and aspect fit](reshade-sbs.md#source-resolution-and-aspect-fit).*

*Followed: "A fitting size requests a fresh ring under a new nonce."*

Until the 10-05 review the
nonce was written first, and an aspect-mismatched stream kept the game packing and fencing
every Present into a ring nobody read.

*Followed: "A fitting size requests a fresh ring under a new nonce."*

Until 10-23 every aspect difference above 0.5% was refused.

## UI decision framework

*Present contract: [UI decision framework](reshade-sbs.md#ui-decision-framework).*

**S3 snapshot ticket.** *Followed: "S3 snapshot ticket: removed."*

S3 gave every UI candidate snapshot an immutable ticket with
GPU frame stamps from two per-device clocks (a present clock advanced at every foreground Present
and a token clock written after each Backbuffer tag snapshot), paired an image with its final-image
reference only by equal labels, had the CPU propose labels (`b2` words 6-9) that the GPU verified
against the stamps at `t9` (decision texel 12 `.z`/`.w`, five identity counter words), and would
have held T1 by token. It ran only as a diagnostic shadow behind the Diagnostics switch and never
decided.

## Streamline depth selection

### Source ownership and the frame's own depth

*Present contract: [Source ownership and the frame's own depth](reshade-sbs.md#source-ownership-and-the-frames-own-depth).*

*Followed: "With FG on, DLSS-G presents a frame's real Present and the generated Presents it adds for it in either order, ..."*

Until the 10-27 review only the first counted, so a hitch of the source age between a frame's
evaluation and its later Presents made them mono (`inactive_views`, `retained_depth_expired`), and
the first Present after the pause without depth restarted the stereo fade (the session timelines'
`fg-on-hitch-*`, `fg-on-dlssg-in-flight-hitch-after-sources` and
`fg-on-live-compute-hitch-after-sources`).

*Followed: "A copy's frame is the Present ordinal of its producer list's submission on the presenting queue (the reader, ..."*

Until 11-01
any queue that had ever acquired depth counted as presenting, so after FG moved Present to DLSS-G's
queue a render queue that presented with FG off earlier in the session stamped its later copies with
their submission's Present, which gives no generated window: after a freeze of the source age the
frame's generated Presents were mono, only in a session where FG had been off before (PD9, seam row
`PD9 producer_submitted`).

*Followed: "A submission or evaluation more than the declared count of Presents after the frame's first stamp is a later ..."*

Until 10-31 the count ran from the stamp: those
earlier Presents used the window up, and after a hitch of the source age before its real Present
the frame's own generated Presents were mono, a 2D flash right after the freeze (three at MFG 4x;
soak seed d40ba4d5b7c456ee at frame 126; the session timelines'
`fg-on-generated-in-evaluate-hitch-before-real-2x`, `-3x`, `-4x` and
`fg-on-generated-before-own-evaluation-hitch-before-real-4x`).

### Generic status line and capture tickets

*Present contract: [Generic status line and capture tickets](reshade-sbs.md#generic-status-line-and-capture-tickets).*

*Followed: "- `proven tracked=T unobserved={unrecorded=.. unreported=.. invalidated=.. missed_reset=.. uncovered=..} ..."*

Before 11-03 the last was judged per method
table with a cache of 8 tables and at most 16 new checks a second; every list of The Witcher 3 (its
own table) and the alternating fixture's suspending list (another module table) counted.

### Copies before the frame's Present

*Present contract: [Copies before the frame's Present](reshade-sbs.md#copies-before-the-frames-present).*

*Followed: "The copy's tick, from which the source age of every later hold of it counts, ..."*

Until 11-01 it
kept its tag call's, so a hitch or a game thread preempted between the frame's calls and its
Present aged the held copy by that delay, and a later Present that could only hold it went mono
early (the session timelines' `fg-on-deferred-tag-hitch-after-sources-held`).

*Followed: "A Present with none since is an earlier frame's, and so is one whose count the tag call's exceeds: the ..."*

Until 11-01 any other count reached it, so the next frame's
copy could be made at the previous frame's Present (lane L-fg, F67; seam rows `P5 deferral's
Present without frame generation`).

*Followed: "Counting from the previous frame's Present instead would end the wait at an earlier frame's Present that ..."*

Until C7 closed (10-26) a deferral waited whenever DLSS-G had evaluated anything in its scope
within the source age, so once DLSS-G stopped each frame's copy lapsed unmade until that age
passed, and the held copy aged out first.

*Followed: "The tag call and DLSS-G's evaluation are stamped with the ordinal of the Present that presents the frame ..."*

Until 10-28
the source age alone lapsed it, also at its frame's own Present after a hitch of that age between
the frame's calls and its Present: DLSS-G's evaluation of the frame had stood aside for the
deferred copy, so the frame had no FG copy and the Present was mono (`inactive_views`), the stereo
fade restarting, in any game whose FG depth tag is `ValidUntilPresent` and copied there.

### DLSS-G's own evaluation

*Present contract: [DLSS-G's own evaluation](reshade-sbs.md#dlss-gs-own-evaluation).*

*Followed: "Without one the display holds the viewport's SR copy, of the same epoch and younger than the source age, ..."*

Until 10-27 only that retained copy was
held, older by the frames without depth before FG On, and mono once it passed the source age while
the frame's own SR copy was readable (`retained_depth_expired`, FG `no_completed_snapshot`; the
session timelines' `fg-on-dlssg-in-flight-*`).

*Followed: "Its copy counts when it was recorded, or waits for the frame's Present (a deferred copy, R2), while the ..."*

Before 10-26
(the session timelines' known gap C6) any tag copy within the source age kept every later frame's
evaluation out, so DLSS-G's fresher depth was copied only once that copy's hold expired; on its
compute list, readable three evaluations later, those Presents were mono.

### Frame Generation depth ownership

*Present contract: [Frame Generation depth ownership](reshade-sbs.md#frame-generation-depth-ownership).*

*Followed: "Assassin's Creed Shadows (10-24) untags its FG depth in every frame and so cancels almost every deferred ..."*

Until 10-26 (the continuity invariant's known gap C4) a frame without any FG call
missed nothing, nor did a frame whose tag left it to a DLSS-G evaluation that never came, so after
a single FG copy the scope kept the viewport's SR/RR depth out for a second while the display could
hold that copy only for the source age.

*Followed: "A single FG copy amid frames without one (Shadows, 10-24) still switches twice: it is shown at its Present ..."*

Until
10-25 the second frame without an FG copy switched to SR depth (and the next FG copy back), and a
silent scope whose SR copy was not yet readable dropped the held FG copy as a changed source.

*Followed: "The lineage's owner, established on the FG role or already on the viewport's ordinary source (a Present ..."*

Until 10-31 every scope copy was
invalidated, so DLSS-G's compute copy in flight at its own Present never showed after the Off and
the display held the older copy beside it (the session timelines' seeds 40e5fd9a22d273bc and
64863a396a5d6dd5), or the queue lost its association and the Present was mono (117a6b99131447b1);
and the floor was the owner's last selected copy, matched only on the FG role, so a pending FG copy
never shown became the floor and an owner already on the ordinary source took none (seed
c40a42f921da5ba0 at frame 149 showed frame 144's SR copy after frame 146's FG copy).

*Followed: "While another viewport's view in that epoch is active, the scope's view passes to the viewport's ordinary ..."*

Until 11-01 the view went there, and the other viewport was the one active view
until this viewport's next evaluation, so the other viewport's copy showed at FG Off's next Present
(a view that stopped evaluating, past the source age, makes nothing ambiguous).

*Followed: "Every ordinary evaluation of a viewport whose FG options are observed off, or whose role is retired, ..."*

Until
10-28 such a copy became the viewport's FG view again beside its SR view: every Present after the
Off read two active views (`ambiguous_views`), moved the gap watermark over each readable SR copy
and held the stale FG copy until it expired (the 10-28 review's P1, in any game whose FG depth tag
is copied at its Present, and at any Off racing DLSS-G's evaluation).

*Followed: "Where a pending or missing FG head's own completed copy is of a frame before FG Off retired the role (its ..."*

Until
10-28 FG Off moved the owner's admission watermark to the newest capture, or left a namespace head
no view named, which the next Present read as an interruption: either revoked the viewport's SR
copies recorded since the shown FG copy, so a Present before the next SR copy was readable held the
older FG copy (`completed_before_gap`), or went mono once that passed the source age, and a
released association could hand the queue to Generic.

*Followed: "Once the copy expired the queue may hand over to Generic."*

Until 10-26 (the session tests' continuity gap C8) FG
Off dropped the FG copy at once, as a changed source while the SR copy was in flight or as a released
association at a color-only Present, so in Assassin's Creed Shadows each FG Off could lose depth
until SR was readable (110-235 ms).

### Holding depth across Presents

*Present contract: [Holding depth across Presents](reshade-sbs.md#holding-depth-across-presents).*

*Followed: "No older depth follows newer (owner ruling 10-30 Q3): a selected copy of the retained copy's display lineage ..."*

Until 10-31 FG Off
could show the lineage's SR copy that the FG hold had kept off-screen, two frames older than the
held FG copy, and hold it for about 125 ms (the session timelines' seed c40a42f921da5ba0 at frame
149).

*Followed: "A failure refuses only the snapshot's pixels: an observation loss, for one, invalidates the recordings open ..."*

Until 10-26 every failed copy dropped the retained copy, so the first command
queue a game created while depth was live (the native observer installs its hook for it, an
observation loss: `loss=global_observation_loss`), as a DLSS-G swapchain's queue the first time
frame generation presents, made one Present mono while a copy younger than the source age was
retained (the session tests' continuity gap C3).

*Followed: "Dynamic mode with `numFramesToGenerate` 0 names no tie viewport: the SDK header does not say whether it then ..."*

Until late on 11-01 its viewport broke the tie (the contract matrix's pending row
`S19-dynamic-zero-frames`).

*Followed: "A confirmed Off of any viewport binds no FG scope: beside one enabled viewport that viewport is the scope, ..."*

Until R5-3's fix review the
all-Off read was the newest Off, whose sequence every call rewrites: with Off set on two viewports
each frame it named either one by the calls' order around the Present's read, and each flip moved
the UI's FG viewport, which keys its source qualification where no Streamline UI tag names a scope,
so the qualification restarted (probe row `test_all_off_read_is_stable`).

*Followed: "The other viewport keeps copying its depth every frame although no Present can show it while the tie is ..."*

Until 11-01 two active SR viewports were mono
also with FG bound to one of them (the contract matrix's pending row `S19-two-active`), and at FG Off
the other viewport could be the one active view until this viewport's next evaluation, its copy
shown at the next Present.

*Followed: "Without such a copy its own result and reason stay, and the display holds as for any missing frame."*

Until 10-28 every such nomination revoked
depth: the Present held an older copy while the frame's completed copy was readable, the next
Present found that copy `completed_before_gap`, and a second failure within the source age left
the held copy to expire, mono while newer copies were readable (Assassin's Creed Shadows' 10-25
losses above; about 1 s of mono on the session fixture with every other SR tag unprovable; with FG
on, a refused DLSS-G attempt revoked the previous frame's compute copy).

### Freshness limit

*Present contract: [Freshness limit](reshade-sbs.md#freshness-limit).*

*Followed: "Under required FG a present without a nomination still names the FG scope but no sequence; that gap holds the ..."*

Before this, The
Witcher 3 with FG on (one to four generated frames) dropped depth for 94-172 ms whenever one real
frame's FG tag capture was refused (`status=unsupported_lifetime`, reported as
`source_changed`).

### In-progress nominations and pool retention

*Present contract: [In-progress nominations and pool retention](reshade-sbs.md#in-progress-nominations-and-pool-retention).*

*Followed: "The attempt ends recorded (a pending successor) or refused (a missing frame, the interruption rule above), ..."*

Until 10-28 it always held, one frame behind the readable copy at each
such Present (Assassin's Creed Shadows' FG Presents racing its SR evaluates), because a refusal then
marked a gap.

*Followed: "The pool keeps these for every head a Present can take (`selectable_head`): the provider's newest nomination, ..."*

Until 11-01 only the
namespace's newest nomination was kept, so with the tie broken on the other viewport its newest
copy, readable from its list's Reset on another queue, or its FG lineage's SR stand-in at FG On
could be recycled by the other viewport's record or the idle sweep before the Present, which then
held or went mono (the R5 review's R5-1).

### Scene-depth contract and the direct provider

*Present contract: [Scene-depth contract and the direct provider](reshade-sbs.md#scene-depth-contract-and-the-direct-provider).*

*Followed: "The same holds when the frame's untag (a null `slSetTagForFrame` or `slSetTag`) ended that tag after its ..."*

Until 10-26 it began one, so outside frame generation such a frame's Present was mono (the
API contract matrix's `S1-evaluate` row, and its untag form, which the session timelines found).

### Admission and command-list observation

*Present contract: [Admission and command-list observation](reshade-sbs.md#admission-and-command-list-observation).*

*Followed: "A submission is not a lifecycle event (Close already ended the recording), and a destroy event retires the ..."*

Before this split, a comparison of ReShade's barrier event
with the hooked states agreed in The Witcher 3, Expedition 33 and Hogwarts Legacy; every Dead Space
mismatch was the separately transitioned stencil plane.

## Direct NGX depth selection

*Present contract: [Direct NGX depth selection](reshade-sbs.md#direct-ngx-depth-selection).*

*Followed: "At FG Off the frame's FG copies, kept as lineage copies, and the next NGX evaluation's copy supply depth; an ..."*

Before the final review a UE title with NVIDIA's DLSS plugin and
the Streamline DLSS-G plugin copied its full depth plane on every real frame with FG on, for no
consumer.

## Controlled camera-depth candidate

*Present contract: [Controlled camera-depth candidate](reshade-sbs.md#controlled-camera-depth-candidate).*

*Followed: "Unsupported current frames stay mono. The historical fixture below supplied its own known inputs."*

For an explicitly validated projection `d = A + B/z`, the candidate computes inverse distance
`q = (d-A)/B` and prepared depth `D = 1/(1+K*q)`, where `K` is supplied by the independent
scene-gain controller. It does not
select or clamp to scene percentiles. It does not forcibly map finite far to one; true infinity
maps to one. Ordinary floating-point storage still limits distinguishable distances.
Metadata must keep the prepared depth and convergence representable in the actual RG16F textures;
rejecting an unrepresentable configuration is separate from discarding scene depth extremes.

The convergence field is `referenceZPD*K*(q0-q)`. Holding `K` and `referenceZPD` fixed lets `q0`
move the screen plane without changing the inverse-depth slope. The active candidate bypasses
the competing legacy scene gain/convergence adjustments while preserving their saved controls.
The active candidate also omits the legacy compatibility translation added after ray search;
otherwise a zero convergence field would still have nonzero binocular disparity. Its stored
compatibility setting is preserved for the original path. Ray search, reconstruction, anti-aliasing,
sharpening, export and HDR remain the original-derived pipeline. Full rendered disparity still has
the renderer's existing occlusion and range limits.

## Experimental raw-depth automation

### Source changes and missing depth

*Present contract: [Source changes and missing depth](reshade-sbs.md#source-changes-and-missing-depth).*

*Followed: "A pause after a Present without ready depth is part of the loss, since that flat image stayed on screen."*

Until the 10-27 review the loss ran from the last ready Present, so a pause whose first
Present after it was correctly flat (FG On: a generated Present of a frame whose DLSS-G copy was
still in flight) restarted the ramp at the real Present 8 ms later, and the Presents shown without
Game 3D returned before the ramp heard them, so stereo came back at full strength after seconds
of Enable Game 3D off.

## Presentation scope

*Present contract: [Presentation scope](reshade-sbs.md#presentation-scope).*

*Followed: "The store read and the update share one hold of the view's lock (present threads only; taken before the ..."*

Until
11-01 (lane L-fg, F1 and F70) the store was read twice outside that lock: an
options call between the two reads gave `present_deferred` another mode than
depth and the UI, and an older read could be applied after another present
thread's newer one, which the next ambiguous read kept (probe row
`test_present_fg_one_store_read`).

*Followed: "A consumer that finds no snapshot taken for its swapchain's Present takes its own for that call only; the ..."*

Until 11-01
that read became the thread's snapshot, so where depth's present events frame no
Present (depth not registered) every later Present of the swapchain on that
thread read the first one (lane L-fg, F68; probe row
`test_present_fg_fallback_one_shot`).

*Followed: "An options call during a Present is the next Present's for both."*

Until 11-01 the provider runtime and each
exporter runtime kept a policy of their own (`source_policy`,
`source_alpha_policy`), updated from two reads at two points of the Present,
between which the settings lock, the video-memory query and the renderer's
configuration ran: an options call between them gave that Present's UI one
mode and its depth the other (rows `fg-on-between-ui-and-depth-reads` and
`fg-off-between-ui-and-depth-reads`: `fg_modes:disagree`), and a runtime created
during an ambiguous period began with an unknown UI mode beside an older
runtime's known one, its depth policy unconfirmed (probe row
`test_present_fg_snapshot`).

*Followed: "The busy rules are deleted with it: the provider's policy requires FG only from an observed enabled mode, so ..."*

Until 11-01 the mode lived in the camera
records: a read that lost the writers' race (the observer snapshot's eight
attempts) was busy, with six rules for it (the provider's busy read before any
confirmed mode required FG; the SL route took an existing publication as owned,
so an FG-off or silent viewport's SR evaluation was dropped; nested capture did
not treat it as ownership; NGX copied; the UI kept its last known mode;
`present_deferred` took the viewport as generating with no generated Presents,
so an MFG frame's deferred copy lapsed at its own Present after a hitch, row
`fg-on-lost-metadata-read-hitch`) and two more (DLSS-G's inputs found no FG
scope; the SL UI tags took FG as off); an options call that lost its write to a
camera writer bumped `fg_loss_revision`, which left the mode ambiguous for every
reader (FG input revoked) until the game's next options call (probe row
`test_frame_generation_mode_store`).

*Followed: "The store commit and the fan-out up to the UI invalidation run under one more lock, `fg_transition_lock`, ..."*

Until 11-01 nothing
ordered them: an Off whose `retire_source` took the capture lock after a newer On's
`frame_generation_restored` (an engine calling the options from two threads at a toggle) left
the FG role retired while the store said On, and as every later On repeats the mode, nothing
restored it until the next FG Off-to-On toggle: no live scope, no presenting window, DLSS-G's
and the deferred tag copy both made (lane L-fg, F81; probe row `test_fg_transition_order`,
through the probe-only `testing::set_fg_transition_seam`).

## Exporter test boundary

*Present contract: [Exporter test boundary](reshade-sbs.md#exporter-test-boundary).*

*Followed: "This packaging has no source behavior or fixture-oracle change."*

Until 11-01 the header was `exporter_test_access.h`, included in seven
stages that kept the refactor's original definition order for its identity
proof; until 11-27 the exporter was one translation unit whose parts were
`.inl` files.

## Selecting scene depth

*Present contract: [Selecting scene depth](reshade-sbs.md#selecting-scene-depth).*

Historical note, recorded on 2026-09-13 with a manual Generic Depth selection that no longer
exists: in one reported game, changing the selection by hand replaced flat or saturated shader
inputs with spatially varying scene depth. The previous extreme signed depths had saturated the
shared preparation, making positive Depth Adjustment settings produce the same separation while
zero bypassed stereo. Changing either warp's strength formula would not correct the selected source.

### Capture sets and the end-of-frame copy

*Present contract: [Capture sets and the end-of-frame copy](reshade-sbs.md#capture-sets-and-the-end-of-frame-copy).*

*Followed: "Such a member, once idle, leaves every set but the one it anchors (`released_by_game`, the add-on's reference ..."*

Until 11-01 a scene the game recreated with the same geometry (a
settings change or a reload) kept its released predecessor as an idle member for as long as the
set lived: the single source counted as a rotation (bound through the stable copy, one more copy
per Present while effects read depth) and the old allocation and its backup were never freed
(deferred item 3, J10).

*Followed: "A member not copied still has the crop it drew observed, as its copy would have, so a crop change advances ..."*

Until 11-01
every working member was copied on every Present (on D3D12 a snapshot and a publish copy of the
whole plane apiece) although nothing read the copies of members not shown or sampled, and the
selected member's copy was tried a second time, so a refused one counted twice in
`end_of_frame_refused`.

*Followed: "Its `CLEAR` still declares the `DEPTH_WRITE` state the pass writes the depth in, so it proves that state for ..."*

Until 11-01 a resuming pass's `CLEAR` or `DISCARD`
was observed as an erase after the draws of the recording the pass was suspended in: the capture
crop restarted at the next draw (a later quarter-view part of the pass narrowed the scene's crop to
it), and the cleared gate and the lineage saw an overwrite (the alternating fixture's
`--resume-pass` case).

*Followed: "The discard also overwrites the plane for the transfer lineage and the cleared gate, as a `DISCARD` at a ..."*

Until 11-01 the
ending access was not read, and the copy of such a frame read undefined depth.

### Scene-depth selection limits

*Present contract: [Scene-depth selection limits](reshade-sbs.md#scene-depth-selection-limits).*

*Followed: "A copy the game itself made before the discard can still be shown (the copy exception above); otherwise only ..."*

Before 11-01 such frames were copied as they were, which on a driver that
really discards is undefined depth.

## Generations and slots

*Present contract: [Generations and slots](reshade-sbs.md#generations-and-slots).*

*Followed: "Returning to the game therefore publishes one generation, for the reattached receiver's new nonce."*

Previously the
stale nonce was answered first, so each return built two 7680x2160 generations, each a 24-120 ms
present-thread step in Hogwarts Legacy, and discarded the first.

## Claiming and releasing slots

*Present contract: [Claiming and releasing slots](reshade-sbs.md#claiming-and-releasing-slots).*

*Followed: "While the host encodes a frame it therefore holds only that frame's slot and leaves the producer three."*

Before, the replaced slot stayed `reading` until that encode returned,
so for about 9 of every 11 ms at 90 fps the producer of the three-slot ring had one slot.

## Fence-driven conversion and encode pacing

*Present contract: [Fence-driven conversion and encode pacing](reshade-sbs.md#fence-driven-conversion-and-encode-pacing).*

*Followed: "Such waits ran 4.4-15.3 ms past their bound on average and up to 24 ms in `RemoteEncodeImageWaitTest` (live ..."*

Until 10-06 every loop iteration also
began with a zero-timeout pop of the empty stream-gamma queue, so the loop ran at most once per
tick: in Stellar Blade at 4K the host claimed 56-62 new frames/s of a 90 fps stream while its fence
wakes arrived on time and the add-on replaced 25-109 finished frames/s that it never claimed.

*Followed: "The encoder's 250 ms completion budget then starts when that input completes (2 s at most, the default GPU ..."*

On 10-06 the game's first frame-generation enable kept the host's own
conversion off the GPU for about 300 ms: the fixed budget failed the encoder at 251 ms with
`input_producer=pending_at_251ms`, blocked new encoders, rebuilt the session, detached the receiver
and so made the game build a second export ring.

## Pictures in flight

*Present contract: [Pictures in flight](reshade-sbs.md#pictures-in-flight).*

*Followed: "A thread of its own (`encode_pipeline_t`) waits for the pictures in submission order and publishes each ..."*

Before, on 10-06 in
Stellar Blade at 4K with FG on, `encode_frame()` waited for each picture: NVENC's completion wait
averaged 8.5-12.2 ms (about 5 ms uncontended; the rest is the conversion's GPU work queued behind
the game's) and the host took 55-71 new frames/s, against 80-90 with FG off.

## Validation and remaining device check

*Present contract: [Validation and remaining device check](reshade-sbs.md#validation-and-remaining-device-check).*

**Milestone evidence of 2026-09-13.**

The dated milestone evidence below is historical and does not establish acceptance of later
automatic-only cleanup or jitter changes.

On 2026-09-13, SunshineGame3D passed the actual-runtime milestone checks. The rename-only
version produced byte-identical final pixels against the original on the tested 1080p scRGB
scenes with AA on and off. After the HDR fixes, AA-off pixels and measured disparity endpoints
remained identical; the intended AA color changes passed independent checker and exposure
oracles. HDR10 interpolation failed on the original and passed after decode-before-filtering.
Full D3D11/D3D12 rendering, 4K scRGB/PQ, the production automatic selector, and the named
producer's SDR/scRGB/PQ receiver/overlay tests passed. The installer preserved the existing
game values and installed the new effect into both test games with backups.

The local evidence is `cmake-build-relwithdebinfo/game3d-milestone-20260913/review.md`.

## Closed defects of the continuity tests

*Present text: [Found defects](../tools/reshade/README.md#found-defects).*

C3, a command queue created mid-session (10-25, T1), is closed (10-26): installing the native
observer's hook for the new queue is an observation loss that refuses the next Present's fresh copy
(`consumer=recording_invalid loss=global_observation_loss`), and a failed fresh copy dropped the
retained display copy, so that Present was mono while a copy younger than the source age was
retained. A failed fresh copy now holds the retained copy as a pending successor does
([Streamline depth selection](reshade-sbs.md#streamline-depth-selection)); the provider fixture judges the frame after its first
queue created mid-session (the UI hook's second queue) as any, and the seam characterization pins
`decide_failed_copy`.

C4, an FG scope that outlived the copy it can show (10-25, T2), is closed (10-26): a scope stayed
live for `fg_silent_ms` after its newest accepted copy unless an FG call marked a miss, and kept the
viewport's SR/RR evaluations out meanwhile, while the provider holds that copy only for the source
age. A frame with no FG call marked none, nor did a frame whose FG tag left it without a copy within
`fg_silent_ms` of DLSS-G's own last copy (the miss was left to a DLSS-G evaluation that need not
come), so after a single FG copy the Presents were mono from about 250 ms to a second although each
frame's SR input was copyable. Any frame that records no FG copy now misses the scope: each frame of
the viewport begins with its Streamline constants, a live scope expects the frame to record an FG
copy (in flight or accepted), and when the next frame begins with none recorded since, the scope
turns silent, so the viewport's SR/RR evaluations supply it, ready when the held FG copy expires
(`depth_capture::frame_generation_frame`). A frame whose only FG input is DLSS-G's compute copy
still supplies the scope: the SR input it keeps out while that copy is in flight was C1's, which
Step 4's fence observation makes readable at its Present; since C1 closed (10-27) the timelines
judge that SR input as the scope's (`supply::owned`). That held
for the frame after it too, whose SR input the still-live scope keeps out while its Present can
show only the scope's newest readable copy, three DLSS-G evaluations old: the first frame without a
compute copy loses depth when that copy expires before its Present (real frames of about a quarter
of the source age or longer), which the round 3 review found (soak seed `76a7d0a6922d20ea`, frame
104; `20*sr=local; fg=on,sr=local,dlssg=compute,generated=3; 11*sr=local,dlssg=compute,generated=3;
10*sr=local,generated=3` loses frame 32). With fence observation that compute copy is readable at
its own Present, so the timelines tagged that SR input with C1 as well until C1 closed (the
regression timeline `C4-compute-copy-stops` keeps the shape, now judged as any). The
timelines also model the precedence itself: the SR input of a frame after one that supplied an FG
copy is the scope's (`continuity::supply::owned`), so that frame's Present is judged as any but its
SR input leaves no readable copy for later Presents. And C8's frames (until it closed) included FG Off after an FG copy
that met a limitation (DLSS-G's compute copy, or until C6 closed one inside its window) with no readable source
since, which the display may hold as well. The witness became the regression timelines
`C4-no-fg-call` and `C4-cancelled-fg-tags`, the seam characterization pins the rule, and C6's
witness, whose SR evaluation now supplied, became a frame shape with DLSS-G's compute copy and no SR;
C6 then also recorded, as a dropped hold, the SR copies that compute copy supersedes, until it closed.

C6, DLSS-G deferring to an earlier frame's FG tag copy (10-25, T2), is closed (10-26): DLSS-G's
evaluation added no depth copy while any FG tag copy of its scope was younger than the source age
(`tag_copy_recent`), a precedence meant for the same frame's tag, so a frame without an FG tag of
its own had DLSS-G's fresher depth copied only once that copy's hold expired, and on DLSS-G's compute
list (then readable three evaluations later) those Presents were mono. The precedence now belongs to
the frame DLSS-G evaluates, the viewport's newest, begun by its Streamline constants: a tag call is
that frame's when both name the same frame (its token), or, where either names none, when it came
after those constants (its call sequence). DLSS-G stands aside when that frame's tag copy was
recorded, or waits for the frame's Present (R2), while the scope's newest tag copy is younger than
the source age (`frame_generation::depth_tag_precedence`); without the viewport's constants the
source-age rule applies as before. The witness became the regression timeline
`C6-dlssg-after-tag-copy`, which is lossless: any loss a known gap records fails it
too. The seam characterization pins the rule. C6's tagging (a frame without an FG tag, with
DLSS-G's evaluation, within the source age of an FG tag copy) also covered losses of DLSS-G's
compute copy that keying the precedence does not change, which the add-on loses the same way on
the build before this fix and which no row records now, so their soak seeds fail as the other
unrowed ones do until the owner decides them: a silent FG scope's first compute copy, made as the
FG copy that the display holds over the viewport's SR copies (`frame_generation_holds`) expires,
supersedes those SR copies before it is readable (soak seed `8227e2e85dc62560`, frame 123; no
fixed-set seed loses depth that way), and FG turned on with DLSS-G's compute copy its only FG input
drops a held copy younger than the source age (seed `f44999a9be60c936`, frame 70, which fails at
frame 115 anyway). `b76037565ceead51`, failing before, loses the same way at frame 40.

C7, an FG tag copy deferred to its frame's Present that waited for DLSS-G (10-25, T2), is closed
(10-26): under FG such a copy (R2) was made at the first Present after DLSS-G evaluated a frame
following the tag whenever DLSS-G had evaluated anything in its scope within the source age, refused
evaluations included. When DLSS-G stopped evaluating while the game kept tagging (generation paused,
its evaluations dropped, or DLSS-G evaluating some frames only), each frame's copy lapsed unmade
until that age passed while the held copy aged out first, so those Presents were mono although each
frame's tag was copyable at its Present. A deferral now waits for DLSS-G only while DLSS-G evaluates
every frame: an evaluation in its scope within the source age, and one since the viewport's previous
deferred frame's newest tag call, which is that frame's own (with no earlier deferred frame of the
viewport in the epoch it waits as before). Otherwise its frame's Present is the first after a game
list executed on the presenting queue since the tag call, the rule without DLSS-G's evaluations, or
the first after an evaluation that followed the tag call (`frame_generation::deferral_evaluations`).
So the frame after DLSS-G's last evaluation still waits, the held copy standing in for it, and each
later frame is copied at its own Present; when DLSS-G evaluates every other frame, a frame it
evaluates is copied after that evaluation and the next one waits. Counting from the previous frame's
Present instead would end the wait at an earlier frame's Present that DLSS-G makes after a frame's
tag call and before its evaluation, which the provider fixture's command-less FG tag case pins. The
session timelines model the one frame that still waits: a frame with a deferred FG tag copy and no
DLSS-G evaluation of its own, after DLSS-G evaluated a frame since the previous frame whose tag copy
was deferred (or with none before it), within the source age of that evaluation, supplies that copy
as permitted only, since its Present holds the earlier copy and leaves no readable copy for a later
frame's loss. The witness became the regression timeline `C7-dlssg-stops`, and the seam
characterization pins the rule. Two soak seeds that lost depth at frames C7's tagging covered, within
the source age of a readable copy (`3ff9ab504ef2c9f2` at frame 51, `e1bfe1504e0dd344` at frame 59),
now pass; `3962e7a36baf19cf`, named with the row, fails at frame 71 by a dropped hold that the
build with the old rule shows too.

C8, FG turned off while the display held an FG copy (10-25, T4), is closed (10-26): with the
viewport's SR depth on another queue (C1), FG Off dropped the FG copy as a changed source
(`source_changed`, the SR snapshot pending), so the Presents until that SR copy was readable were
mono although the display held a copy younger than the source age; 88b45edf's hold
(`frame_generation_holds`) kept an FG copy over a pending SR copy only while FG was on. In
Assassin's Creed Shadows each FG Off would lose depth until SR is readable (110-235 ms). The owner
chose holding: across FG Off the FG copy is held within the source age, as any source's missing
frame is. Two rules make it so. FG Off retires the FG source, which released the queue's API
association at once, so a color-only Present after it dropped the copy (`source_not_associated`);
the queue now stays the API's while the display holds an FG copy younger than the source age and FG
is not revoked (`depth_capture::frame_generation_retained`; since 11-01 also any Streamline copy of
the viewport whose FG role FG Off retired, as the silent scope's SR copy the display showed before
the Off), and only then may it hand over to Generic. And the viewport's ordinary source that follows an FG copy (the same viewport's SR/RR
source of the copy's epoch, once FG is off or its scope silent) is no changed source until its first
readable frame: `decide_display` holds the FG copy meanwhile (`FG_successor_pending`, or
`retained_after_failed_copy` after a failed copy of that source; the display lineage,
`sunshine_game3d::depth_output::detail::lineage_successor`, since 10-27 one rule for both directions), and that source's storage and encoding, which
compare frames of one source, do not end the hold. A readable frame of any source replaces the copy,
and another viewport's, epoch's or provider's source still drops it. A copy of the lineage published
before the held copy never replaces it (`retained_newer_copy`, owner ruling 10-30 Q3, since 10-31;
the regression timeline `fg-off-sr-successor-older-than-held`). A silent scope selects as
without FG, so FG turned on again within the hold keeps the copy until the scope supplies, while
`frame_generation_holds` alone keeps a copy made since FG On over a readable SR copy. The provider
fixture's `fg-off` script now holds the finished copy at a color-only Present after FG Off and is
mono once the seed's source age passed, and `mode-off-on` holds it through FG Off and On and revives
nothing past that age (both required the copy dropped at FG Off, as the row's decision noted). The
row, its limitation, its tagging, its witness and the dropped-hold exception (`drops_hold`, C8's
alone since C6 closed) are removed. The witness became the regression timeline
`C8-fg-off-sr-other-queue`, extended to FG on again within the hold, and `C8-fg-off-color-only`
puts frames that supply nothing between FG Off and the SR copies. With the fix reverted the fixed
set (then 35 timelines) fails at 5, each a gap at FG Off (`source_changed`) within the source age of
the FG copy: the regression at frame 21 and the four seeds the strict run failed (shrinking to
`fg=on,sr=other_queue; tag=present_bare,sr=other_queue; fg=off,tag=present_bare,sr=other_queue`).
With the successor rule alone, soak seeds `357bb706de968043`, `ecae326826f15f93` and
`cc3476634cec651f` (C8's tagging had excused them) failed: color-only Presents after FG Off dropped
the copy and Generic's decoy view took the queue, so the SR copy on another queue that followed
within the copy's source age found nothing to hold; `C8-fg-off-color-only` then fails at frame 32
(it needs Generic ready before the SR copies, so a much faster run may not reach that loss). Soaks
over seeds 24 to 311 also no longer fail where FG Off dropped a copy that C5's frames would have held
(`8796b81ac6f85eb1`, `df5b8bef81f93ab5`, `9b04fb316a7df676`, `b71fd435cfcf4171`: `source_handoff`
at FG Off). The seam characterization pins the successor rule (twelve rows), the display cache
test `frame_generation_retained`, and the capture owner's `fg_off_retained_lineage_regression` (run
by the Streamline probe test) its retired-role case. The fixed set's seed `30618337c4062c47` meets the unrowed pattern
C6's note names (frame 56 or 57) whenever its frames 36 to 54 take less than the source age: the FG
copy that `frame_generation_holds` keeps over the viewport's readable SR copies then expires only as
DLSS-G's compute copy supersedes them. That depends on the run's pace alone (both builds take the same
decisions there); it failed 4 of 29 runs during this fix, each when the machine ran fast, and none of
12 runs of either build once those frames took 297 ms. Since the round 3 review (10-27) the timelines
model that hold: while a silent scope's display holds its own FG copy made since FG On, younger than
the source age, the viewport's SR inputs are the scope's (`supply::owned`), as `frame_generation_holds`
keeps them off-screen, so they leave no readable copy for later Presents, and the loss when
DLSS-G's compute copy supersedes them is C1's (that copy was readable only frames later; since
Step 4 it is readable at the next Present ordered after it). Whether `frame_generation_holds` should keep an FG
copy over a readable SR copy at all (it spares the flat moment at a switch, which since 12-26 is left
only where a copy has no projection or the two differ in projection or encoding, and costs these
losses until Step 4) awaits the owner.

FG Off retires only the FG role of the viewport's display lineage (10-28; [Streamline depth
selection](reshade-sbs.md#streamline-depth-selection) owns the rule): at an Off the call
observed, the FG copies published after the copy the lineage's display last showed
(`queue_state::shown_capture`) become the viewport's ordinary source until FG On
(`slot::retired_fg_copy`, dropped by `frame_generation_restored`) and the others are invalidated
(since 10-31; until then all were, as at a failed options call still), the
queue's association ends as before (C8's hold above, Generic after it), but the lineage's owner (on
the FG role or already on the ordinary source) is floored at that shown copy (until 10-31 the FG
role's owner at its last selected copy, which a pending FG copy could be) instead of the newest
capture, it keeps its consumed frame and its presentation tuple, and an FG nomination that was the
namespace's newest passes to the viewport's ordinary source as a missing frame of the lineage,
unless another viewport's view in that epoch is active. So the SR copies recorded since the shown
FG copy, the lineage's legal successor, stand in at once; until 10-28 FG Off revoked them. An FG
owner meets such a copy only when the game's options call comes after the frame's evaluations and
before its Present (a late Off; a Present otherwise selects the SR copy as the source, ready or
not) or the SR list is executed after its Present, and an SR owner when DLSS-G's nomination is the
newest at the Off and a Present comes before the next SR evaluation. The session timelines' event
language gained both (`fg=off_late`, `sr_gpu=after_present`; see
[Session-level tests](../tools/reshade/README.md#session-level-tests)). With the rule reverted,
`fg-off-late-sr-after-fg-copy` holds the FG copy beside the readable SR copy (stale_shown at frame
28, judged by the lineage since the same change) and `fg-off-late-dlssg-head-sr-owner` releases the
queue to Generic at the Off (a gap at frame 24, then mono at frame 25), five of five runs each, and
the seam characterization's FG Off table fails 10 of its 17 rows; each part of the rule (the floor,
the passed head, the kept tuple, the consumed frame in the lineage stand-in, the handover floor
after an NGX copy took the queue) fails rows of its own when reverted alone. The first session
fixed-set run also found the head guard too strict (it tripped on an earlier viewport's stopped
view, so the SR-owner regression lost the queue to Generic inside the set while it passed alone):
only an active view keeps the old removal. Open after 10-28: in Unreal titles with NGX SR on one
viewport and Streamline FG on another (Clair Obscur: Expedition 33, Stellar Blade, Hogwarts Legacy)
the NGX copy is no member of the FG input's lineage, so FG Off and On still drop it until the other
source's first readable copy (31-234 ms per toggle in the 10-22 logs, unmeasured on today's build;
copies of one retained source resource would prove one lineage, which awaits the owner's ruling);
the placement calibration at an FG switch to another provider's depth, to depth without a projection
or to another projection (about 1 s flat per toggle in the 10-22 logs) is by design (owner 10-28,
reviewed 10-31; since 12-26 a viewport's FG and SR depth with one projection share it), listed per
switch by the readiness report; an API owner held while
every attempt is refused before its slot exists (Battlefield 6, 10-22) is queued with its log
signature.

C5, the API contract matrix's `S1-evaluate` row over frames (the runtime layer found the row on
10-23, the session timelines carried it from 10-25), is closed (10-26): an `OnlyValidNow` global or
frame tag outside FG scope is copied at its call (S1), and the same frame's SR evaluation of that
tag refuses it for its lifetime (S3, `not-valid-until-present`). That refusal began a new evaluation
of the viewport with no copy (`withdraw_invalid_attempt`), which superseded the tag call's, so each
such frame's Present was mono once the depth before aged out. The evaluate now keeps its tag call's
outcome when every depth tag it refuses is an `OnlyValidNow` tag of the frame it was set for,
refused for its lifetime ([`api_contract.h`](../tools/reshade/api_contract.h) `keeps_tag_call_copy`; the frame is the
evaluate's when it names the tag's frame or no Present came since the tag call, as the capture
judges a later use of a tag). The evaluate still records its refusal. A tag of an earlier frame and
a tag refused for anything else still withdraw. The matrix's row, the continuity row, its
limitation, its tagging and its witness are removed. The runtime family's gap seeds `now-evaluate`
and `frame-now-evaluate` keep the row's cell (through `slSetTag` and, from 2.7.30,
`slSetTagForFrame`) in every release, and `test_api_contract.cpp` pins the rule. The witness became
the regression timelines `C5-frame-tag-then-evaluate` (the witness itself) and
`C5-global-tag-then-evaluate`. With the fix reverted both fail at frame 35 (a gap,
`provider_associated`), and so do the row's four `sl27` cells and `frame-now-evaluate`. The round 3
review's soak then found the same loss where the frame's untag ends the tag between its call and the
evaluate (seed `089154be9db5f403`, frame 113): the evaluate reads no depth tag (`missing-depth`), a
source refusal that withdrew before the rule was asked. It now judges the tag call the untag ended
in the untag's place (the viewport keeps its newest tag call per depth kind for that). The regression
timelines `C5-frame-untag-then-evaluate` and `C5-global-untag-then-evaluate` fail at frame 35 on the
build before (a gap, `provider_associated`, shown 35 of 50 frames).

FG On before the scope's first FG copy is readable, the most common failure of the round 3
review's soak (10-26, seeds 400 to 599: 13 of 20 failures, none rowed), is fixed (10-27): a live FG
scope dropped every copy but its own, so a generated Present between FG On and its first readable FG
copy (inside the SR evaluation, inside the recording, or before DLSS-G's compute copy is readable)
was mono although the real Present before showed an SR copy younger than the source age
(`dropped_hold`, `FG_scope_required` with `fg=refused/no_completed_snapshot`; shrunk to
`2*defaults; sr=local; fg=on,tag=now_list,sr=local,generated=1,at=evaluate`), once per FG On
(Assassin's Creed Shadows toggled FG 27 times in its 10-25 session). The owner's C8 ruling (hold
within the source age, as for any source's missing frame) now holds in both directions: a
viewport's Streamline FG input and its ordinary SR/RR source of one epoch are one display lineage
(`decide_display`, `sunshine_game3d::depth_output::detail::lineage_successor`), whose newcomer takes the viewport at
its first readable frame while the predecessor's copy is held. That one rule replaced
`frame_generation_successor` (FG to SR) and `frame_generation_pending` (SR to FG in a silent scope
only); `frame_generation_holds` still keeps a silent scope's FG copy over a readable SR copy (its
loss with DLSS-G's compute copy, in C6's note above, awaits the owner). The regression timeline
`fg-on-holds-sr-copy` toggles FG three times so; with the live scope's old drop restored it fails
at each FG On (frames 20, 37 and 54, `dropped_hold`). The seam characterization pins the lineage
(eight rows), and the display cache test the SR-to-FG direction under a silent and a live scope.

The same soak's gaps at a frame-generation tag of lifecycle `ValidUntilEvaluate` (seeds
`bf06bc26f9b88f1c`, frame 153, and `6b3b06cd02a48739`, frame 140, which the review counted with the
FG On holds) are a different defect, fixed with them (10-27): such a tag whose list records no state
of it is refused at its call (S11c, `missing_state`), and the frame's SR evaluate of the tag, the use
its declaration names, copies it. The probe ended a `ValidUntilEvaluate` tag's lifetime at the
return of any frame-generation tag call (`finish_evaluation`, a rule from before S11c that ordinary
tag calls were already exempt from), so that evaluate read the tag unsupported (`missing-depth`) and
every such frame was mono once the depth before aged out. A tag call now ends no `ValidUntilEvaluate`
tag. The regression timelines `S11c-fg-until-evaluate-tag-then-evaluate` (through
`slSetTagForFrame`) and `S11c-fg-global-until-evaluate-tag-then-evaluate` (through `slSetTag`) fail
on the build before (gap at frame 34, and at frame 16 of the shorter form without the warm-up).

### What the tests were proven against

These tests were proven against the Assassin's Creed Shadows fixes (10-25): the test add-on built
from batch A (18e5d922, before the hotfix) and from master with each fix's production change
reverted (5148a6da reverts cleanly; the others by hand, as later commits changed their lines) fails
them, while master's passes. The timelines' first failing seed shrinks to:

- 5148a6da, AddonInit's pin: `reshade_addon_unload_runtime` at the startup device ("unmapped the
  add-on; AddonInit must pin the module"); batch A also crashed there in the pool work it held.
- 9146a468, FG owning its viewport only for the frames it supplied: continuity gaps,
  `defaults; fg=on,sr=local` (mono, `FG_scope_required`).
- 88b45edf, FG's copy held over SR: continuity gaps,
  `fg=on,tag=present_bare; tag=present_bare,untag=after_frame,sr=other_queue` (`source_changed`).
- 64d6d06c, an evaluation's local input current through other Presents: the oracle at the SR
  input's copy (`source_lifetime`),
  `fg=on,sr=local; sr=local,state=unprovable,generated=3,at=evaluate`.
- 46a4510e (with S22, which also copies on compute lists), DLSS-G's compute-list copies: the oracle
  at DLSS-G's input (`command_type`), `fg=on; dlssg=compute_unobserved`.
- ad66b1c8, a compute-list copy taking its viewport only once readable: continuity gaps,
  `tag=now_list; fg=on; dlssg=compute`.

The proof found three blind spots, closed in the tests: the NGX stand-in's hook pinned the add-on
before the startup device's unload, so the lifecycle passed without 5148a6da (now the discovery
gate); no timeline put a Present inside an SR evaluation's copy (now `at=evaluate`); and C1 excused
any loss of a frame tagged with it, which hid 88b45edf's and ad66b1c8's (now only once no readable
copy is younger than the source age, which also found C8). Each fix also has its regression
timeline, since a change of the event language moves which seeds meet it.

A review of these tests (10-25) mutated the add-on and found three more, closed the same way. With
`decide_display` holding nothing at a repeated frame, every generated Present was mono and one seed
of 24 failed, by chance: a generated Present carried no obligation and disarmed the judge, and a
disarmed judge gave legal sources 2 s, longer than most timelines (now the generated Presents' hold,
a source age outside warm-ups, and `repeated-frame-hold`; 23 seeds and the regression fail it,
shrinking to `defaults; fg=on; dlssg=direct,generated=2`). With an untag that never cancels its
frame's deferred copy (R7), one seed failed through a stale symptom: R7's outcome is a HOLD, which no
decision check judged, and the refusals it displaced counted as preempted (now the deferral check,
and no preemption outside the FG scope; 11 seeds and `88b45edf-stray-fg-copy` fail it, shrinking to
`fg=on,tag=present_bare,entry=global,untag=after_global`). And rows C4 to C7 excused losses within
the source age of a readable copy (now the readable-age rule of every row).
