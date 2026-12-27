# Local AR-glasses presentation

Sunshine 3D can own a local presentation session for an AR-glasses monitor connected as a
Windows display. This is a local D3D11 path: it does not use RTSP, NVENC, Moonlight, or Artemis.

AR glasses are one of the local displays offered by **Settings → Local display**
(`local_display_surface = ar_glasses`, the default). A session starts only after **Start 3D** in the
web UI or tray, or Ctrl+Alt+Shift+3, and ends with **Return to 2D** or Ctrl+Alt+Shift+0. Until then
approved glasses stay an ordinary Windows display. Once started, the session follows the connection
and wear rules below until it is stopped; the request is not kept across a Sunshine 3D restart.

[Local shutter monitors](sbs-local-monitor.md) reuse this display lifecycle and converter with explicit
session activation, native per-eye source dimensions, and a frame-sequential output adapter. The
automatic AR recognition, wear detection, and AR resolution rules below remain specific to glasses.

Local RGB presentation and remote NVENC conversion both use `d3d_base_encode_device::convert`
for depth, frame attribution, reuse, scene state, and warp. Windows scheduling belongs to
`acquire_presentation_scheduling()`, and initial/live capture cadences use the same publication
method in `display_base_t`. Changes to these common behaviors belong in those owners. The output
adapters supply their own deadlines and final RGB or YUV destination; they do not maintain separate
copies of the processing pipeline.

Monitor decisions are stored by stable EDID/PnP model ID in the managed `ar_glass_devices` option.
Names specific to common AR-glasses families are approved automatically. A newly seen monitor that
cannot be identified safely remains inactive and appears in the web UI's **Local display** tab, where
the user can approve or reject it. Clicking the Windows notification for an unknown monitor opens
that tab. Both decisions persist across reconnects and connector changes.

The **Use only the virtual desktop with local AR glasses** setting is enabled by default. While a
local AR session is active, Sunshine 3D makes the private virtual source primary, disables ordinary
desktop outputs, and leaves only that source and the glasses output active. The glasses must remain
active for video scanout, so Sunshine 3D confines the shared Windows cursor to the virtual source.
Disable the setting to retain the ordinary extended desktop layout. Save the setting
and restart Sunshine 3D before starting a new local AR session.

## Mode contract

The active physical-monitor resolution selects the presentation mode:

| AR display mode | Private virtual source | Presentation |
|---|---|---|
| 1920x1080 | 1920x1080 | Normal 2D |
| 3840x1080 | 1920x1080 | Full SBS from the selected live Host 3D provider |

Other resolutions are rejected. Resolution alone never identifies a monitor as AR glasses.

A local surface is only where the picture is shown; each one has its own **3D source**, Host 3D or
Game 3D, chosen with the switch beside **Start 3D** and changeable while 3D is running. For glasses
it is saved as `local_ar_mode` (`host` or `game`; the older `sbs_reshade = enabled` still reads as
`game` when `local_ar_mode` is absent).

The default provider is Sunshine's AI renderer. With `local_ar_mode = game`, the presenter is
started in the Game 3D mode that the shutter monitor and a remote stream use (`SBS_GAME_SBS`):
it receives the game's final stereo texture, watches Game 3D setup for the display, converts an
approved 2D text game or a
[game without 3D of its own](reshade-sbs.md#a-game-without-3d-of-its-own), and retains the normal
1920x1080 virtual source. The saved switch only
chooses the source; it selects no separate route in the converter.
See [ReShade SBS setup](reshade-sbs.md) for the shader, add-on and activation contract.

## Lifecycle

Each observation validates one complete active-display snapshot. HDR state and per-target
neighbor contracts are constructed for approved targets and exact device-path lookups; ordinary
monitors still supply neighbor and clone evidence. Snapshots are rebuilt for each observation.

The Windows display topology is polled every 250 ms. A mode or connection change stops the old
presenter immediately, then must remain stable for 750 ms before Sunshine 3D applies it. A supported
1920x1080/3840x1080 transition on the same physical output keeps the existing SudoVDA desktop and
its windows attached. Sunshine 3D updates its refresh in place and reapplies the selected topology
policy before rebuilding capture, conversion, and presentation resources. In exclusive mode, a sink
resize that would leave a gap or overlap repacks the source and sink into one contiguous row; otherwise
their applied positions remain stable. Extended mode rebases its recovery journal and re-isolates its
source/sink row. Position, neighboring-monitor, and HDR-state changes likewise reuse the virtual source
whenever the physical PnP target, GPU adapter, and supported mode remain compatible. If virtual HDR
cannot activate for an HDR sink, Sunshine 3D retains the same color-managed SDR fallback used at startup.
Moving the glasses to another GPU/adapter also forces a complete rebuild: the adapter LUID is part
of both the detected target contract and the presenter's expected output identity.

If RayNeo's USB sensor remains available while its DisplayPort output briefly disappears, the
controller preserves the source for up to five seconds across that hardware mode-switch gap.
USB removal invalidates this evidence and restores the desktop immediately. Displays without
usable USB evidence use authoritative Windows display absence as the disconnect signal. Sensor
identity is retained briefly across display gaps; failed topology queries are not disconnect evidence.

In exclusive mode, switching the glasses' hardware mode can make Windows restore a remembered
extended layout, including the ordinary physical monitor as primary. Sunshine 3D reconciles the
recorded display identities, makes the same virtual source primary again, disables ordinary outputs,
and refreshes cursor confinement without recreating the virtual desktop. GDI display names are
resolved again after promotion before any source mode changes.

### Session states

The topology controller thread owns one session at a time and keeps it in one of four phases:

- **none**: there is no session.
- **active**: a presenter was started for the applied display generation. It may have stopped on
  its own since, which the controller reads from the session.
- **paused**: the controller stopped the presenter for a display transition. The virtual desktop
  stays attached, and the next stable display generation restarts presentation in place.
- **retained**: presentation is no longer requested (a stop request or off-head) or the glasses'
  display has gone. The desktop is restored, or its restoration is retried every 2 s, and the
  source is kept until `session_resume_grace` ends. A retained session resumes only after its
  restoration has completed.

A new session starts active. Pauses and in-place restarts move it between active and paused; an
inactive active or paused session becomes retained; resume returns it to active; teardown, grace
expiry, a replacement display, a lost virtual desktop, or a remote launch return it to none. Each
start, in-place restart, and resume begins a new presenter generation. Sustained scanout (60 frames
presented in one presenter attempt) of the current generation resets the failure backoff once.
That also holds while the generation is paused and not yet due to restart, because pausing keeps
its frame count.

State with other owners stays outside these phases: the presenter thread's running and failure
flags, the start and stop requests from the web UI, tray, and shortcuts, local display ownership
shared with remote launches, the request edges from wear and connection observations, the retry
schedule, and the deferral while a remote session owns the display.

### Color settling

One rule settles every Advanced Color change in a local session, on the private source and when
HDR is enabled on the physical glasses. Sunshine 3D looks at the display at once and then every 50 ms.
A look that cannot read the display, or that sees the wrong mode or color, restarts the count;
three looks at least 200 ms apart that show the requested color at the required mode settle it.
A display at the required mode in the wrong, known color is asked for the color at most three
times, at least a second apart. Windows' report decides: an accepted request proves nothing until
it is seen, and a refused one does not stop a display that shows the color anyway. A change ends as:

- **settled**;
- **rejected**, when Windows refused all three requests;
- **timed out**, when the color was not seen within its budget: 5 s for SDR (10 s for the first SDR
  settle of a source that was just created, whose mode Windows publishes late) and 15 s for HDR on
  the private source, 10 s for HDR on the physical glasses;
- **disconnected**, when the glasses leave the desktop, or, while their own HDR is enabled, change
  mode, which is a new display generation for the topology controller.

Settled, rejected, and timed-out changes are logged with the time taken and the requests made. The
private source's required mode is its 1920x1080 raster; its refresh keeps the cadence verified
before. A new source first settles in SDR, because Windows often ignores an HDR request right after
an indirect display is created; this is the delayed off-then-on workaround that remote
virtual-display sessions also use. It then settles in the glasses' color. A source that does not
reach HDR settles back in SDR and presents color-managed SDR. A source that cannot reach SDR stops a
new session, or keeps the existing desktop for a retry after a mode change. HDR that the physical
glasses reject or never show continues in SDR, as described below. A disconnect stops the set-up.
The [shutter monitor](sbs-local-monitor.md) uses the same rule for its source with its own
differences, described there.

### RayNeo Air 4 Pro wear state

Wear detection is intentionally model-specific. Sunshine 3D enables it only when the selected
physical display is exactly `DISPLAY:TCL03D4` and the matching RayNeo Taurus HID device
(`VID_1BBB&PID_AF50`, vendor usage page `0xFF00`, usage `0x0001`) authenticates as board `0x3A`
(RayNeo Air 4 Pro). Other approved displays use their connection as the session signal: the
connected Windows display starts local presentation after the ordinary topology debounce, and
disconnecting it exits the local virtual desktop. A recognized RayNeo display first gets a
three-second sensor discovery grace period, so a late USB interface does not immediately activate
the virtual desktop. If no worn or off-head state has been confirmed by then, the host uses the
same connection behavior while sensor discovery continues. This also covers other RayNeo boards,
a missing HID interface, or an ambiguous match.

After board authentication, the host accepts only the exact 65-byte Windows HID sensor report
shape (`00 99 65`). The little-endian float at vendor-payload byte offset 44 is the wear proximity
observation. Repeated live worn/off-head A/B captures on the
authenticated Air 4 Pro established its polarity: finite values in the validated range at or above
`15000` propose **worn**, and finite nonnegative values at or below `10000` propose **off-head**.
The lower worn boundary includes the `22835`-to-`23188` band observed during a sustained live 3D
wear test, while retaining substantial separation from the observed `1545`-to-`3046` off-head band.
Intermediate, non-finite, or out-of-range proximity proposes **unknown**. The device tick is decoded
for diagnostics but is not used as the Windows transport-freshness gate; host receipt time of the
complete report supplies that authority. The observed `65535.0` worn saturation is hardware evidence
for this unit, not a claim that `65535` is a vendor-documented or universal RayNeo sentinel. The
hardware 1920x1080 2D / 3840x1080 3D mode does not change this wear signal.

A worn, off-head, or unknown proposal must remain continuous for at least 150 ms before it changes
the effective state. Each correctly framed report refreshes transport liveness, regardless of its
device tick. Ten seconds without any valid report also makes the state **unknown**; an explicit HID
read failure or physical unplug remains immediate. This liveness deadline bounds a silent stream
failure without treating the Air 4 Pro's observed multi-second quiet intervals as wear-state
changes. A silent subscription is closed and re-authenticated with bounded `1/2/5/10/30`-second
recovery backoff instead of repeatedly canceling and reissuing reads on the same possibly stale
handle. A healthy connection sends its board query and sensor-start command once, then keeps one
outstanding read and only consumes pushed HID reports; it never polls wear status. Once either
**worn** or **off-head** has been confirmed for the selected physical display, that last confirmed
state controls its session until another confirmed state arrives. Unknown samples, stale reports,
and temporary sensor unavailability leave that decision unchanged. A confirmed display disconnect
or a different selected device-instance path clears the decision; an ordinary 2D/3D mode change
on the same physical display does not.

HID-interface arrival/removal and Windows suspend/resume callbacks interrupt every outstanding
command or read. Suspend/removal immediately closes the old handle; resume/arrival performs a fresh
exact-identity discovery, board authentication, and sensor subscription after a short device-settle
window. When the HID is absent, Windows interface notifications replace the old one-second SetupAPI
scan; a 30-second SetupAPI enumeration is retained only as a missed-notification safety net. If
notification registration itself fails, the one-second compatibility fallback remains. SetupAPI
enumeration is not a hardware/status query. Sunshine 3D cannot synthesize sensor data or reset the
USB bus when Windows restores only DisplayPort video and never enumerates `VID_1BBB&PID_AF50`; it
keeps the last confirmed wear decision, or the initial connection fallback if no state has ever
been confirmed, and recovers automatically if that interface later appears.

Confirmed off-head state stops and joins the local presenter, including capture and Host SBS 3D
conversion, restores the physical-display topology, releases cursor confinement, detaches the
private SudoVDA source from the desktop, and releases the live GPU-ownership lease. The source device
and session remain available during the same `session_resume_grace` used by remote streaming.
Confirmed worn state reactivates that retained source and reapplies the display policy, or starts a
new source after grace expiry, once display/GPU ownership is available. The controller keeps the
sensor monitor alive across off-head suspension and remote handoff, so putting
the glasses on can start the next session without unplugging them. The sensor gate adds no Host
SBS inference, reuse, geometry, or temporal rule.

While worn, supported 2D/3D mode changes still retain the existing virtual desktop as described
above. While off-head, mode changes do not create a virtual desktop. A true Windows display unplug
always exits the session regardless of the last wear state. Remote virtual-display ownership
retains priority over local presentation; a worn signal cannot interrupt an active or connecting
remote session.

Only one presentation path owns an interactive virtual desktop at a time. A connecting or active
remote virtual-display stream takes priority without being terminated: Sunshine 3D synchronously stops
local AR before the remote display is created. Sunshine 3D admits only one remote stream. When it
disconnects, Sunshine 3D restores the desktop and retains its app and virtual-display device for
`session_resume_grace`. A new local wear/connection request can end that retained remote session
immediately; glasses continuously worn through the remote session wait for its grace to expire.
Local AR waits for the retired remote SudoVDA identity to leave Windows topology before creating
its own source. A fresh remote launch likewise ends any retained local session first. Both adapters
use `session_resume_lifecycle.h` for retention deadlines and the shared primary-display manager for
pause/reactivation. The [shared display lifecycle](virtual-desktop.md#display-restoration) defines
resume, replacement, expiry, and headless recovery behavior.
Both adapters keep their virtual device in the same move-only `VDISPLAY::session_t` owner. It owns
creation, exact identity and current binding, retained pause/resume state, and retirement proof. Local
AR keeps glasses layout, source refresh/HDR, and presenter resources in its adapter. Disconnect
waits for capture and the window input thread to stop, then restores the desktop before joining
potentially slow graphics-resource and scheduling cleanup. That join still completes before resume
or replacement. Final teardown joins the presenter before moving that same display owner into the
local retirement slot; row cleanup
survives the session as a value-owned callback and is not replayed after a successful restoration.
Both handoff directions retain ownership until the retired SudoVDA adapter/target identity has
disappeared from Windows topology; driver acknowledgement alone is not treated as completed removal.
The remote ownership reservation uses the configured `ping_timeout` connection window (with a
small scheduling grace), including values longer than one minute; it is not governed by a separate
fixed lease.

When connection or wear state permits a new local session, Sunshine 3D:

1. Captures a complete topology snapshot and durably records the display state before attaching
   SudoVDA. In extended-desktop mode it also computes the deterministic source/sink row, records the
   exact expected physical rectangle, and stops if the desktop changed concurrently.
2. Binds SudoVDA to the physical glasses' GPU and creates a private 1920x1080 display at the
   glasses refresh rate. Sunshine 3D retains the driver-returned adapter/target identity, so Windows GDI
   renumbering cannot redirect presentation to a remote client's same-resolution virtual display.
3. With virtual-display-only mode enabled, makes the private source primary, disables ordinary
   desktop outputs, preserves the glasses output, and confines the shared cursor to the virtual
   source. With the option disabled, it builds one deterministic row after the rightmost interactive
   monitor: interactive desktop, private virtual source, then the physical glasses. The source and
   sink share a full vertical edge; no absolute coordinates, empty gap, or one-pixel corner contact
   are used. The presenter window retains its event-driven edge clamp as a fallback, and physical-sink
   input is never reinjected synthetically. If Windows cannot verify the selected topology, local
   presentation fails closed.
4. After the selected topology is durably committed, enables HDR on the glasses when they support
   it and matches the private source to their active color mode, both by the
   [color settling](#color-settling) rule, followed by another verified topology pass.
5. Captures the virtual display on the configured GPU.
6. Re-queries the selected monitor's exact device-instance path after topology changes, matches its actual
   `IDXGIOutput`, and uses the coordinates Windows applied rather than the requested position.
7. Presents a non-activating, borderless, topmost swapchain restricted to that physical output.
8. Uses passthrough in 1920x1080 or the production matched-frame depth and warp in 3840x1080.

Confirmed off-head and disconnect stop capture and restore displays while retaining the source for
resume. Grace expiry, an unsupported resolution, a graphics-adapter change, or Sunshine 3D shutdown
stops capture before removing the private virtual display. A supported 2D/SBS resolution change and
ordinary swapchain/capture reinitialization retain it. Unexpected presenter failures retry
after a delay; repeated setup failures use bounded exponential backoff while the same stable glasses
mode remains active.

On confirmed off-head, clean shutdown, disconnect, or an incompatible transition, Sunshine 3D restores
the physical desktop. The glasses output must remain active during presentation because disabling its
display path would also stop DP scanout.

Exclusive mode records the original complete display topology before attaching the virtual source.
On teardown it first restores connected ordinary monitors to their saved positions, modes, and color
states. The selected glasses return to their saved position while retaining their current presentation
mode and color state. If changed glasses dimensions would make that saved position overlap another
display or leave a gap in the restored row, Sunshine 3D packs the glasses contiguously beside the
restored displays instead. Sunshine 3D verifies that restore before removing SudoVDA, so removal-time
Windows normalization cannot strand the ordinary monitors. If the glasses have disconnected, Sunshine
3D skips that absent path, verifies the remaining ordinary-display restore, and clears the completed
recovery record; a later glasses reconnect starts from a fresh baseline.

An absent ordinary monitor likewise does not block completion once the available desktop has been
verified. Explicit user changes to active physical displays become the recovery baseline, and
available outputs that Sunshine disabled return beside them. Failed queries, applies, color checks,
or journal updates retain recovery ownership. This is the same recovery policy used by streaming.

The exclusive layout has one owner and uses Windows' native temporary
[`SetDisplayConfig`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setdisplayconfig)
operation to activate the exact source/sink paths. The recovery journal records the pre-session
layout because Windows' generic database restore chooses the last saved layout for the monitors
currently connected, which may differ after a hardware mode change. Removing the glasses from
the desktop while continuing scanout would instead require a
[specialized-display compositor](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/specialized-monitors-compositor)
and a different presentation path. The desktop-swapchain implementation therefore keeps the glasses
active and confines the cursor to the virtual source.

Extended mode atomically updates a small recovery journal beside the active `sunshine.conf` before
attaching a virtual source or moving the physical output. The journal keeps one entry per exact PnP
target. A pending transaction owns only its exact requested rectangle; confirmed prior Sunshine 3D
rectangles remain owned independently. Any other position is preserved as a user/Windows change rather
than being guessed to belong to Sunshine 3D. Immediately before applying a complete `SetDisplayConfig`
snapshot Sunshine 3D re-queries every active path and aborts if anything changed after validation.

On extended-mode teardown, Sunshine 3D classifies the physical rectangle before removing SudoVDA,
then restores that decision after the virtual output has fully retired. If SudoVDA attachment produces
a rectangle other than the pre-journaled expected one, Sunshine 3D cannot prove ownership; it preserves
the unexpected position and aborts the session. If Sunshine 3D, the GPU driver, or Windows exits without
normal teardown, the next launch restores connected targets only from exact pending or confirmed
evidence. A disconnected target's entry remains pending until it reconnects, but it does not block
presentation on another approved pair of glasses. Starting a session waits only for recovery of that
same PnP target. The former single-target journal format is migrated atomically without discarding its
pending recovery.

If Sunshine 3D enables HDR on the physical glasses, it leaves that per-display Windows preference in
place. Reverting it during an internal 2D/SBS session rebuild would trigger another topology change
and can make the display oscillate between modes. A policy restriction is logged and stays SDR.
Displays that advertise HDR but do not actually enter HDR (for example, until an on-device HDR10
setting is enabled) also continue in SDR, after the 10 s budget, instead of entering a
create/remove retry loop.

While a captured source has pending pipeline construction, depth completion, conversion, or a busy final presentation,
the local owner limits capture/pacing waits to 5 ms and yields the capture-device lock for 1 ms
after a timeout. It then retries the retained work even if the desktop never changes again.
An early successful capture starts a fresh capture pacing group instead of advancing a full nominal
frame interval, so cursor updates cannot accumulate a long sleep when pending work clears. Once the
work is presented, ordinary idle capture resumes. Remote capture keeps its existing idle timeout.
Global model preparation uses that idle boundary too: a ready or failed outcome is observed on the
next capture timeout (up to 200 ms plus the 10 ms idle yield), so a static desktop can initialize
3D or retire its loading status without new pixels. Waiting for global preparation and retaining
an already-completed opaque depth transaction do not themselves enable the 5 ms retry loop.

Local presentation and remote streaming share ownership of Windows' fine timer resolution, DWM
multimedia scheduling, and elevated process priority. These settings stay active until the last
owner releases them; a remote disconnect cannot remove them from an active local presenter. The
combined local capture/conversion thread uses the same priority as remote conversion and keeps its
scheduling ownership through capture reinitialization. Remote WLAN and input setup remains tied to
remote sessions.

Local capture follows the physical output's requested refresh in exact millihertz, including rates
slightly above a whole number. It does not apply the remote client's whole-FPS fallback or round-trip
the rate through the network's hundredths-of-a-frame representation. A successful capture-backend
fallback also survives supported 2D/SBS mode switches and presenter restarts for the retained virtual
source, so those transitions do not retry a backend already rejected in that session. Restarts
explained by display-mode changes do not count toward that switch; see
[Display mode changes](virtual-desktop.md#display-mode-changes).
Source mode changes use active Windows display-configuration readback and bounded in-place retries.
Source repair accepts a positive measured rate within 0.02% of the requested rate before setting a
mode or after a setting takes effect. This avoids repeated mode changes for small clock differences
such as 120 versus 120.013 Hz; 59.94/60 and 119.88/120 Hz still request a real change. Capture and
diagnostics retain the actual CCD cadence, without rounding it to the requested value.
If the requested refresh remains unsupported, a verified usable source stays attached at its actual
rate, which is logged alongside the glasses rate. This preserves the desktop without concealing a
source that runs more slowly than the output.

In 3D the local presenter starts one refresh-interval render budget when DXGI's frame-latency handle
admits a new draw, then supplies that deadline to the shared bounded same-frame completion policy
documented in [Host SBS](host-sbs.md#frame-attribution-and-failure-behavior). The deadline bounds
the admitted work rather than predicting vblank. This avoids giving a new frame only the remaining
fraction of an unrelated software-clock interval. The poll still returns immediately when depth is
ready and obeys the shared cap and downstream reserve. DXGI's single-frame latency gate remains
the drawing gate, and 2D retains its direct presentation path. A busy Present retains both its
acquired DXGI slot and its original deadline; retries neither acquire another slot nor renew the
depth budget. Already-converted pixels are retried directly, with late
pipeline notifications left armed for the next conversion. A newer source may replace those pixels
without extending the active deadline. These are scheduling bounds, not a GPU completion-time guarantee.

With diagnostics enabled, presenter statistics distinguish latency-gate retries from busy Present
calls. The shared SBS cadence statistics report matched-frame age and same-frame completion outcomes;
presenter output FPS alone does not measure cursor-to-display latency.

The local path avoids an RGB-to-YUV encode/decode round trip. SDR uses a BGRA8 Rec.709 swapchain.
When the glasses are in HDR and the source has settled in HDR, Sunshine 3D captures linear FP16 scRGB and presents it through
an FP16 scRGB swapchain; DWM performs the final device-specific HDR10/PQ conversion. Presentation
does not start while either source or target is still changing color mode.

## Audio

Local AR presentation is currently video-only. Windows continues to route sound through its default
audio endpoint; Sunshine 3D does not select the glasses' DisplayPort/HDMI audio endpoint or restore a
previous endpoint when presentation stops.
