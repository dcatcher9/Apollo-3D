# Configuration

@admonition{ Host authority | @htmlonly
By providing the host authority (URI + port), you can easily open each configuration option in the config UI.
<br>
<script src="configuration.js"></script>
<strong>Host authority: </strong> <input type="text" id="host-authority" value="localhost:47990">
@endhtmlonly
}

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
| Windows | @code{}%ProgramFiles%\\Sunshine3D\\config@endcode |

Although the configuration UI is recommended, Sunshine 3D can also be configured manually by
editing the `conf` file in a text editor. Use the examples as reference.

## Essentials

### local_ar_mode

The saved **3D source** of **locally connected AR glasses** on Windows: `host` is Host 3D,
`game` is Game 3D, which presents the game's own final full SBS texture from the ReShade add-on.
The game stays at the normal virtual desktop resolution, and Sunshine presents the two
full-resolution eyes on the glasses. While no compatible fullscreen game is publishing, the
desktop is shown flat in both eyes. This setting controls only the glasses.

Default: `host`. Switch it with **Host 3D / Game 3D** beside **Start 3D** in the web UI; the switch
takes effect at once, also while 3D is running, and writes this option. A value edited in the
file is read when Sunshine starts. The older `sbs_reshade = enabled` means `game` and is still
read when `local_ar_mode` is absent; a save from the web UI replaces it.
For a streamed headset, select **Game 3D** in a compatible Moonlight 3D client; no host provider
toggle or restart is required. Game 3D starts with normal W × H encoding and transitions to
exact 2W × H only after a valid export and a confirmed stream change. Streamed **Host AI 3D** and
offline conversion continue to use Sunshine's Host SBS V2 pipeline regardless of this setting.

The add-on supports SDR and native HDR input and includes the GPU renderer; no separate shader
or preset is required. See [ReShade setup](reshade-sbs.md#setup) for installation, resolution and
codec requirements. Adjust stereo strength in **ReShade → Add-ons → Sunshine 3D**.

### local_ar_pop_strength

<table>
    <tr><td>Description</td><td>The 3D strength of **locally connected AR glasses**. With Host 3D it is the literal 3D separation of the converted desktop; with Game 3D it scales the strength set in the game's Sunshine 3D add-on panel, <code>1.75</code> leaving that as it is. Higher values create more depth but may be harder to focus. Change it with the **3D strength** slider beside **Start 3D** in the web UI; the slider takes effect at once, also while 3D is running, and writes this option. The shutter monitor has its own, [local_monitor_pop_strength](#local_monitor_pop_strength). No host setting covers the other conversions: a remote stream's strength is set in the client, and an offline conversion uses <code>1.75</code>.</td></tr>
    <tr><td>Default</td><td><code>1.75</code></td></tr>
    <tr><td>Range</td><td><code>1.50</code>-<code>2.50</code></td></tr>
</table>

Host AI 3D always uses continuous adaptive zero/amplitude, linear depth displacement and the
adaptive subtitle UI plane. Their [pipeline contract](host-sbs.md#adaptive-geometry-and-subtitle-plane)
owns the policy. The former experiment selector has been retired.

### sbs_3d_subtitle_apps

<table>
    <tr><td>Description</td><td>The applications whose overlaid text live Host 3D detects and protects as subtitles, for example a 2D game. The value is a JSON array of absolute executable paths. It is managed from **Host 3D subtitles per app** on the Essentials page, which lists the applications recently in front of a Host 3D stream; a change there applies to a running stream immediately and is saved by the host. Protection is off for every application that is not listed. Browser videos and registered video players are always eligible and are not listed. A listed application gets the same text mask as a video: text and corner logos drawn over the picture are protected anywhere in it, and text that belongs to the scene is not. Game 3D is unaffected.</td></tr>
    <tr><td>Default</td><td><code>[]</code></td></tr>
    <tr><td>Example</td><td><code>["C:/Games/Example/game.exe"]</code></td></tr>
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
        <td colspan="2">@code{}
            en
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            locale = en
            @endcode</td>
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
        <td colspan="2">@code{}
            sunshine_name = Sunshine 3D
            @endcode</td>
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
        <td colspan="2">@code{}
            info
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            min_log_level = info
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="7">Choices</td>
        <td>verbose</td>
        <td>All logging message.
            @attention{This may negatively affect streaming performance.}</td>
    </tr>
    <tr>
        <td>debug</td>
        <td>Debug log messages and higher.
            @attention{This may negatively affect streaming performance.}</td>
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
        <td colspan="2">@code{}
            diagnostics = enabled
            @endcode</td>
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
        <td colspan="2">@code{}
            []
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            global_prep_cmd = [{"do":"nircmd.exe setdisplay 1280 720 32 144","elevated":true,"undo":"nircmd.exe setdisplay 2560 1440 32 144"}]
            @endcode</td>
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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            system_tray = enabled
            @endcode</td>
    </tr>
</table>

### hide_tray_controls

<table>
    <tr><td>Description</td><td>Hide the Force Stop, Restart, and Quit actions from the system-tray menu.</td></tr>
    <tr><td>Default</td><td><code>disabled</code></td></tr>
</table>

### enable_pairing

<table>
    <tr><td>Description</td><td>Allow new Moonlight 3D/Artemis devices to pair with Sunshine 3D.</td></tr>
    <tr><td>Default</td><td><code>enabled</code></td></tr>
</table>

### enable_discovery

<table>
    <tr><td>Description</td><td>Advertise Sunshine 3D for automatic discovery. When disabled, clients must add the host address manually.</td></tr>
    <tr><td>Default</td><td><code>enabled</code></td></tr>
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
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            gamepad = auto
            @endcode</td>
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

Forward game-authored DualSense PCM haptics when `gamepad = ds5`, the optional audio backend is
ready, and the client negotiates support. Regular rumble remains available without PCM support.
This does not generate haptics from the desktop audio mix.

Default: `enabled`.

```ini
ds5_audio_haptics = enabled
```

### ds4_back_as_touchpad_click

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allow Select/Back inputs to also trigger DS4 touchpad click. Useful for clients looking to
            emulate touchpad click on Xinput devices.
            @hint{Only applies when gamepad is set to ds4 manually. Unused in other gamepad modes.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            ds4_back_as_touchpad_click = enabled
            @endcode</td>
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
            @hint{Only applies when gamepad is set to auto.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            motion_as_ds4 = enabled
            @endcode</td>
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
            @hint{Only applies when gamepad is set to auto.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            touchpad_as_ds4 = enabled
            @endcode</td>
    </tr>
</table>

### back_button_timeout

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If the Back/Select button is held down for the specified number of milliseconds,
            a Home/Guide button press is emulated.
            @tip{If back_button_timeout < 0, then the Home/Guide button will not be emulated.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            -1
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            back_button_timeout = 2000
            @endcode</td>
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
        <td colspan="2">@code{}
            500
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            key_repeat_delay = 500
            @endcode</td>
    </tr>
</table>

### key_repeat_frequency

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How often keys repeat every second.
            @tip{This configurable option supports decimals.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            24.9
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            key_repeat_frequency = 24.9
            @endcode</td>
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
            @caution{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            always_send_scancodes = enabled
            @endcode</td>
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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            high_resolution_scrolling = enabled
            @endcode</td>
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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            native_pen_touch = enabled
            @endcode</td>
    </tr>
</table>

### forward_rumble

<table>
    <tr><td>Description</td><td>Forward host controller-rumble messages to connected clients.</td></tr>
    <tr><td>Default</td><td><code>enabled</code></td></tr>
</table>

### keybindings

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Maps a virtual key code received from the client to the key code Sunshine 3D presses on the
            host. Each pair lists the received code, then the code to press.
            @tip{See [virtual key codes](https://docs.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes)}
            Use decimal or hexadecimal codes from 0 to 255. Explicit pairs override the defaults.
            If a source key appears more than once, its last mapping wins.
            @hint{An invalid code or incomplete pair causes the whole list to be ignored.}
            @note{This option is set in the configuration file; the Web UI does not show it.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            [
              0x10, 0xA0,
              0x11, 0xA2,
              0x12, 0xA4
            ]
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            keybindings = [
              0x10, 0xA0,
              0x11, 0xA2,
              0x12, 0xA4,
              0x4A, 0x4B
            ]
            @endcode</td>
    </tr>
</table>

## Audio/Video

### audio_sink

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The name of the audio sink used for audio loopback.
            @tip{To find the Windows audio-device name, run:
            Enter the following command in command prompt or PowerShell.
            @code{}
            %ProgramFiles%\Sunshine3D\tools\audio-info.exe
            @endcode
            If you have multiple audio devices with identical names, use the Device ID instead.
            }
            @attention{If you want to mute the host speakers, use
            [virtual_sink](#virtual_sink) instead.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine 3D selects the default Windows audio device.</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2">@code{}
            audio_sink = Speakers (High Definition Audio Device)
            @endcode</td>
    </tr>
</table>

### virtual_sink

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The virtual Windows audio device, such as Steam Streaming Speakers. This allows Sunshine 3D to stream audio,
            while muting the speakers.
            @tip{See [audio_sink](#audio_sink)!}
            @tip{These are some options for virtual sound devices.
            * Steam Streaming Speakers
              * Steam must be installed.
              * Sunshine 3D installs the driver on Windows when Steam is available; otherwise use
                Steam Remote Play once to install it.
            * [Virtual Audio Cable](https://vb-audio.com/Cable)
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">n/a</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            virtual_sink = Steam Streaming Speakers
            @endcode</td>
    </tr>
</table>

### microphone_enabled

Allow compatible clients to forward microphone audio to a configured Windows virtual cable.
The paired client must also have **Microphone Input** permission. Availability requires an active
playback endpoint and its matching capture endpoint; unavailable devices are not advertised.
Existing paired clients do not automatically gain microphone permission.

Default: `disabled`.

```ini
microphone_enabled = enabled
```

### microphone_sink

The exact name or endpoint ID of the VB-Audio cable **playback** device, as listed by
`tools\audio-info.exe`. Select the matching **recording** device in the PC game or voice application.
An empty or unavailable endpoint disables microphone forwarding. Physical speakers and default
device selection are not accepted. See [microphone and DualSense setup](host-client-features.md).

Default: empty.

```ini
microphone_sink = CABLE Input (VB-Audio Virtual Cable)
```

### adapter_name

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Select the video card you want to stream.
            @tip{To find the appropriate Windows value, follow these instructions.
            Enter the following command in command prompt or PowerShell.
            @code{}
            %ProgramFiles%\Sunshine3D\tools\dxgi-info.exe
            @endcode
            For hybrid graphics systems, DXGI reports the outputs are connected to whichever graphics
            adapter that the application is configured to use, so it's not a reliable indicator of how the
            display is physically connected.
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine 3D selects the default NVIDIA video card.</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2">@code{}
            adapter_name = NVIDIA GeForce RTX 5080
            @endcode</td>
    </tr>
</table>

### output_name

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Select the Windows display device to stream.
            @tip{During Sunshine 3D startup, the log lists the available display devices:
            @code{}
            Info: Currently available display devices:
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
            ]
            @endcode
            You need to use the `device_id` value.
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine 3D selects the default display.</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            output_name = {daeac860-f4db-5208-b1f5-cf59444fb768}
            @endcode</td>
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
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            max_bitrate = 5000
            @endcode</td>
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
        <td colspan="2">@code{}
            0
            @endcode</td>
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
            @attention{When enabled, the taskbar briefly closes and restarts. Open File Explorer windows may
            close and may not reopen automatically, and active file operations hosted by Explorer
            may be interrupted.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            off
            @endcode</td>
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

| Default | Description |
|---|---|
| `ar_glasses` | The one local display that may start 3D. Values: `off`, `ar_glasses`, `shutter_monitor`. A configuration written before this option existed that contains `local_monitor_enabled = enabled` is read as `shutter_monitor`. A chosen monitor whose settings are invalid behaves as `off`. |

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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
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

The `local_monitor_*` options below apply when `local_display_surface` is `shutter_monitor`.
The private virtual source takes the selected monitor's original desktop rectangle and primary
role, with automatic window and cursor handoff. The physical sink remains active for stereo
scanout; other monitors stay usable. See
[Local monitor 3D](sbs-local-monitor.md) for presentation, calibration, shortcuts, and lifecycle.

### local_monitor_display_id

| Default | Description |
|---|---|
| empty | Exact physical Windows monitor device path chosen in the web UI. |

### local_monitor_mode

| Default | Description |
|---|---|
| `host` | The saved **3D source** of the shutter-monitor surface: `host` converts the desktop with Host AI 3D, `game` shows the Game 3D stereo source. Switch it with **Host 3D / Game 3D** beside **Start 3D** in the web UI; the switch takes effect at once, also while 3D is running, and writes this option. |

### local_monitor_pop_strength

| Default | Description |
|---|---|
| `1.75` | The 3D strength of the shutter-monitor surface, from `1.50` to `2.50`, for Host 3D and Game 3D alike. Change it with the **3D strength** slider beside **Start 3D** in the web UI; the slider takes effect at once, also while 3D is running, and writes this option. The glasses keep their own, [local_ar_pop_strength](#local_ar_pop_strength). |

### local_monitor_emitter_port

| Default | Description |
|---|---|
| empty | Open3DOLED emitter Windows COM port, such as `COM3`. |

### local_monitor_ir_protocol

| Default | Description |
|---|---|
| `6` | Finite-window IR protocol: NVIDIA 3D Vision (`2`), Sony (`4`), Panasonic (`5`), or Panasonic custom firmware (`6`). |

### local_monitor_frame_delay_us

| Default | Description |
|---|---|
| `500` | Delay from frame sync to the shutter window. Minimum `150` µs for protocol `2`, `100` µs for `4`/`5`/`6`; maximum `32767` µs. Delay plus duration must fit the emitter timer. A window that ends after the selected eye interval is accepted only within the limit in [Local monitor 3D](sbs-local-monitor.md). |

### local_monitor_frame_duration_us

| Default | Description |
|---|---|
| `2000` | Shutter-open duration. Minimum is configured IR spacing plus `300` µs for protocol `2`, `640` µs for `4`, or `320` µs for `5`/`6`; maximum `32767` µs. Leave room for the IR pulse and scheduling margin. |

### local_monitor_signal_spacing_us

| Default | Description |
|---|---|
| `30` | IR signal spacing. Minimum `30` µs; maximum `882` µs for protocol `2`, `483` µs for `4`, or `803` µs for `5`/`6`. The longest token plus spacing must fit the pulse timer. |

### local_monitor_flip_eyes

| Default | Description |
|---|---|
| `disabled` | Swap left/right shutter assignment. Values: `enabled`, `disabled`. |

### local_monitor_eye_repeats

| Default | Description |
|---|---|
| `1` | Consecutive physical refreshes assigned to each eye, `1`–`4`. |

### local_monitor_emitter_averaging

| Default | Description |
|---|---|
| `disabled` | Use the emitter firmware's averaging mode. The emitter keeps an even shutter rhythm at the eye interval and each eye command only corrects it. Requires an eye interval of at most `65535` µs. Values: `enabled`, `disabled`. See [Local monitor 3D](sbs-local-monitor.md). |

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
        <td colspan="2">@code{}
            ipv4
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            address_family = both
            @endcode</td>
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
        <td colspan="2">@code{}
            bind_address = 192.168.1.100
            @endcode</td>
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
        <td colspan="2">@code{}
            47989
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">1029-65514</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            port = 47989
            @endcode</td>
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
        <td colspan="2">@code{}
            lan
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            origin_web_ui_allowed = lan
            @endcode</td>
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
        <td colspan="2">@code{}
            10000
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            ping_timeout = 10000
            @endcode</td>
    </tr>
</table>

### session_resume_grace

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How long, in milliseconds, to retain a session and its virtual-display device after a remote disconnect or local glasses off-head/USB disconnect. The monitor setup is restored immediately; retaining the device does not keep its Windows desktop region active. Resume reapplies the display settings before presentation restarts. A fresh connection can replace a retained session, but cannot replace an active stream or pending remote handshake. Expiry ends the retained session (and its launched remote app). See <a href="virtual-desktop.md">Display restoration</a> for the shared lifecycle. Set to 0 to terminate immediately unless an accepted remote session is still completing its RTSP/control handshake; that handoff lasts at least @code{ping_timeout}. Valid range: 0 to 600000 (10 minutes).
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            60000
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            session_resume_grace = 60000
            @endcode</td>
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
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0 (disabled), or 200-65459</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            packetsize = 1346
            @endcode</td>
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
        <td colspan="2">@code{}
            apps.json
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            file_apps = apps.json
            @endcode</td>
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
        <td colspan="2">@code{}
            sunshine_state.json
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            credentials_file = sunshine_state.json
            @endcode</td>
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
        <td colspan="2">@code{}
            sunshine.log
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            log_path = sunshine.log
            @endcode</td>
    </tr>
</table>

### pkey

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The private key used for the web UI and Artemis client pairing. For best compatibility,
            this should be an RSA-2048 private key.
            @warning{Not all Artemis clients support ECDSA keys or RSA key lengths other than 2048 bits.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            credentials/cakey.pem
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            pkey = /dir/pkey.pem
            @endcode</td>
    </tr>
</table>

### cert

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The certificate used for the web UI and Artemis client pairing. For best compatibility,
            this should have an RSA-2048 public key.
            @warning{Not all Artemis clients support ECDSA keys or RSA key lengths other than 2048 bits.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            credentials/cacert.pem
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            cert = /dir/cert.pem
            @endcode</td>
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
        <td colspan="2">@code{}
            sunshine_state.json
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            file_state = sunshine_state.json
            @endcode</td>
    </tr>
</table>

## Advanced

### fec_percentage

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Percentage of error correcting packets per data packet in each video frame.
            @warning{Higher values can correct for more network packet loss,
            but at the cost of increasing bandwidth usage.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            20
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">1-255</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            fec_percentage = 20
            @endcode</td>
    </tr>
</table>

### sbs_3d_max_encode_width

<table>
    <tr><td>Description</td><td>Cap the packed Host 3D output width. The final output also respects the selected codec's runtime NVENC width and height capabilities; Sunshine 3D fits both axes while preserving each eye's aspect to raster alignment. Packed width is a multiple of four and height is even, so each eye owns complete 4:2:0 chroma cells.</td></tr>
    <tr><td>Default</td><td><code>8192</code></td></tr>
    <tr><td>Range</td><td><code>256</code>-<code>16384</code> (rounded down to a multiple of four)</td></tr>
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
        <td colspan="2">@code{}
            1
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_preset = 1
            @endcode</td>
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
        <td colspan="2">@code{}
            quarter_res
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_twopass = quarter_res
            @endcode</td>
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
            @warning{Enabling this option may reduce performance.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_spatial_aq = disabled
            @endcode</td>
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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_hevc_unidirectional_b = enabled
            @endcode</td>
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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_split_encode = disabled
            @endcode</td>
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
            @warning{Can lead to network packet loss.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            100
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0-400</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_vbv_increase = 100
            @endcode</td>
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
            `NvEnc: frame ... exceeded the 100 ms completion wait; ... input_producer=done_by_...ms` while streaming
            a DX12 game with frame generation is consistent with that freeze: the encoder's input was ready by the
            first check, which comes only after 100 ms, so the delay was in the encoder or earlier upstream work.
            `pending_at_...ms` or `done_at_...ms` instead show upstream GPU work still running; the encoder's
            250 ms budget then starts when that work completes (2 s at most), so such a stall delays one picture
            rather than rebuilding the encoder. At the deadline, one nonblocking completion-event check preserves
            a picture that finished while the waiting thread was descheduled; an unfinished picture still times out
            within the same budget. Since 10-22 these lines end with
            `host_vram_mib={local=usage/budget nonlocal=usage}`, the host process's video memory on the encoder's
            adapter in MiB: local usage at or near its budget is the pressure this freeze needs. Disable this option
            to test it. If stalls remain, `nvenc_split_encode` isolates split-frame encoding.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_realtime_hags = enabled
            @endcode</td>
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
            @warning{Disabling this is not recommended since this can lead to significantly increased encoding latency.}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_latency_over_power = enabled
            @endcode</td>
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
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_opengl_vulkan_on_dxgi = enabled
            @endcode</td>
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
