# Virtual desktop interaction

Sunshine 3D's virtual desktop is an additional monitor in the active Windows desktop. It shares
the signed-in user's applications, keyboard focus, and cursor with the physical monitors. It is
not a separate Windows login or an isolated Windows session.

## Opening applications normally

When **Use virtual display only while streaming** is disabled in Moonlight 3D, Sunshine 3D
temporarily makes the virtual monitor the Windows primary display. Use Windows Start, Search, the
taskbar, desktop shortcuts, Explorer, or Run normally. Both the mouse/keyboard connected directly
to the PC and client input use the same Windows launch behavior. There is no custom launcher or
background window-routing helper.

Applications that default to the primary monitor now open on the virtual display. This changes
the default for the whole Windows desktop: a launch initiated from a physical monitor may also
open there. It is not a per-launch or per-client placement rule. Sunshine 3D supports one active
remote session per host.

In this default mode, physical displays remain enabled. The host preserves their relative
arrangement and does not deliberately move existing application windows. Changing the primary
display changes the desktop coordinate origin, however, and Windows or individual applications may react to the topology
change. Existing windows are not guaranteed to remain visually unchanged.

Primary-monitor placement is a default, not a guarantee for every application:

- Applications can restore a saved monitor or use explicit window coordinates.
- A launch that reuses an existing application window can leave that window on its current
  monitor. Sunshine does not move it automatically.
- Games with a built-in monitor selector may continue to use their selected display.
- Owned dialogs and other application windows may follow their parent window.

## Using only the virtual display

For applications that keep opening on a physical monitor, enable **Use virtual display only while
streaming** in Moonlight 3D's **Global Settings → Streaming defaults**. Supporting clients enable
it by default.
The client sends its current choice for every launch and resume. The session owner, or another
client with launch permission, can apply a changed choice by reconnecting. A different view-only
client inherits the retained session's choice.

With this option on, Sunshine 3D temporarily disables ordinary physical displays during a
virtual-display stream and makes the virtual monitor primary. An approved AR-glasses output remains
active because disabling its Windows display path would stop its scanout. This affects the entire
desktop, including applications that were already open on disabled monitors: Windows or the
application may move or minimize those windows. It does not create an isolated desktop or guarantee
how an application positions its windows.

A game's display-mode change or exit can make Windows reactivate a remembered physical monitor
and move the virtual display beside it. During a virtual-only session with no preserved AR output,
the host restores the exact owned virtual display to the primary position and disables recorded
ordinary outputs again, retaining the virtual display's current resolution and refresh rate.
This recovery requires a valid display snapshot and the original virtual-display identity;
preserved physical outputs keep their stricter mode checks. Windows still controls whether an
application returns from a reactivated monitor or remains minimized. This repair applies only while
the exclusive session is active; disconnect restoration still preserves user-arranged layouts.

Remote VRAM Desktop Duplication keeps the system awake during virtual-only capture and
omits the physical display wake request, including the missing-output retry. Windows or
the monitor can still reactivate a path. DXGI can revoke duplication access before the
factory or Windows reports a topology change. Either loss of duplication or a stale
factory asks the exclusive topology worker to recheck the desktop immediately. Capture
can reopen duplication on the existing device while the worker repairs the desktop.
Access denied and device removal still require normal recovery.
Reopening requires the same exclusive session, a single active target, matching desktop
bounds, colour properties and duplication mode. The host verifies the original DXGI render
adapter separately from the Windows display adapter and target. An indirect display can
use different adapters for these roles. During a retry, a confirmed change to the source
size on the sole active target ends the wait for the old mode immediately. This check can
only trigger a rebuild. It cannot authorize capture of a different display. A successful
reopen discards the old cursor and damage history and retains the encoder. The retry loop
allows up to one second for topology changes, with at most three attempts in a burst
separated by less than five seconds. A changed mode, lost device or failed verification
falls back to normal capture reinitialization. Disconnect still restores the user's screens.

Mode changes, fullscreen drift, and their effect on capture are described in
[Display mode changes](#display-mode-changes).

Windows does not provide a general active-but-hidden state for a normal monitor: an active display
path participates in the desktop. A black overlay or a powered-off panel would still leave that
desktop region available to windows and the cursor. Sunshine therefore disables ordinary paths and
keeps only approved AR outputs active when their glasses require a live scanout.

Sunshine restores the previous displays on disconnect, including during the reconnect grace period.
Disconnect wakes the cleanup thread immediately; restoration starts after capture, encoding, and
input have stopped. After the first successful restore, the host makes a one-time Windows display
wake request. This does not keep the monitors awake throughout reconnect grace. The restoration log
verifies Windows display paths, modes, and color settings; it cannot confirm when a physical panel
finishes waking or acquiring its signal.
Applications may move again when physical displays return, and their exact positions or minimized
states are not guaranteed to return. Streams using a physical desktop are unaffected.

When the virtual display is the only active output, Windows has no other desktop region for the
cursor to enter and Sunshine does not call `ClipCursor`. If an approved AR-glasses output must stay
active, Sunshine applies a Windows cursor boundary around the virtual display. It affects both the
mouse connected to the PC and client input, keeping normal pointer movement off the AR display.
Sunshine acquires and releases the boundary as approved AR outputs connect and disconnect while
keeping display reconciliation active for the whole exclusive session.

Windows has one shared cursor and no exclusive owner for its `ClipCursor` boundary. The host repairs
an active boundary after virtual-display resizing, display hotplug, and foreground-window changes
and checks it periodically. An application that continuously replaces the shared boundary can
briefly win until the next repair. The host releases its ownership before restoring the desktop on
disconnect or teardown.

## Display mode changes

Live display-mode changes are edge-triggered by the client's requested mode. A live mode request
carries the client's stream size and a refresh rate in 0.01 Hz steps. The host scales that size by
the client's render scale exactly as launch and resume do, and compares refresh rates at the
request's 0.01 Hz precision. The request changes the virtual display only when its scaled
resolution or its refresh rate differs from the session's current requested mode; the change then
runs through the verified mode transaction. A request that repeats the current requested mode, such
as a client reconfirming its presentation after an encoder rebuild, is acknowledged as applied once
the encoder rebuilds. The exact owned display binding is re-resolved and republished when Windows
renamed it, but the host does not query, verify, or restore the display mode. If a game in
exclusive fullscreen changed the display from the requested 90 Hz to 72 Hz, a repeated 90 Hz
request therefore leaves 72 Hz in place: reapplying 90 Hz would push the game out of exclusive
fullscreen, and its re-entry would change the mode again. The display keeps the game's mode until
the client requests a different mode or reconnects. The host also does not enforce an earlier
refresh rate without a client mode change; topology repair therefore cannot fight an explicit new
mode change.

Windows can revoke capture while a live mode change is still being verified. After the old
display is released and topology repair finishes, the capture worker reads the latest published
stream geometry, cadence and bitrate immediately before opening the display again. A fallback
after display enumeration takes a fresh snapshot too. The mode lock is released before calling
the driver. A request can also finish while the driver is opening. The worker checks again
and applies a changed cadence before publishing that display for its first capture. This
does not change Windows geometry. Subsequent live changes update pacing on the running display.

A repeated request relies on the display having received the requested mode. When a live change
fails and the host cannot prove that its rollback restored the previous mode, HDR state, and
topology, it asks the client to reconnect. It answers every later live request, repeated or
changed, the same way until a resume or a new launch proves the display again.

A new session creates the display at its requested mode. A resume is also a new start: it compares
the current Windows mode as well as the remembered requested mode and applies the requested mode
(see [Display restoration](#display-restoration)), so a reconnect restores 90 Hz. Physical monitors
and local AR hardware remain under their existing owners.

The host applies every remote virtual-display mode temporarily. It never asks Windows to save the
active display configuration (`SDC_SAVE_TO_DATABASE`), because a saved configuration contains the
whole topology; during a virtual-display-only session that topology has the physical displays
disabled.

On 2026-10-02 a game entering exclusive fullscreen with an unspecified refresh rate moved a 90 Hz
session display to 72 Hz. Microsoft documents only that DXGI resolves an unspecified rate toward the
output's desktop values. The working hypothesis is that Windows used a mode an earlier session had
saved instead of the temporary session mode. The host therefore saves the verified resolution and
whole-Hz refresh of that one virtual monitor as its default mode, using a `ChangeDisplaySettingsEx`
registry update with `CDS_NORESET`: nothing is applied, and the record holds no position, primary
state, or color depth. Windows does not document whether that update also records the active
topology in its configuration database. The host therefore saves only before it promotes the
display, after creation and after a mode-changing resume, and only while the desktop is still the
user's own topology: the original primary is at the desktop origin and every active output is one
in the [restoration](#display-restoration) record. Windows can switch a recorded output off by
itself, because it applies its own remembered layout for the monitor set when the display is added
or reactivated; that layout is the one Windows already holds, so it does not block the save. When
Windows has already restored a remembered session topology, with the virtual display primary or
alone, or an unrecorded output is active, the host logs and skips the save. It does not repeat a
save of the same mode.
Live changes run on the promoted display, so their modes stay temporary. A failed save is logged
and leaves the temporary mode in place.

Only a resume restores drift. Its log line reports the drifted rate, which an application or Windows
may have chosen, and whether the session mode is the saved default. A drift with
`saved as default: yes` shows which store Windows reads only when the application is known to have
requested an unspecified rate, for example from its ReShade or DXGI log. Both the effect and the
scope of the save still need live validation: on a test machine, export
`HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\Configuration` from an elevated shell before
and after a session, and confirm that no entry with physical displays inactive or the virtual
display primary was added.

After a display-mode change invalidates capture, the capture worker releases the old device and
uses the same serialized topology repair before probing replacement outputs. Active repair retries
use the existing 1.5-second/31-attempt limit and observe stream cancellation and owner-generation
changes. An exhausted repair
returns to ordinary capture recovery; it does not introduce an indefinite display wait. Windows
mode switches and encoder teardown can still interrupt presentation, so this is not a seamless
fullscreen-exit guarantee.

Desktop Duplication restarts on every display-mode change. Capture switches to
Windows.Graphics.Capture for the rest of a capture session only after two consecutive Desktop
Duplication attempts fail before a stable tenure (2 s with frames, or 120 frames) and no display-mode
change explains either failure. A Windows display-change notification, a host-applied
virtual-display mode change, or a host HDR, WCG, or Advanced Color request observed while an
attempt's display is open explains that attempt's failure. Windows can deliver the notification
after Desktop Duplication has reported the loss, so a change observed before the following attempt
ends also explains the earlier failure. A stable tenure clears the evidence, and choosing another
display starts a new capture session. Remote streaming and local AR apply the same
rule; local AR keeps it for its retained virtual source. Windows.Graphics.Capture supplies no cursor
metadata, so a switch removes the separately composited Game 3D cursor (see
[Game 3D](reshade-sbs.md)).

For ordinary desktop delivery, Desktop Duplication copies the acquired bitmap directly into the
shared capture image and blends the visible cursor there. Pointer-only acquisitions supply the
same desktop bitmap. Cursor movement and removal can therefore publish fresh pixels while
retaining the content timestamp and damage identity. Hidden pointer updates on an already
cursor-free desktop leave the published image alone. A paced capture takes one image for each
frame interval and wakes two milliseconds before a picture is due. A pointer update that is
already waiting at that wake does not take the interval from the picture: the capture keeps
looking until one millisecond after the picture's moment and hands on the picture when it comes,
with the pointer where it is by then, and the pointer-only image otherwise. Where captures run at
the display's own refresh rate, a picture that was already waiting at the wake (presented more
than a millisecond before it was expected, as after a pacing group that a pointer-only capture
started) restarts the pacing from its own present time. With diagnostics the capture thread logs
`Capture pacing:` every 20 seconds in which either happened. [Desktop Duplication acquisition](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutputduplication-acquirenextframe)

## Display restoration

The host records the original display setup before changing it. Remote disconnect, local glasses
off-head, and glasses USB disconnect share the same lifecycle: stop presentation, restore the
previous monitor setup, and detach the virtual source from the Windows desktop. The session and
virtual-display device remain available for `session_resume_grace` (60 seconds by default), but the
inactive source no longer participates in the active display topology. This does not verify that
Windows or applications moved or restored their windows; remembered placement and minimized states
can persist. If there is no usable physical output, the host keeps the virtual source active rather
than leaving Windows without a display.

During remote reconnect grace, the existing one-second session check revalidates the paused
topology. If Windows reactivates the retained virtual target, the shared pause transaction detaches
that exact target again while preserving the current physical layout, modes, and color settings.
The pause bookmark also remembers the last successfully restored physical desktop. If a monitor
temporarily disappears during wake and returns as an available but inactive output, a later check
can reactivate it with that saved layout, mode, and color state before detaching the virtual target.
Verified changes to the physical desktop become the new recovery baseline; a monitor already
absent when the initial restoration completed is not added back by this retry.
The saved virtual mode and cursor bookmark remain unchanged. This does not extend grace, repeat
the wake request on successful checks, move application windows, or run while a reconnect or new
launch owns the session. While no physical output is available, the sole usable virtual output
remains active and the client can still reconnect. The virtual device is retained throughout grace.

When remote pause changes the topology to restore physical outputs, the apply requests
`SDC_NO_OPTIMIZATION` so Windows passes the mode change through to the graphics driver for each
active output. This also applies to repairs after the retained virtual target reappears. It keeps
the recorded physical modes and color contract and does not remove the virtual device. Healthy
grace checks do not repeatedly force a mode change. This is a recovery measure for a physical
screen that remains black despite matching Windows state; it cannot verify visible panel output.

With runtime diagnostics enabled, restoration logs the observed/requested output identities, modes,
positions, color states, and time spent applying topology and restoring/verifying color. A repeated
detach explicitly reports that the retained target became active again. Display-change and session
display-power notifications provide additional timing without querying or mutating displays from
the Windows callback. Successful topology verification and a Windows power-on notification do not
prove when a physical monitor finishes waking or establishes its video signal.

Resuming within that window reactivates the exact retained device and reapplies the selected mode,
primary display, and exclusive-display policy before capture resumes. The requested resolution,
refresh rate, and HDR mode may differ from the retained virtual display's previous mode; those
changes do not invalidate its recorded display ownership. Resume compares the current Windows
mode as well as the saved request, so a fullscreen game cannot leave a changed resolution in place
merely because the reconnect requests the same settings. Physical-display identities, positions,
and modes remain checked before promotion. A remote `/resume` must match
the retained application and host-session token; wearing or reconnecting the same local glasses
resumes their retained session. Expiry retires the device and ends the retained session.

Before pausing, the host remembers the cursor's position if it is on the virtual display. After a
successful resume finishes applying the display layout, it restores that position relative to the
virtual display, clamping it to the new bounds if the resolution shrank. This is a one-time,
best-effort operation shared by local glasses and remote streaming; it does not move the physical
desktop cursor during the grace period or block a resume if Windows rejects the cursor update.

An authorized fresh `/launch`, or a new local glasses connection during remote grace, ends the old
session before starting the new one. An active stream or pending remote handshake cannot be replaced
this way. Glasses that remain worn throughout a remote session wait for its grace to expire unless
a new wear or connection event occurs. Both paths share the grace deadline rules and Windows display
pause/reactivation implementation; their network and hardware event adapters remain separate.

Local AR, local shutter monitors, and remote streaming use the same `VDISPLAY::session_t` resource owner in
`src/platform/windows/virtual_display_session.h`. It saves the baseline before creation, records the
driver identity even if Windows delays publication, and owns binding, pause, reactivation, and
retirement. A failed resume retains its recovery snapshot until mode, HDR, and topology checks all
succeed. Deferred cleanup receives the same owner by move; it cannot reconstruct a second owner
from a stale display name or reused GUID. The primary-display manager remains the sole Windows
topology and recovery-journal owner.

[Local shutter monitors](sbs-local-monitor.md) use a distinct monitor-replacement policy in that
owner. Its version-5 recovery journal records the complete physical baseline before the virtual
source is attached. The source takes the selected monitor's original rectangle and primary or
secondary role; other physical outputs retain their layout, modes, and color. The physical sink
is parked beside the interactive desktop for scanout. Cursor isolation excludes that sink without
confining input to the source, so the other monitors remain usable. A saved desired topology is
never proof that Windows applied it; failed applies and interrupted startup recover from the
recorded physical baseline rather than adopting the virtual source's temporary Add position.

The local-monitor adapter additionally owns explicit application-window handoff, unlike the
remote/glasses placement behavior described above. It records the selected monitor's windows,
including minimized placements, before changing topology, and moves them to the corresponding
source coordinates. While active it redirects newly opened application windows that target the
parked sink. Before pause or retirement it snapshots those source/sink-owned windows, restores the
physical topology, and maps their latest placements back. Failed window restoration remains an
owned cleanup obligation; source removal and successful pause cannot bypass it. Windows moved by
the user to another interactive monitor are left there. Foreground and cursor restoration are
best effort; games bound to an exclusive physical output require separate live verification.

The event adapters keep their admission locks and hardware-specific work: remote app/Explorer
cleanup and local glasses presentation/row cleanup. The shared owner handles removal retries,
publication quarantine, settled absence, and one-time cleanup through the existing bounded proof
in `src/platform/windows/virtual_display_retirement.h`. Driver removal acknowledgment alone never
releases ownership.

The temporary startup encoder-probe display also uses this owner for retirement. It adopts the raw
driver creation result, including an identity whose Windows display name has not appeared, without
binding or restoring a primary-display transaction. Cleanup retains its eight-second budget and
250 ms removal retry and observation interval. Removal still requires safe desktop detach, except
when the virtual display is the sole active output; that exception does not bypass exact device
absence. Three consecutive absences must survive the shared settle and final confirmation queries,
with the publication quarantine retained for an unpublished identity. If that proof does not
complete, startup stops before local AR or network servers can acquire another display.

Recovery information is written to disk before the display change. Virtual-display-only mode also
records the original active displays, their modes, and their advanced-color settings. A failed
restore keeps that record and prevents the host from removing the virtual monitor before the
pending restoration is reconciled. If an original physical monitor is unplugged, recovery restores
the available outputs and completes once their layout and color settings are verified. An absent
monitor does not block the next session; when it returns, Windows' current layout becomes the new
baseline. Explicit user rearrangements and active-monitor settings are preserved, with still-disabled
available outputs restored beside that desktop. If no usable physical output remains, recovery keeps
the sole virtual source active instead of leaving Windows without a display.

Display restoration precedes graceful app shutdown and preparation-command undo. Slow cleanup cannot
delay the initial desktop restore; cleanup remains serialized and bounded before a successor starts.

The host restores unfinished display transactions early during normal startup, before GPU and
platform initialization. The existing packaged Windows service restarts the host after an
unexpected exit, with a three-second retry interval while the service remains running. Recovery
then uses the saved display record; no additional recovery process or launcher is required.

A standalone development host has no automatic restart. After a hard crash, physical displays may
remain disabled until that host is relaunched with the **same configuration file**. Starting an
installed copy with a different configuration does not recover the development host's record.
Normal disconnect and graceful shutdown restore displays without requiring a restart.

A shared ownership lock prevents another host from restoring a live transaction. While a
disconnected session remains in its reconnect grace period, the host retries a failed restore once
per second without extending that deadline. A new accepted launch or active session cancels those
retries. Recovery preserves a verified user-edited desktop and retires
the superseded layout record. Failed queries, applies, color verification, or durable journal updates
still retain recovery ownership. Windows can also move windows when their monitor is removed.

The ordinary virtual-display-only stream and disconnect path has been verified on Galaxy XR.
Recovery after a hard host crash still requires a live multi-monitor test; automated lifecycle and
geometry tests cannot establish that Windows and every display driver recover identically.

## Cursor behavior

Client mouse input uses the normal Windows relative and absolute input paths. With **Use virtual
display only while streaming** disabled, the cursor can move across every active monitor in the
Windows desktop.

Exclusive mode owns cursor isolation automatically. A sole virtual display needs no explicit
boundary. When an approved AR output remains active, the shared Windows cursor is clipped to the
virtual display until that output disconnects or the session ends. Existing application cursor
restrictions are preserved where they overlap the virtual display. Cleanup restores a previous
restriction only while Sunshine still owns the applied boundary, without overwriting another
application's replacement.

## Client protocol

An authenticated Windows host `/serverinfo` advertises `VirtualDisplayOnlySupported=1`. Supporting
clients send the exact query value `virtualDisplayOnly=1` (enabled) or `virtualDisplayOnly=0`
(disabled) on both `/launch` and `/resume`. An omitted parameter defaults to disabled.
On resume, the retained session owner or a client with launch permission may change
the choice. A different client with view-only permission can resume the stream but inherits the
retained choice. A retryable reconfiguration failure keeps the last accepted choice; an
unrecoverable topology failure terminates the retained session.

Cancelling a Sunshine 3D session requires its exact advertised `hostSessionId`, even for the same
paired client that started it. This prevents an old cancel request from ending that client's newer
session. Client compatibility with ordinary Sunshine and Apollo remains capability-based; hosts
without this extension continue to use their ordinary cancellation protocol.

The cursor is shared Windows state. Exclusive isolation does not provide independent pointers or
simultaneous independent keyboard focus for local and remote users.
