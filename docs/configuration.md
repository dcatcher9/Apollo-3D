# Configuration

Sunshine 3D works with the default settings for most users. In some cases you may want to configure it further.

The default location for the configuration file is listed below. You can use another location if you
choose by passing the full configuration file path as the first argument when you start Sunshine 3D.

**Example**
```powershell
sunshine.exe C:\path\to\sunshine.conf
```

The default location of the `apps.json` is the same as the configuration file. You can use a custom
location by modifying the configuration file.

**Default Config Directory**

| Host    | Location                                        |
|---------|-------------------------------------------------|
| Windows | `%ProgramFiles%\Sunshine3D\config`           |

Although the configuration UI is recommended, Sunshine 3D can also be configured manually by
editing the `conf` file in a text editor. Use the examples as reference.

## Essentials

### local_ar_mode

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The saved <strong>3D source</strong> of <strong>locally connected AR
            glasses</strong> on Windows: <code>host</code> is Host 3D, <code>game</code> is Game
            3D, which presents the game's own final full SBS texture from the ReShade add-on.
            The game stays at the normal virtual desktop resolution, and Sunshine presents the
            two full-resolution eyes on the glasses. While no compatible fullscreen game is
            publishing, the desktop is shown flat in both eyes, except for a
            <a href="reshade-sbs.md#a-game-without-3d-of-its-own">game without 3D of its own</a>,
            which is converted. This setting controls only the glasses.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>host</code></td>
    </tr>
</table>

Switch it with **Host 3D / Game 3D** beside **Start 3D** in the web UI; the switch
takes effect at once, also while 3D is running, and writes this option. A value edited in the
file is read when Sunshine starts. The older `sbs_reshade = enabled` means `game` and is still
read when `local_ar_mode` is absent; a save from the web UI replaces it.
For a streamed headset, select **Game 3D** in a compatible Moonlight 3D client; no host provider
toggle or restart is required. Game 3D starts with normal W × H encoding and transitions to
exact 2W × H only after a confirmed stream change, when a game's export is valid or the host
converts the game. Streamed **Host AI 3D** and
offline conversion continue to use Sunshine's Host SBS V2 pipeline regardless of this setting.

The add-on supports SDR and native HDR input and includes the GPU renderer; no separate shader
or preset is required. See [ReShade setup](reshade-sbs.md#setup) for installation, resolution and
codec requirements. Adjust stereo strength in **ReShade → Add-ons → Sunshine 3D**.

### sbs_3d_subtitle_apps

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The applications whose overlaid text live Host 3D detects and protects as subtitles,
            for example a 2D game. The value is a JSON array of absolute executable paths. It is
            managed from <strong>Host 3D subtitles per app</strong> on the Essentials page,
            which lists the applications recently in front of a Host 3D stream; a change there
            applies to a running stream immediately and is saved by the host. Protection is off
            for every application that is not listed. Browser videos and registered video
            players are always eligible and are not listed. A listed application gets the same
            text mask as a video: text and corner logos drawn over the picture are protected
            anywhere in it, and text that belongs to the scene is not. A game that shows its own
            3D is unaffected; a game that the host converts in Game 3D follows this list, unless
            the text helper is loaded into it.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>[]</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>["C:/Games/Example/game.exe"]</code></td>
    </tr>
</table>

The [subtitle admission contract](host-sbs.md#text-protection-and-ui-plane) owns the
eligibility rules.

## General

### locale

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The locale used for Sunshine 3D's user interface.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>en</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>locale = en</code></td>
    </tr>
    <tr>
        <td rowspan="22">Choices</td>
        <td>bg</td>
        <td>Bulgarian</td>
    </tr>
    <tr>
        <td>cs</td>
        <td>Czech</td>
    </tr>
    <tr>
        <td>de</td>
        <td>German</td>
    </tr>
    <tr>
        <td>en</td>
        <td>English</td>
    </tr>
    <tr>
        <td>en_GB</td>
        <td>English (UK)</td>
    </tr>
    <tr>
        <td>en_US</td>
        <td>English (United States)</td>
    </tr>
    <tr>
        <td>es</td>
        <td>Spanish</td>
    </tr>
    <tr>
        <td>fr</td>
        <td>French</td>
    </tr>
    <tr>
        <td>hu</td>
        <td>Hungarian</td>
    </tr>
    <tr>
        <td>it</td>
        <td>Italian</td>
    </tr>
    <tr>
        <td>ja</td>
        <td>Japanese</td>
    </tr>
    <tr>
        <td>ko</td>
        <td>Korean</td>
    </tr>
    <tr>
        <td>pl</td>
        <td>Polish</td>
    </tr>
    <tr>
        <td>pt</td>
        <td>Portuguese</td>
    </tr>
    <tr>
        <td>pt_BR</td>
        <td>Portuguese (Brazilian)</td>
    </tr>
    <tr>
        <td>ru</td>
        <td>Russian</td>
    </tr>
    <tr>
        <td>sv</td>
        <td>Swedish</td>
    </tr>
    <tr>
        <td>tr</td>
        <td>Turkish</td>
    </tr>
    <tr>
        <td>uk</td>
        <td>Ukrainian</td>
    </tr>
    <tr>
        <td>vi</td>
        <td>Vietnamese</td>
    </tr>
    <tr>
        <td>zh</td>
        <td>Chinese (Simplified)</td>
    </tr>
    <tr>
        <td>zh_TW</td>
        <td>Chinese (Traditional)</td>
    </tr>
</table>

### sunshine_name

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The name displayed by Artemis.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">PC hostname</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>sunshine_name = Sunshine 3D</code></td>
    </tr>
</table>

### min_log_level

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The minimum log level printed to standard out.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>info</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>min_log_level = info</code></td>
    </tr>
    <tr>
        <td rowspan="7">Choices</td>
        <td>verbose</td>
        <td>All logging message.
            <br><strong>Important:</strong> This may negatively affect streaming performance.</td>
    </tr>
    <tr>
        <td>debug</td>
        <td>Debug log messages and higher.
            <br><strong>Important:</strong> This may negatively affect streaming performance.</td>
    </tr>
    <tr>
        <td>info</td>
        <td>Informational log messages and higher.</td>
    </tr>
    <tr>
        <td>warning</td>
        <td>Warning log messages and higher.</td>
    </tr>
    <tr>
        <td>error</td>
        <td>Error log messages and higher.</td>
    </tr>
    <tr>
        <td>fatal</td>
        <td>Only fatal log messages.</td>
    </tr>
    <tr>
        <td>none</td>
        <td>No log messages.</td>
    </tr>
</table>

### diagnostics

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Controls runtime performance diagnostics. These diagnostics retain actual GPU inference
            and reuse counts, stage timings from capture through encoding and network delivery,
            and local-display measurements. Fresh and repeated output report their content age
            separately. When disabled,
            Sunshine 3D does not allocate GPU timing queries or perform automatic diagnostic
            per-frame clock, counter, or filesystem work. The explicit Dump 3D button remains
            available in Host 3D mode; performance history is unavailable when diagnostics is disabled.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>disabled</code>. Development configurations may explicitly enable it.</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>diagnostics = enabled</code></td>
    </tr>
</table>

### global_prep_cmd

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            A list of commands to be run before/after all applications.
            If any of the prep-commands fail, starting the application is aborted.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>[]</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>global_prep_cmd = [{"do":"nircmd.exe setdisplay 1280 720 32 144","elevated":true,"undo":"nircmd.exe setdisplay 2560 1440 32 144"}]</code></td>
    </tr>
</table>

### system_tray

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Show icon in system tray and display desktop notifications
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>system_tray = enabled</code></td>
    </tr>
</table>

### hide_tray_controls

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Hide the Force Stop, Restart, and Quit actions from the system-tray menu.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>disabled</code></td>
    </tr>
</table>

### enable_pairing

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allow new Moonlight 3D/Artemis devices to pair with Sunshine 3D.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
</table>

### enable_discovery

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Advertise Sunshine 3D for automatic discovery. When disabled, clients must add the
            host address manually.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
</table>

## Input

### gamepad

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The type of gamepad to emulate on the host.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>auto</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>gamepad = auto</code></td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>ds4</td>
        <td>DualShock 4 controller (PS4)</td>
    </tr>
    <tr>
        <td>ds5</td>
        <td>DualSense controller (PS5), using the optional HIDMaestro backend on Windows.
            See <a href="host-client-features.md">microphone and DualSense setup</a>.</td>
    </tr>
    <tr>
        <td>x360</td>
        <td>Xbox 360 controller</td>
    </tr>
</table>

### ds5_audio_haptics

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Forward game-authored DualSense PCM haptics when <code>gamepad = ds5</code>, the
            optional audio backend is ready, and the client negotiates support. Regular rumble
            remains available without PCM support. This does not generate haptics from the
            desktop audio mix.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>ds5_audio_haptics = enabled</code></td>
    </tr>
</table>

### ds4_back_as_touchpad_click

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allow Select/Back inputs to also trigger DS4 touchpad click. Useful for clients looking to
            emulate touchpad click on Xinput devices.
            <br><strong>Tip:</strong> Only applies when gamepad is set to ds4 manually. Unused in other gamepad modes.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>ds4_back_as_touchpad_click = enabled</code></td>
    </tr>
</table>

### motion_as_ds4

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If a client reports that a connected gamepad has motion sensor support, emulate it on the
            host as a DS4 controller.
            <br>
            <br>
            When disabled, motion sensors will not be taken into account during gamepad type selection.
            <br><strong>Tip:</strong> Only applies when gamepad is set to auto.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>motion_as_ds4 = enabled</code></td>
    </tr>
</table>

### touchpad_as_ds4

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If a client reports that a connected gamepad has a touchpad, emulate it on the host
            as a DS4 controller.
            <br>
            <br>
            When disabled, touchpad presence will not be taken into account during gamepad type selection.
            <br><strong>Tip:</strong> Only applies when gamepad is set to auto.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>touchpad_as_ds4 = enabled</code></td>
    </tr>
</table>

### back_button_timeout

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If the Back/Select button is held down for the specified number of milliseconds,
            a Home/Guide button press is emulated.
            <br><strong>Tip:</strong> If back_button_timeout &lt; 0, then the Home/Guide button will not be emulated.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>-1</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>back_button_timeout = 2000</code></td>
    </tr>
</table>

### key_repeat_delay

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The initial delay, in milliseconds, before repeating keys. Controls how fast keys will
            repeat themselves.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>500</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>key_repeat_delay = 500</code></td>
    </tr>
</table>

### key_repeat_frequency

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How often keys repeat every second.
            <br><strong>Tip:</strong> This configurable option supports decimals.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>24.9</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>key_repeat_frequency = 24.9</code></td>
    </tr>
</table>

### always_send_scancodes

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sending scancodes enhances compatibility with games and apps but may result in incorrect keyboard input
            from certain clients that aren't using a US English keyboard layout.
            <br>
            <br>
            Enable if keyboard input is not working at all in certain applications.
            <br>
            <br>
            Disable if keys on the client are generating the wrong input on the host.
            <br><strong>Caution:</strong> Applies to Windows only.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>always_send_scancodes = enabled</code></td>
    </tr>
</table>

### high_resolution_scrolling

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When enabled, Sunshine 3D passes through high-resolution scroll events from Moonlight 3D/Artemis clients.
            <br>
            This can be useful to disable for older applications that scroll too fast with high resolution scroll
            events.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>high_resolution_scrolling = enabled</code></td>
    </tr>
</table>

### native_pen_touch

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When enabled, Sunshine 3D passes through native pen/touch events from Moonlight 3D/Artemis clients.
            <br>
            This can be useful to disable for older applications without native pen/touch support.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>native_pen_touch = enabled</code></td>
    </tr>
</table>

### forward_rumble

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Forward host controller-rumble messages to connected clients.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
</table>

### keybindings

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Maps a virtual key code received from the client to the key code Sunshine 3D presses on the
            host. Each pair lists the received code, then the code to press.
            <br><strong>Tip:</strong> See <a href="https://docs.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes">virtual key codes</a>
            <br>
            Use decimal or hexadecimal codes from 0 to 255. Explicit pairs override the defaults.
            If a source key appears more than once, its last mapping wins.
            <br><strong>Tip:</strong> An invalid code or incomplete pair causes the whole list to be ignored.
            <br><strong>Note:</strong> This option is set in the configuration file; the Web UI does not show it.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><pre>[
  0x10, 0xA0,
  0x11, 0xA2,
  0x12, 0xA4
]</pre></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><pre>keybindings = [
  0x10, 0xA0,
  0x11, 0xA2,
  0x12, 0xA4,
  0x4A, 0x4B
]</pre></td>
    </tr>
</table>

## Audio/Video

### audio_sink

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The name of the audio sink used for audio loopback.
            <br><strong>Tip:</strong> To find the Windows audio-device name, run:
            Enter the following command in command prompt or PowerShell.
            <pre>%ProgramFiles%\Sunshine3D\tools\audio-info.exe</pre>
            If you have multiple audio devices with identical names, use the Device ID instead.
            <br><strong>Important:</strong> If you want to mute the host speakers, use
            <a href="#virtual_sink">virtual_sink</a> instead.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine 3D selects the default Windows audio device.</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2"><code>audio_sink = Speakers (High Definition Audio Device)</code></td>
    </tr>
</table>

### virtual_sink

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The virtual Windows audio device, such as Steam Streaming Speakers. This allows Sunshine 3D to stream audio,
            while muting the speakers.
            <br><strong>Tip:</strong> See <a href="#audio_sink">audio_sink</a>!
            <br><strong>Tip:</strong> These are some options for virtual sound devices.
            <ul>
                <li>Steam Streaming Speakers
                    <ul>
                        <li>Steam must be installed.</li>
                        <li>Sunshine 3D installs the driver on Windows when Steam is available; otherwise use
                            Steam Remote Play once to install it.</li>
                    </ul>
                </li>
                <li><a href="https://vb-audio.com/Cable">Virtual Audio Cable</a></li>
            </ul>
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">n/a</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>virtual_sink = Steam Streaming Speakers</code></td>
    </tr>
</table>

### microphone_enabled

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allow compatible clients to forward microphone audio to a configured Windows virtual
            cable. The paired client must also have <strong>Microphone Input</strong>
            permission. Availability requires an active playback endpoint and its matching
            capture endpoint; unavailable devices are not advertised. Existing paired clients do
            not automatically gain microphone permission.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>disabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>microphone_enabled = enabled</code></td>
    </tr>
</table>

### microphone_sink

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The exact name or endpoint ID of the VB-Audio cable <strong>playback</strong>
            device, as listed by <code>tools\audio-info.exe</code>. Select the matching
            <strong>recording</strong> device in the PC game or voice application. An empty or
            unavailable endpoint disables microphone forwarding. Physical speakers and default
            device selection are not accepted. See <a href="host-client-features.md">microphone
            and DualSense setup</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">empty</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>microphone_sink = CABLE Input (VB-Audio Virtual Cable)</code></td>
    </tr>
</table>

### adapter_name

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Select the video card you want to stream.
            <br><strong>Tip:</strong> To find the appropriate Windows value, follow these instructions.
            Enter the following command in command prompt or PowerShell.
            <pre>%ProgramFiles%\Sunshine3D\tools\dxgi-info.exe</pre>
            For hybrid graphics systems, DXGI reports the outputs are connected to whichever graphics
            adapter that the application is configured to use, so it's not a reliable indicator of how the
            display is physically connected.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine 3D selects the default NVIDIA video card.</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2"><code>adapter_name = NVIDIA GeForce RTX 5080</code></td>
    </tr>
</table>

### output_name

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Select the Windows display device to stream.
            <br><strong>Tip:</strong> During Sunshine 3D startup, the log lists the available display devices:
            <pre>Info: Currently available display devices:
[
  {
    "device_id": "{64243705-4020-5895-b923-adc862c3457e}",
    "display_name": "",
    "friendly_name": "IDD HDR",
    "info": null
  },
  {
    "device_id": "{77f67f3e-754f-5d31-af64-ee037e18100a}",
    "display_name": "",
    "friendly_name": "Apollo Virtual Display",
    "info": null
  },
  {
    "device_id": "{daeac860-f4db-5208-b1f5-cf59444fb768}",
    "display_name": "\\\\.\\DISPLAY1",
    "friendly_name": "ROG PG279Q",
    "info": {
      "hdr_state": null,
      "origin_point": {
        "x": 0,
        "y": 0
      },
      "primary": true,
      "refresh_rate": {
        "type": "rational",
        "value": {
          "denominator": 1000,
          "numerator": 119998
        }
      },
      "resolution": {
        "height": 1440,
        "width": 2560
      },
      "resolution_scale": {
        "type": "rational",
        "value": {
          "denominator": 100,
          "numerator": 100
        }
      }
    }
  }
]</pre>
            You need to use the <code>device_id</code> value.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine 3D selects the default display.</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>output_name = {daeac860-f4db-5208-b1f5-cf59444fb768}</code></td>
    </tr>
</table>

### max_bitrate

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The maximum bitrate (in Kbps) that Sunshine 3D encodes. If set to 0, it uses the bitrate requested by Moonlight 3D/Artemis.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>max_bitrate = 5000</code></td>
    </tr>
</table>

### minimum_fps_target

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sunshine 3D saves bandwidth when content on screen is static or has a low frame rate. Because many clients expect a constant stream of video frames, duplicate frames are sent when needed. This setting controls the lowest effective frame rate a stream can reach.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0</code></td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>0</td>
        <td>Use one fifth of the stream's FPS, with a 10 FPS floor (never above the stream's FPS), as the minimum target.</td>
    </tr>
    <tr>
        <td>1-1000</td>
        <td>Specify your own value. The real minimum may differ from this value. A target above the stream's FPS is capped at the stream's FPS.</td>
    </tr>
</table>

### virtual_display_restart_explorer

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            On Windows, restart the active user's Explorer shell after Sunshine 3D has removed
            the streaming session's virtual display and confirmed that the exact driver monitor
            is gone. This rebuilds taskbar running-app indicators that Windows can otherwise lose
            during virtual-monitor removal.
            The repair runs only for final session teardown. It does not run during the reconnect
            grace period, a warm virtual-display replacement, an encoder probe, or local AR-display
            cleanup.
            This option is off by default because Windows does not expose a reliable API for
            detecting whether its taskbar-button state was lost. Enable it if running applications
            disappear from the taskbar after a streaming session.
            <br><strong>Important:</strong> When enabled, the taskbar briefly closes and restarts. Open File Explorer windows may
            close and may not reopen automatically, and active file operations hosted by Explorer
            may be interrupted.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>off</code></td>
    </tr>
    <tr>
        <td rowspan="2">Choices</td>
        <td>on</td>
        <td>Repair Explorer after confirmed final virtual-display removal.</td>
    </tr>
    <tr>
        <td>off</td>
        <td>Leave Explorer running and do not repair the taskbar automatically.</td>
    </tr>
</table>

## Local display

One display on this PC can present local 3D: AR glasses connected as a Windows display, or a
physical monitor with an Open3DOLED USB emitter and active shutter glasses. A remote session is
always shown on the remote device and takes priority over local presentation. Choosing a display
does not start it; choose **Start 3D** in the web UI or tray, or press Ctrl+Alt+Shift+3.
**Return to 2D** restores the ordinary desktop. Save settings and restart before starting a session.

### local_display_surface

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The one local display that may start 3D. Values: <code>off</code>,
            <code>ar_glasses</code>, <code>shutter_monitor</code>. A configuration written
            before this option existed that contains
            <code>local_monitor_enabled = enabled</code> is read as
            <code>shutter_monitor</code>. A chosen monitor whose settings are invalid behaves as
            <code>off</code>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>ar_glasses</code></td>
    </tr>
</table>

### local_ar_virtual_display_only

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Choose the Windows desktop topology used while Sunshine 3D presents to approved AR
            glasses connected to this PC. With this option enabled, the private virtual source is
            primary, ordinary desktop displays are disabled, the glasses remain active for video
            scanout, and the shared Windows cursor is confined to the virtual source. Disable it to
            retain the extended desktop layout used by earlier releases. Save the setting and
            restart Sunshine 3D before starting a new local AR session.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td rowspan="2">Choices</td>
        <td>enabled</td>
        <td>Use only the private virtual source and the AR-glasses output.</td>
    </tr>
    <tr>
        <td>disabled</td>
        <td>Keep the local AR source and glasses in the current extended desktop.</td>
    </tr>
</table>

### local_ar_host_depth_front

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the nearest things come out of the screen on <strong>AR glasses connected to this PC</strong>
            when their source is <strong>Host 3D</strong>. The number is about the distance between the
            left and the right picture, in percent of the picture's width; towards the top the depth
            grows more slowly. It counts only together with
            <a href="#local_ar_host_depth_behind">local_ar_host_depth_behind</a>: when one of the two is
            missing or out of range, both have their default. <code>0.0</code> for both is the ordinary
            flat picture.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">
            <code>5.0</code>. A screen wider than 3.56 m starts with less:
            5.0 × 3.56 / <a href="#local_ar_screen_width">its width in metres</a>.
        </td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">
            <code>0.0</code>-<code>12.0</code> in steps of <code>0.1</code>, and at most
            <code>12.0</code> together with the number behind the screen
        </td>
    </tr>
</table>

The glasses and the [shutter monitor](#local_monitor_host_depth_front) each have their own
depth for Host 3D and for Game 3D, and one width for both. Set it under **3D depth** in the card of
the local display on the web UI's home page: the control always belongs to the source chosen
there. A change takes effect at once, also while 3D is running, and is written to these options.
A value edited in the file is read when Sunshine starts.

A streamed headset has nothing to do with these options: its depth is set in the headset app,
which also keeps it. Offline conversion uses `5.0` and `0.0`.

[Host SBS pipeline](host-sbs.md#depth-setting) owns what a picture does with the two numbers.

### local_ar_host_depth_behind

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the background lies behind the screen on <strong>AR glasses connected to this PC</strong>
            when their source is <strong>Host 3D</strong>, in the unit of
            <a href="#local_ar_host_depth_front">local_ar_host_depth_front</a>. On a wide screen the picture
            uses less than is set here, so that your eyes never have to turn outwards: at most 6.3 divided by
            <a href="#local_ar_screen_width">its width in metres</a>, and at most <code>1.7</code> while the
            width is not known. The setting itself stays as it is and counts in full again on a smaller
            screen.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>3.1</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_ar_game_depth_front

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the nearest things come out of the screen on <strong>AR glasses connected to this PC</strong>
            when their source is <strong>Game 3D</strong>, with the meaning, the default and the range of
            <a href="#local_ar_host_depth_front">local_ar_host_depth_front</a>. It counts only together with
            <a href="#local_ar_game_depth_behind">local_ar_game_depth_behind</a>. A game that brings its own 3D
            takes its strength from the sum of the two numbers; see
            <a href="reshade-sbs.md">Game 3D</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>5.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>12.0</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_ar_game_depth_behind

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the background lies behind the screen on <strong>AR glasses connected to this PC</strong>
            when their source is <strong>Game 3D</strong>, with the limits of
            <a href="#local_ar_host_depth_behind">local_ar_host_depth_behind</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>3.1</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_ar_screen_width

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How wide the picture in the glasses looks, in metres. 130 inches are about 2.9 m. It limits what
            lies behind the screen in both modes and decides what a mode without a saved depth starts with.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0</code>: the width is not known</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.2</code>-<code>30</code>, with up to two decimals</td>
    </tr>
</table>

The `local_monitor_*` options below apply when `local_display_surface` is `shutter_monitor`.
The private virtual source takes the selected monitor's original desktop rectangle and primary
role, with automatic window and cursor handoff. The physical sink remains active for stereo
scanout; other monitors stay usable. See
[Local monitor 3D](sbs-local-monitor.md) for presentation, calibration, shortcuts, and lifecycle.

### local_monitor_display_id

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Exact physical Windows monitor device path chosen in the web UI.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">empty</td>
    </tr>
</table>

### local_monitor_mode

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The saved <strong>3D source</strong> of the shutter-monitor surface:
            <code>host</code> converts the desktop with Host AI 3D, <code>game</code> shows the
            Game 3D stereo source. Switch it with <strong>Host 3D / Game 3D</strong> beside
            <strong>Start 3D</strong> in the web UI; the switch takes effect at once, also while
            3D is running, and writes this option.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>host</code></td>
    </tr>
</table>

### local_monitor_host_depth_front

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the nearest things come out of the screen on the <strong>shutter monitor</strong> when its
            source is <strong>Host 3D</strong>, with the meaning, the default and the range of
            <a href="#local_ar_host_depth_front">local_ar_host_depth_front</a>. It counts only together with
            <a href="#local_monitor_host_depth_behind">local_monitor_host_depth_behind</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>5.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>12.0</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_monitor_host_depth_behind

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the background lies behind the screen on the <strong>shutter monitor</strong> when its
            source is <strong>Host 3D</strong>, with the limits of
            <a href="#local_ar_host_depth_behind">local_ar_host_depth_behind</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>3.1</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_monitor_game_depth_front

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the nearest things come out of the screen on the <strong>shutter monitor</strong> when its
            source is <strong>Game 3D</strong>, with the meaning, the default and the range of
            <a href="#local_ar_game_depth_front">local_ar_game_depth_front</a>. It counts only together with
            <a href="#local_monitor_game_depth_behind">local_monitor_game_depth_behind</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>5.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>12.0</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_monitor_game_depth_behind

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How far the background lies behind the screen on the <strong>shutter monitor</strong> when its
            source is <strong>Game 3D</strong>, with the limits of
            <a href="#local_ar_game_depth_behind">local_ar_game_depth_behind</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0.0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.0</code>-<code>3.1</code> in steps of <code>0.1</code></td>
    </tr>
</table>

### local_monitor_screen_width

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How wide the picture on the monitor is, in metres. 27 inches are about 0.6 m. It does what
            <a href="#local_ar_screen_width">local_ar_screen_width</a> does for the glasses.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0</code>: the width is not known</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>0.2</code>-<code>30</code>, with up to two decimals</td>
    </tr>
</table>

### local_monitor_emitter_port

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Open3DOLED emitter Windows COM port, such as <code>COM3</code>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">empty</td>
    </tr>
</table>

### local_monitor_ir_protocol

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Finite-window IR protocol: NVIDIA 3D Vision (<code>2</code>), Sony (<code>4</code>),
            Panasonic (<code>5</code>), or Panasonic custom firmware (<code>6</code>).
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>6</code></td>
    </tr>
</table>

### local_monitor_frame_delay_us

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Delay from frame sync to the shutter window. Minimum <code>150</code> µs for
            protocol <code>2</code>, <code>100</code> µs for
            <code>4</code>/<code>5</code>/<code>6</code>; maximum <code>32767</code> µs. Delay
            plus duration must fit the emitter timer. A window that ends after the selected eye
            interval is accepted only within the limit in <a href="sbs-local-monitor.md">Local
            monitor 3D</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>500</code></td>
    </tr>
</table>

### local_monitor_frame_duration_us

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Shutter-open duration. Minimum is configured IR spacing plus <code>300</code> µs for
            protocol <code>2</code>, <code>640</code> µs for <code>4</code>, or <code>320</code>
            µs for <code>5</code>/<code>6</code>; maximum <code>32767</code> µs. Leave room for
            the IR pulse and scheduling margin.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>2000</code></td>
    </tr>
</table>

### local_monitor_signal_spacing_us

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            IR signal spacing. Minimum <code>30</code> µs; maximum <code>882</code> µs for
            protocol <code>2</code>, <code>483</code> µs for <code>4</code>, or <code>803</code>
            µs for <code>5</code>/<code>6</code>. The longest token plus spacing must fit the
            pulse timer.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>30</code></td>
    </tr>
</table>

### local_monitor_flip_eyes

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Swap left/right shutter assignment. Values: <code>enabled</code>,
            <code>disabled</code>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>disabled</code></td>
    </tr>
</table>

### local_monitor_eye_repeats

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Consecutive physical refreshes assigned to each eye, <code>1</code>–<code>4</code>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>1</code></td>
    </tr>
</table>

### local_monitor_emitter_averaging

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Use the emitter firmware's averaging mode. The emitter keeps an even shutter rhythm
            at the eye interval and each eye command only corrects it. Requires an eye interval
            of at most <code>65535</code> µs. Values: <code>enabled</code>,
            <code>disabled</code>. See <a href="sbs-local-monitor.md">Local monitor 3D</a>.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>disabled</code></td>
    </tr>
</table>

The combined delay and duration must not exceed `32767` µs. At the actual monitor refresh, delay
plus duration plus signal spacing plus the protocol's close-pulse margin must be strictly less than
the eye interval (physical refresh period multiplied by `local_monitor_eye_repeats`), so that time
remains for the host to confirm the displayed image. The UI receives protocol
limits from the native emitter implementation; the driver validates the actual target again.
The conservative `30` µs spacing floor leaves room for the firmware's greater-than-`5` µs gap-arm
lead and measured `17` µs service overhead.

## Network

### address_family

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Set the address family that Sunshine 3D uses.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>ipv4</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>address_family = both</code></td>
    </tr>
    <tr>
        <td rowspan="2">Choices</td>
        <td>ipv4</td>
        <td>IPv4 only</td>
    </tr>
    <tr>
        <td>both</td>
        <td>IPv4+IPv6</td>
    </tr>
</table>

### bind_address

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Optionally bind Sunshine 3D's HTTP, RTSP, control, audio, and video services to one local IP
            address. This can prevent traffic from using an unintended interface on hosts with
            multiple Ethernet, Wi-Fi, or VPN adapters. Leave empty to listen on all interfaces.
            The address must be IPv4 when <code>address_family = ipv4</code>, or IPv6 when
            <code>address_family = both</code>. An invalid explicit address prevents the network
            services from starting; Sunshine 3D never falls back to all interfaces in that case.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Empty (all interfaces)</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>bind_address = 192.168.1.100</code></td>
    </tr>
</table>

### port

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Set the family of ports used by Sunshine 3D.
            Changing this value will offset other ports as shown in config UI.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>47989</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">1029-65514</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>port = 47989</code></td>
    </tr>
</table>

### origin_web_ui_allowed

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The origin of the remote endpoint address that is not denied for HTTPS Web UI.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>lan</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>origin_web_ui_allowed = lan</code></td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>pc</td>
        <td>Only localhost may access the web ui</td>
    </tr>
    <tr>
        <td>lan</td>
        <td>Only LAN devices may access the web ui</td>
    </tr>
    <tr>
        <td>wan</td>
        <td>Anyone may access the web ui</td>
    </tr>
</table>

### ping_timeout

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How long to wait, in milliseconds, for data from Artemis before shutting down the stream.
            A valid RTSP ANNOUNCE suspends the launch handshake timer during host platform startup.
            Once startup finishes, PLAY and the initial control connection receive a fresh timeout
            window. Host initialization time does not consume the client's connection window.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>10000</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>ping_timeout = 10000</code></td>
    </tr>
</table>

### session_resume_grace

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How long, in milliseconds, to retain a session and its virtual-display device after a remote disconnect or local glasses off-head/USB disconnect. The monitor setup is restored immediately; retaining the device does not keep its Windows desktop region active. Resume reapplies the display settings before presentation restarts. A fresh connection can replace a retained session, but cannot replace an active stream or pending remote handshake. Expiry ends the retained session (and its launched remote app). See <a href="virtual-desktop.md">Display restoration</a> for the shared lifecycle. Set to 0 to terminate immediately unless an accepted remote session is still completing its RTSP/control handshake; that handoff lasts at least <code>ping_timeout</code>. Valid range: 0 to 600000 (10 minutes).
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>60000</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>session_resume_grace = 60000</code></td>
    </tr>
</table>

### packetsize

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Optional ceiling for the video packet size requested by the client. Lowering it can avoid
            fragmentation and micro-stutter on low-MTU Wi-Fi or VPN links. Account for tunnel, IP, UDP,
            RTP, and encryption overhead when choosing a value. Smaller packets increase packet and FEC
            overhead, so a lower bitrate may be required.
            The host advertises <code>x-ss-video[0].maxPacketSize</code> in RTSP DESCRIBE. Updated
            Moonlight 3D clients first reserve encryption overhead within their network packet budget,
            then select the lesser of the remaining packet size and this ceiling before
            ANNOUNCE and initialize FEC with that same size. The ceiling counts the NV video header
            and encoded payload; it excludes the 16-byte RTP and 32-byte encrypted-video headers.
            A client that announces a larger size is rejected with an explicit RTSP error; the host
            never silently changes a size already selected by the client.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>0</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0 (disabled), or 200-65459</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>packetsize = 1346</code></td>
    </tr>
</table>

## Config Files

### file_apps

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The application configuration file path. The file contains a JSON formatted list of applications that
            can be started by Artemis.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>apps.json</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>file_apps = apps.json</code></td>
    </tr>
</table>

### credentials_file

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The file where user credentials for the UI are stored.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>sunshine_state.json</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>credentials_file = sunshine_state.json</code></td>
    </tr>
</table>

### log_path

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The path where the Sunshine 3D log is stored.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>sunshine.log</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>log_path = sunshine.log</code></td>
    </tr>
</table>

### pkey

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The private key used for the web UI and Artemis client pairing. For best compatibility,
            this should be an RSA-2048 private key.
            <br><strong>Warning:</strong> Not all Artemis clients support ECDSA keys or RSA key lengths other than 2048 bits.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>credentials/cakey.pem</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>pkey = /dir/pkey.pem</code></td>
    </tr>
</table>

### cert

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The certificate used for the web UI and Artemis client pairing. For best compatibility,
            this should have an RSA-2048 public key.
            <br><strong>Warning:</strong> Not all Artemis clients support ECDSA keys or RSA key lengths other than 2048 bits.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>credentials/cacert.pem</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>cert = /dir/cert.pem</code></td>
    </tr>
</table>

### file_state

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The file where Sunshine 3D's current state is stored.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>sunshine_state.json</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>file_state = sunshine_state.json</code></td>
    </tr>
</table>

## Advanced

### fec_percentage

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Percentage of error correcting packets per data packet in each video frame.
            <br><strong>Warning:</strong> Higher values can correct for more network packet loss,
            but at the cost of increasing bandwidth usage.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>20</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">1-255</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>fec_percentage = 20</code></td>
    </tr>
</table>

### sbs_3d_max_encode_width

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Cap the packed Host 3D output width. The final output also respects the selected
            codec's runtime NVENC width and height capabilities; Sunshine 3D fits both axes
            while preserving each eye's aspect to raster alignment. Packed width is a multiple
            of four and height is even, so each eye owns complete 4:2:0 chroma cells.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>8192</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2"><code>256</code>-<code>16384</code> (rounded down to a multiple of four)</td>
    </tr>
</table>

## NVIDIA NVENC Encoder

### nvenc_preset

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            NVENC encoder performance preset.
            Higher numbers improve compression (quality at given bitrate) at the cost of increased encoding latency.
            Recommended to change only when limited by network or decoder, otherwise similar effect can be accomplished
            by increasing bitrate.
            This option applies to Sunshine 3D's native NVENC path.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>1</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_preset = 1</code></td>
    </tr>
    <tr>
        <td rowspan="7">Choices</td>
        <td>1</td>
        <td>P1 (fastest)</td>
    </tr>
    <tr>
        <td>2</td>
        <td>P2</td>
    </tr>
    <tr>
        <td>3</td>
        <td>P3</td>
    </tr>
    <tr>
        <td>4</td>
        <td>P4</td>
    </tr>
    <tr>
        <td>5</td>
        <td>P5</td>
    </tr>
    <tr>
        <td>6</td>
        <td>P6</td>
    </tr>
    <tr>
        <td>7</td>
        <td>P7 (slowest)</td>
    </tr>
</table>

### nvenc_twopass

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Enable two-pass mode in NVENC encoder.
            This allows to detect more motion vectors, better distribute bitrate across the frame and more strictly
            adhere to bitrate limits. Disabling it is not recommended since this can lead to occasional bitrate
            overshoot and subsequent packet loss.
            This option applies to Sunshine 3D's native NVENC path.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>quarter_res</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_twopass = quarter_res</code></td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>disabled</td>
        <td>One pass (fastest)</td>
    </tr>
    <tr>
        <td>quarter_res</td>
        <td>Two passes, first pass at quarter resolution (faster)</td>
    </tr>
    <tr>
        <td>full_res</td>
        <td>Two passes, first pass at full resolution (slower)</td>
    </tr>
</table>

### nvenc_spatial_aq

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Assign higher QP values to flat regions of the video.
            Recommended to enable when streaming at lower bitrates.
            This option applies to Sunshine 3D's native NVENC path.
            <br><strong>Warning:</strong> Enabling this option may reduce performance.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>disabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_spatial_aq = disabled</code></td>
    </tr>
</table>

### nvenc_hevc_unidirectional_b

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Replace HEVC P pictures with unidirectional B pictures whose reference lists contain only past pictures.
            This can improve compression quality without the reordering delay of conventional B pictures.
            The option is ignored for H.264 and AV1 and falls back to ordinary P pictures when unsupported by the GPU.
            This option applies to HEVC on Sunshine 3D's native NVENC path.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_hevc_unidirectional_b = enabled</code></td>
    </tr>
</table>

### nvenc_split_encode

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Split packed side-by-side Host SBS frames wider than 4096 pixels across the GPU's NVENC engines
            (NVENC split-frame encoding, HEVC and AV1 only), so a full-SBS stream such as 7680x2160 keeps its
            requested cadence. Disabling it encodes each frame on one engine, which may not sustain that cadence;
            use it to test whether encoder stalls follow split encoding. Ordinary streams never split.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_split_encode = disabled</code></td>
    </tr>
</table>

### nvenc_vbv_increase

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Percentage increase over a single-frame VBV/HRD buffer.
            Sunshine 3D defaults to 100, which doubles the buffer to provide headroom for variable-complexity frames while
            retaining low-latency rate control. Set 0 to restore a strict single-frame buffer. Larger values may improve
            quality during complex scenes, but can also lead to packet loss if the network lacks enough headroom for
            bitrate spikes. Maximum accepted value is 400, which corresponds to a 5x encoded-frame upper size limit.
            This option applies to Sunshine 3D's native NVENC path.
            <br><strong>Warning:</strong> Can lead to network packet loss.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>100</code></td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0-400</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_vbv_increase = 100</code></td>
    </tr>
</table>

### nvenc_realtime_hags

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Use realtime gpu scheduling priority in NVENC when hardware accelerated gpu scheduling (HAGS) is enabled
            in Windows. Currently, NVIDIA drivers may freeze in encoder when HAGS is enabled, realtime priority is used
            and VRAM utilization is close to maximum. Disabling this option lowers the priority to high, sidestepping
            the freeze at the cost of reduced capture performance when the GPU is heavily loaded.
            Capture and encoder devices boost their GPU context priority relative to this process policy, so
            disabling realtime also governs those contexts.
            This option applies to Sunshine 3D's native NVENC path. A log line such as
            <code>NvEnc: frame ... exceeded the 100 ms completion wait; ... input_producer=done_by_...ms</code> while streaming
            a DX12 game with frame generation is consistent with that freeze: the encoder's input was ready by the
            first check, which comes only after 100 ms, so the delay was in the encoder or earlier upstream work.
            <code>pending_at_...ms</code> or <code>done_at_...ms</code> instead show upstream GPU work still running; the encoder's
            250 ms budget then starts when that work completes (2 s at most), so such a stall delays one picture
            rather than rebuilding the encoder. At the deadline, one nonblocking completion-event check preserves
            a picture that finished while the waiting thread was descheduled; an unfinished picture still times out
            within the same budget. Since 10-22 these lines end with
            <code>host_vram_mib={local=usage/budget nonlocal=usage}</code>, the host process's video memory on the encoder's
            adapter in MiB: local usage at or near its budget is the pressure this freeze needs. Disable this option
            to test it. If stalls remain, <code>nvenc_split_encode</code> isolates split-frame encoding.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_realtime_hags = enabled</code></td>
    </tr>
</table>

### nvenc_latency_over_power

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Adaptive P-State algorithm which NVIDIA drivers employ doesn't work well with low latency streaming,
            so Sunshine 3D requests high power mode explicitly.
            This option applies to Sunshine 3D's native NVENC path.
            <br><strong>Warning:</strong> Disabling this is not recommended since this can lead to significantly increased encoding latency.
            <br><strong>Note:</strong> Applies to Windows only.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_latency_over_power = enabled</code></td>
    </tr>
</table>

### nvenc_opengl_vulkan_on_dxgi

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sunshine 3D can't capture fullscreen OpenGL and Vulkan programs at full frame rate unless they present on
            top of DXGI. With this option enabled Sunshine 3D changes the global Vulkan/OpenGL present method to
            "Prefer layered on DXGI Swapchain". This system-wide setting is reverted when Sunshine 3D exits.
            This option applies to Sunshine 3D's native NVENC path.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2"><code>enabled</code></td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2"><code>nvenc_opengl_vulkan_on_dxgi = enabled</code></td>
    </tr>
</table>

<div class="section_buttons">

| Previous          |                            Next |
|:------------------|--------------------------------:|
| [Legal](legal.md) | [App Examples](app_examples.md) |

</div>

<details style="display: none;">
  <summary></summary>
  [TOC]
</details>
