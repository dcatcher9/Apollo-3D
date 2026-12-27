# Game 3D setup

This is the user guide for **Game 3D**. It tells you what Game 3D is, what it needs, how to turn
it on for a game, how to check that it works, and what to do when it does not.

The rules behind every step are in the specification,
[ReShade stereo input](reshade-sbs.md). This guide links to it instead of repeating its limits,
file formats and thresholds. Developers who build or test the add-on should read the
[add-on README](../tools/reshade/README.md).

## What Game 3D is

Sunshine 3D can show a game in 3D in two ways. **Host AI 3D** estimates depth from the 2D picture.
**Game 3D** uses the game's own depth buffer instead, so the 3D picture follows the real scene.

Game 3D runs inside the game through ReShade. The Sunshine 3D add-on (`SunshineSBS.addon64`)
reads the game's depth, renders a left and a right eye, and hands the side-by-side picture to
Sunshine on the GPU. Sunshine then sends it to your headset or shows it on glasses connected to
the PC.

- The game keeps its normal resolution. You do not double the width of the game or the desktop.
- The picture on the PC monitor stays 2D. Only the stream or the glasses show 3D.
- The stream starts in 2D and switches to 3D by itself when the game's picture is ready.

When a game shows no 3D of its own, Sunshine converts its picture with Host AI 3D after a short
wait, and the game's own 3D takes over by itself when it works. This needs no setup, and nothing is
loaded into the game. See
[A game without 3D of its own](reshade-sbs.md#a-game-without-3d-of-its-own).

A 2D text game, such as a visual novel, has no depth buffer. It takes a different route; see
[Text games](#text-games).

## What you need

- A Sunshine 3D host and a client that both support Game 3D. For a headset this is Moonlight 3D.
  The general host requirements are in the [README](../README.md).
- A game that renders with Direct3D 11 or Direct3D 12. Vulkan, OpenGL, Direct3D 9 and Direct3D 10
  games are converted with Host AI 3D
  ([scene-depth selection limits](reshade-sbs.md#scene-depth-selection-limits)).
- ReShade 6.9.1 or later **with full add-on support**. Sunshine can install 6.9.1 for you, as described
  below. For a game that still has an older ReShade, see [ReShade versions](reshade-sbs.md#reshade-versions).
- The game in fullscreen or borderless fullscreen on Sunshine's virtual display. Its window must
  cover the whole display. A windowed game is not offered and cannot show 3D.
- ReShade and Sunshine on the same GPU.
- For 4K per eye, a codec and a client that can carry the double-width picture. The exact rule is
  in [Activation and recovery](reshade-sbs.md#activation-and-recovery).

No shader preset, external effect or game profile is needed.

## Turn on Game 3D for a game

### 1. Start Game 3D and the game

1. Connect with Moonlight 3D and choose **Game 3D** in the in-headset dock. For glasses connected
   to the PC, see [Local glasses](#local-glasses) instead.
2. Start the game and put it in fullscreen on the streamed display.

While Game 3D is active, the host looks at the fullscreen application on that display. When it
has seen the same game for a short time, it shows the game on the **Game 3D setup** card in the
Web UI. How detection decides is in
[Detection and the setup offer](reshade-sbs.md#detection-and-the-setup-offer).

Detection is a best guess. A fullscreen program that is not a game can appear on the card. It is
only offered. Nothing is written for it.

### 2. Answer the offer

Sunshine never writes into a game folder without your consent. A game that does not have the
add-on yet is shown as **Ready to set up**, with its name and full path.

| Your choice | What happens |
| --- | --- |
| **Install for this game** | Sunshine sets up that exact executable. |
| **Never for this game** | Sunshine does not offer or write to that path again. While no add-on runs in the game, its picture is not converted either. |
| No answer | Nothing is written. The offer stays on the card. |

- The desktop tray notification only opens the card. Clicking it installs nothing.
- Your choices are kept across host restarts.
- A game update makes setup ask again, because the confirmation belongs to the unchanged file.
- To change a **Never** answer, choose **Set up this game** on the card.

The full rules, including where choices are stored, are in
[Consent and remembered choices](reshade-sbs.md#consent-and-remembered-choices).

### 3. What Sunshine installs

What happens after **Install for this game** depends on the game folder.

**The folder has no ReShade.** Sunshine downloads the official ReShade build, checks it, and puts
its runtime and the Sunshine add-on beside the game executable. The download is cached and reused
for other games. If a step fails, Sunshine removes what it created, so no bare ReShade is left
behind. Some folders stop setup before anything is written, for example a folder that already has
another graphics proxy DLL. The card then shows a message. A mod or script loader such as
`version.dll` or `winmm.dll` does not stop setup: the file stays as it is, and the offer names it.
If the game does not start with both, delete `dxgi.dll` and `ReShade.ini` from the folder. See
[Confirmed setup of a folder without ReShade](reshade-sbs.md#confirmed-setup-of-a-folder-without-reshade).

**The folder already has ReShade.** Sunshine installs only its add-on. It never creates a proxy
DLL there. It turns off ReShade's own Generic Depth add-on, turns on Game 3D, and keeps the files
it changes in a `Sunshine3D-backups` folder in the game folder. A ReShade older than 6.8.0 cannot
load the add-on, so nothing is installed beside it. Sunshine does not update ReShade itself: see
[ReShade versions](reshade-sbs.md#reshade-versions). See also
[Confirmed setup of a folder with ReShade](reshade-sbs.md#confirmed-setup-of-a-folder-with-reshade).

**The add-on is already installed.** Sunshine keeps it matched to the host without asking again.
A game you declined is not updated.

### 4. Restart the game

Sunshine can install new files while the game is open. They load the next time the game starts.
Sunshine never loads ReShade into a running game and never replaces a DLL that is in use. An
update of an existing add-on waits until the game exits.

The card shows the progress, **next-launch readiness** or a failure you can act on. See
[Pending work and the overview card](reshade-sbs.md#pending-work-and-the-overview-card).

### Games with kernel anti-cheat

Sunshine does not offer and does not install ReShade for a game whose folder shows a kernel
anti-cheat. The card shows **Not offered** and names what it found.

- The check covers the game folder and a few parent folders, so a marker in a shared parent
  folder can also block setup.
- The check guards only the ReShade runtime that Sunshine would create. If you installed ReShade
  in that folder yourself, Sunshine still installs and updates its add-on there.
- Manual setup remains possible.

The list of markers and the exact folders are in
[Kernel anti-cheat refusal](reshade-sbs.md#kernel-anti-cheat-refusal).

## Manual setup

Use manual setup when the card cannot set up the game, or when you build the add-on yourself.

1. Install ReShade 6.9.1 or later with full add-on support for the game's executable. Close the game.
2. Run the add-on package's `install.ps1` with `-GameExecutable <game.exe>`.
3. Start the game in fullscreen on Sunshine's virtual display at its normal resolution.
4. Choose **Game 3D** on the client.

A `ReShade.ini` whose add-on or preset path uses environment variables always needs manual setup.

The complete steps and the installer's options are in
[Manual setup and presentation requirements](reshade-sbs.md#manual-setup-and-presentation-requirements)
and in the add-on README's [Install and enable](../tools/reshade/README.md#install-and-enable).

## Local glasses

For glasses connected to the PC, keep the usual Sunshine local AR setup and the glasses' hardware
3D display mode. In the Web UI, choose **Game 3D** with the switch beside **Start 3D**. It takes
effect at once. This switch selects only the source for the glasses. See
[Local AR glasses](sbs-local-ar-glasses.md).

## The in-game panel

Open the ReShade overlay in the game and go to **Add-ons → Sunshine 3D**. The overlay appears in
both eyes, so you can adjust the picture while you look at it.

| Control | Use |
| --- | --- |
| **Enable Game 3D** | Turns the 3D export on or off for this game. |
| **3D strength** | Sets how strong the depth effect is. |
| **UI protection** | **Auto**, **On** or **Off**. Auto is the default and keeps the HUD and menus readable. |
| **Reset** | Returns one control to its default. |
| **Forget** | Clears the UI sources that Auto accepted for this game. |

- **Status** shows the output state, UI detection, Frame Generation, the depth source and how
  fresh the depth is.
- **Troubleshooting** holds **Depth view**, **UI mask source** and the **Diagnostics** switch.
- **Calibration** shows the conversion and the current and target gain.

Depth setup is always automatic. There is no manual mode, no buffer list and no game profile.
Your changes are saved automatically for that game.

## Check that it works

1. **The card.** The **Game 3D setup** card shows next-launch readiness and no failure message.
2. **The panel.** After a restart of the game, **ReShade → Add-ons → Sunshine 3D** exists. If it
   is missing, check that this ReShade is 6.9.1 or later and has full add-on support.
3. **Status.** The **Status** tab shows an active output and a depth source. The **Depth** row
   names the source: **Streamline** or **NGX** (provided by the game) or **Generic** (fallback).
4. **Depth view.** In **Troubleshooting**, turn on **Depth view**. You should see the shape of the
   scene. A white field, stripes or dots mean the selected buffer is not scene depth; see
   [Selecting scene depth](reshade-sbs.md#selecting-scene-depth). Turn the view off again.
5. **The picture.** The headset or the glasses show depth, and the HUD stays readable.

The stream stays 2D until the first valid picture arrives. This is normal at the title screen and
on loading screens, which may have no scene depth yet. If it lasts longer, you see Host AI 3D until
the game's own 3D is there.

## Common problems

### The game is not on the card

- Game 3D must be active on the client. The host looks for games only then.
- The game must be fullscreen and cover the whole selected display. Windowed games are not offered.
- Launchers, browsers, media players and similar programs are never offered.
- A game you answered with **Never for this game** is not offered again. Choose **Set up this
  game** to change that.

### The card says Not offered

The folder shows a kernel anti-cheat. See [Games with kernel anti-cheat](#games-with-kernel-anti-cheat).

### Setup stops with a message

Setup stops before it writes when the folder has something it cannot safely change, such as
another graphics proxy or an unclear ReShade configuration. Read the message on the card. A
failed confirmed installation is tried again at the game's next launch. The causes are listed in
[Confirmed setup of a folder without ReShade](reshade-sbs.md#confirmed-setup-of-a-folder-without-reshade).

Sunshine knows a ReShade only in the game folder and under a name that the game itself loads, such
as `dxgi.dll`. When another tool loads it (OptiScaler, Special K or an ASI loader), install the
add-on by hand with `install.ps1` ([Manual setup](#manual-setup)), and again after each Sunshine
update. When `ReShade.ini` names another folder as `BasePath`, copy `SunshineSBS.addon64` into the
add-on folder of that ReShade instead.

### The game is set up but shows no 3D of its own

The picture is 2D at first and Host AI 3D after a short wait. The card then says why. It stays 2D
while the panel has Game 3D off or strength 0, while the game does not fill the streamed display,
and when the game runs on another GPU than Sunshine.

- Restart the game. New files load only at the next launch.
- Look at the card while the game runs. **Add-on not loaded** means that ReShade keeps the add-on
  out or does not run in this game.
- Open the ReShade panel. If **Sunshine 3D** is listed under **Add-ons** without a check mark, tick
  it and restart the game. If it is missing there, this ReShade has no full add-on support.
- Check that **Enable Game 3D** is on and that strength is not zero.
- Check that the game is fullscreen on the streamed display and uses the same GPU as Sunshine.
- Alt-Tab, a resolution change or leaving the game shows the desktop in both eyes for a moment.
  3D returns when the game is in front again.
- Read the **Status** tab. It names the reason when depth or output is not available.
- A ReShade older than 6.9.1 can cost a game its own 3D, and Sunshine does not update it. The card
  names its version and shows the command that does: see
  [ReShade versions](reshade-sbs.md#reshade-versions).

### Windows display scaling

With display scaling above 100% a game that is not DPI aware can render at a smaller size than
the display. The panel then shows an orange warning. Set scaling to 100% for that display, or set
the game executable's high-DPI override to **Application**, and restart the game. See step 3 of
[Manual setup and presentation requirements](reshade-sbs.md#manual-setup-and-presentation-requirements).

### The HUD or menus float at the wrong depth

- Leave **UI protection** on **Auto**. It learns the game's UI source while you play and
  remembers it for the next session.
- The **Status** tab shows an amber warning when no UI mask is available in the current game mode.
  It can suggest HDR output or Frame Generation when the evidence points there. Sunshine never
  changes a game setting by itself.
- If Auto learned a wrong source, press **Forget**.

The rules are in [UI protection](reshade-sbs.md#ui-protection).

### Depth is wrong, flat or missing

- The **Depth** row shows **Generic** with a warning when the game provides no depth through
  Streamline or NGX. Generic depth is the fallback and has known limits.
- When Host AI 3D takes over after a short wait, the add-on shows no 3D of this game. If it is a
  DirectX 12 game that offers DLSS, switch DLSS on: the add-on can then use the game's depth.
- When the panel suggests it, try the game's **Frame Generation** setting. Some games provide
  camera data only with it. DLSS Super Resolution can stay on.
- The cases that have no remedy are listed in
  [Scene-depth selection limits](reshade-sbs.md#scene-depth-selection-limits).

### Frame Generation

Every Frame Generation multiplier is supported. The **Status** tab shows the multiplier the game
requests. See [Frame Generation status](reshade-sbs.md#frame-generation-status).

### The picture has the wrong shape or is refused

The game need not run at the stream's resolution: Sunshine scales its picture, and shows it between
black bars when the aspect ratio differs. The sharpest picture comes from a game at the stream's
resolution. The stream stays 2D when the picture would fill less than half of an eye's width or
height, and when the codec or the client cannot carry twice the stream's width. A game whose picture
has a side longer than 3840 pixels shows no 3D of its own. Then choose another game resolution, a
lower stream resolution or another codec. See
[Source resolution and aspect fit](reshade-sbs.md#source-resolution-and-aspect-fit) and
[Activation and recovery](reshade-sbs.md#activation-and-recovery).

### Colors look wrong in HDR

Keep the game's HDR setting as you want it. The add-on declares the game's real color space, and
Sunshine converts it for the stream or the glasses. See [Color and HDR](reshade-sbs.md#color-and-hdr).

### Report a problem

Use the client's **Dump 3D** action while the problem is on screen. It saves a package for that
frame ([Dump 3D diagnostics](reshade-sbs.md#dump-3d-diagnostics)). For a new game, the
[first-run report](../tools/reshade/README.md#first-run-of-a-new-game) reads the game's
`ReShade.log` and lists what passed and what did not.

## Text games

A 2D text game cannot use the add-on. Game 3D still handles it: after you confirm the game on the
same **Game 3D setup** card, the host converts its picture and keeps the game's own text
readable. Nothing is loaded and nothing is converted before you confirm. A 2D game that the
detection rules do not recognise can be chosen by the owner. If the card takes a 64-bit 3D game for
a text game, install the add-on with the commands under **Manual setup** on the card; from its next
launch the game is an add-on game. See [Text games](reshade-sbs.md#text-games).

## Updates

An installed add-on is kept matched to the host. When Sunshine starts, it replaces the add-on of
the closed games it has seen before; otherwise it replaces it after the game exits. It keeps the
previous DLL as a backup. Updating the add-on always needs a game restart.

## Turn it off or remove it

**Turn it off for one session.** Turn off **Enable Game 3D** in the panel, or choose another mode
on the client. With Game 3D off in the panel, nothing is exported.

**Stop the offer for a game.** Choose **Never for this game** on the card. A declined game is
neither offered, written nor updated, and its picture is not converted while no add-on runs in it.

**Remove the files.** The specification describes no uninstall command for a game folder. What setup wrote is
described in the specification: the ReShade runtime and `ReShade.ini` (only in a folder that had
no ReShade), the add-on with its license, a preset, `ReShade.log`, and the `Sunshine3D-backups`
folder with the files it replaced. After you remove ReShade or the add-on from a game folder,
Sunshine does not reinstall it by itself. The game is offered on the card again, and you can answer
**Never for this game**.

## Where to read more

| Topic | Document |
| --- | --- |
| Present rules of Game 3D | [ReShade stereo input](reshade-sbs.md) |
| Dated history and per-game investigations | [Game 3D investigation notes](game-3d-investigation-notes.md) |
| Building and testing the add-on, first run of a new game | [Add-on README](../tools/reshade/README.md) |
| Host settings | [Configuration reference](configuration.md) |
| General problems | [Troubleshooting](troubleshooting.md) |
