# Game 3D investigation notes

This file holds the dated history of Game 3D: superseded behaviour ("Until <date> ..."), per-game
investigations and measurement logs that were moved out of the
[ReShade stereo input](reshade-sbs.md) specification. Nothing here is a present contract; the
specification owns the current rules, and the [setup guide](game-3d-setup.md) is the end-user
guide. Dates without a year are 2026 (month-day).

The passages are grouped by the specification heading they came from and keep its order. Each
group links to that heading, and a passage that needs it names the sentence it followed there.

Some dated history could not be separated from a present rule without rewording (a parenthesis
inside a rule's sentence, or a measurement that states the reason for a current number). That
text stays in the specification.

## Index by game

| Game | Sections with dated notes |
| --- | --- |
| Assassin's Creed Shadows | [Temporal hold](#temporal-hold), [Frame Generation depth ownership](#frame-generation-depth-ownership), [Holding depth across Presents](#holding-depth-across-presents), [In-progress nominations and pool retention](#in-progress-nominations-and-pool-retention) |
| Clair Obscur: Expedition 33 | [Timing, present-gap and VRAM log lines](#timing-present-gap-and-vram-log-lines), [Copy-out on the producer queue](#copy-out-on-the-producer-queue), [Admission and command-list observation](#admission-and-command-list-observation) |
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

*Followed: "UI that moves in the layer can therefore show a one-frame edge or tear."*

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

### Copy-out on the producer queue

*Present contract: [Copy-out on the producer queue](reshade-sbs.md#copy-out-on-the-producer-queue).*

*Followed: "The reader is the newest acquisition's queue, not every queue that ever acquired: with FG off the render ..."*

(Until 10-27 a queue that had ever
acquired never copied out, so that toggle kept every FG-on loss.)

*Followed: "The fence value, the list's `ExecuteCommandLists` and the producer fence's `Signal` stay in one hold: values ..."*

Until 11-25 the whole copy-out ran under the lock, inside the submission hook's
section that held the long waits of E33's loads and FG changes ([Capture lock
waits](#diagnostics-switch-and-per-present-cost)).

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
