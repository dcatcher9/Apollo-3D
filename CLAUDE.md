# Repository development guide

This file contains the repository-wide workflow for coding agents and contributors. It deliberately
does not duplicate algorithm constants, evaluator metric definitions, or user configuration; those
belong to the linked canonical documents.

## Refactoring and simplification

Judge simplification by clearer responsibilities, reduced coupling, explicit state ownership,
and reuse of authoritative logic. Code-size reduction is a desirable side effect, not the goal.
Preserve distinctions required for correctness, especially between resource availability,
source selection, and calibration. Validate existing behavior and representative failure cases
before claiming an improvement; recovering from an introduced regression is not itself evidence
that the user experience is better than the original baseline.

## Product and platform

Sunshine 3D is a Windows XR-streaming host paired with modern Moonlight 3D/Artemis clients on
Android XR. It is a hard fork of Apollo and LizardByte Sunshine. The supported product contract is
intentionally narrow:

- Windows 11 24H2 (build 26100) or later;
- native NVIDIA NVENC;
- encrypted Artemis protocol 13;
- one active remote session per host; and
- host, client, authored-SBS, local AR, and local shutter-monitor presentation modes documented in [README.md](README.md).

Internal names such as `Apollo`, `sunshine.exe`, `test_sunshine`, the CMake project FQDN, service
identifiers, and configuration paths remain for upstream and protocol compatibility.

## Build on Windows

Use MSYS2 UCRT64 and a build directory whose name starts with `cmake-build-`. Official Node.js must
be on `PATH` before CMake runs because the `web-ui` target invokes npm. Do not install MSYS2's
UCRT64 Node package; it is incompatible with the current GCC/libstdc++ combination.

From a UCRT64 shell:

```bash
export PATH="/ucrt64/bin:/c/Program Files/nodejs:$PATH"
cmake -B cmake-build-relwithdebinfo -G Ninja -S . -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTS=ON
ninja -C cmake-build-relwithdebinfo
```

Use `RelWithDebInfo` for live XR testing. An unoptimized Debug build is too slow for a meaningful
streaming test. The complete dependency and packaging instructions are in
[Building Sunshine 3D](docs/building.md).

## Tests

Build and run the native test executable:

```bash
ninja -C cmake-build-relwithdebinfo test_sunshine
cmake-build-relwithdebinfo/tests/test_sunshine.exe
```

Run a focused group with the standard GoogleTest filter:

```bash
cmake-build-relwithdebinfo/tests/test_sunshine.exe --gtest_filter=SuiteName.TestName
```

The Game 3D add-on has its [own build](tools/reshade/README.md#build) and tests; the GPU tests run alone:

```bash
ctest --test-dir cmake-build-reshade -LE gpu --output-on-failure
ctest --test-dir cmake-build-reshade -L gpu --output-on-failure
```

Unit tests are under `tests/unit`, integration tests under `tests/integration`, and shared fixtures
under `tests/fixtures`. The [joint workflow gate](docs/joint-workflow-tests.md) runs focused native,
evaluator, client packet/FEC and JVM boundary tests from both checkouts. It also documents the GPU/device
evidence it cannot replace.
Run native tests with the build directory as the working directory when they need relative `assets/`.

For evaluator commands, first select the one validated interpreter as `$SbsbenchPython` using the
[sbsbench runtime procedure](tools/sbsbench/README.md#required-evaluation-loop). Machine-specific
paths and DLL environment instructions belong to the local [AGENTS.md](AGENTS.md), when present.
Use that exact executable for tests and every stage of an evaluation:

```powershell
& $SbsbenchPython -m unittest discover -s tools/sbsbench -p "test_*.py"
```

## Host SBS changes

Read these owners before changing Host SBS:

- [Host SBS pipeline](docs/host-sbs.md) owns the live/offline geometry and HDR contract.
- [SBS 3D status and roadmap](docs/sbs-3d-roadmap.md) owns current limitations and active work.
- [sbsbench](tools/sbsbench/README.md) owns the evaluation workflow and links its non-overlapping
  [dump](tools/sbsbench/DUMP_FORMAT.md), [dataset](tools/sbsbench/DATASETS.md),
  [metric](tools/sbsbench/METRICS.md), and [oracle](tools/sbsbench/ORACLES.md) contracts.
- [Text mask model](tools/text_mask/README.md) owns the training, scoring and packaging of the
  subtitle mask network; its measured rounds are in [RESULTS.md](tools/text_mask/RESULTS.md).

The CPU warpsim and pre-V2 renderer were removed. Do not validate a shader change with a
hand-maintained replica or treat headset inspection as the regression gate.

### Required evaluation loop

Build the current binary, then capture an authenticated control with the real estimator and D3D
shaders. The V1 baseline set was retired with its renderer, so ordinary development starts with a
matched comparison rather than treating an old baseline as a verdict:

```powershell
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label control
```

Exit codes are `0` for pass, `1` for a named regression, and `2` for setup/provenance failure.
Results are written below `cmake-build-relwithdebinfo/sbs_eval/`. Capture a control before a
geometry or metric change, then bind the treatment to it with `--report-control`. Publish a new V2
baseline only when its output and scoring semantics have been inspected and justified; commit the
source, contract, clip, and baseline changes together.

Useful controlled levers are passed after `--extra`, for example:

```powershell
& $SbsbenchPython tools/sbsbench/run_eval.py --comparison-only --label front-3 --extra --depth-front 3.0
```

GPU performance comparisons require serial runs and an otherwise idle GPU so timing evidence is
uncontended. Functional GPU regressions do not require closing Sunshine or other GPU applications;
do not treat their timing output as performance evidence. Keep runs serial when they share capture
resources or test output. CPU scoring can use `--jobs`; use `--jobs 1` only when reproducing the
serial reference. Run commands from the
RelWithDebInfo build working directory when a direct harness invocation needs relative `assets/`.

For a live-only failure, capture a current **Dump 3D** package and align evidence by exact source
frame identity. Use floating-point artifacts for numeric comparisons; stretched preview PNGs are
not an absolute-depth contract. Production telemetry is nonblocking and may skip samples under
load, while offline traces may be complete.

Performance evidence comes from `diagnostics = enabled`. Live diagnostics remain bounded and do
not write per-frame JSON; the offline harness writes its explicit `sbs_perf.json` snapshot.

### Offline conversion

The Web UI conversion path uses an in-process job manager and an isolated `sunshine.exe` worker,
not Python or a separate Windows service. Its causal one-pass media, HDR, cancellation, and packaging
contract is in [Offline Host 3D conversion](docs/whole-clip-sbs-pipeline.md). There is no maintained
second whole-clip policy in `tools/sbsbench`; evaluator utilities remain diagnostics only.

## Web UI

The Vue 3/Vite sources are under `src_assets/common/assets/web`. The normal CMake build drives the
`web-ui` target. For direct iteration, use the npm scripts in `package.json`:

```bash
npm run build
npm run dev
```

Use a scoped localhost HTTP server for rendered testing. Do not ask browser automation to open
`file://` URLs.

## Code layout

- Streaming data planes: `src/stream.cpp` (sessions and capture threads) with
  `src/stream_wire.cpp`, `src/stream_control.cpp` (ENet control), `src/stream_live_mode.cpp`,
  `src/stream_media.cpp` (FEC and UDP senders) and `src/stream_platform_lifecycle.cpp`;
  `src/rtsp.cpp`, `src/video.cpp` (encode loop and encoder probing) with
  `src/video_capture_session.cpp` (capture worker), `src/video_encode_session.cpp` and the
  shared `src/video_internal.h`; `src/audio.cpp`, and `src/input.cpp`.
- HTTP, pairing, and configuration: `src/confighttp.cpp` (Web UI route table) with one
  `src/confighttp_*.cpp` per route domain and shared helpers in `src/confighttp_common.*`;
  `src/nvhttp.cpp` (GameStream endpoints) with `src/nvhttp_pairing.cpp` and
  `src/nvhttp_client_store.cpp`; `src/httpcommon.cpp`, `src/config.cpp`, and `src/crypto.cpp`.
- 3D depth setting (In front / Behind, one pair for Host 3D and one for Game 3D per screen): the
  values and their limits in `src/stereo_depth.h`; for the local displays storage and live updates
  in `src/stereo_depth_settings.*`, the API in `src/confighttp_local_display.cpp`, and the Web UI
  control in `StereoDepthControl.vue`; a headset sends its own (`src/stream_wire.cpp`).
- NVIDIA encoding: `src/nvenc/`.
- App library (`apps.json` parsing, validation and migration): `src/apps_store.cpp`.
- App and display lifecycle: `src/process.cpp`, `src/virtual_display_lifecycle.cpp`,
  `src/display_device.cpp`, `src/platform/windows/virtual_display*.cpp` (modes, HDR and desktop
  refresh rates; detach planning) with `sudovda_driver.cpp`, and the primary-display
  transaction in `src/platform/windows/primary_display*.cpp` (entry points, topology solver,
  policy manager, Win32 adapter, and recovery journal).
- Convert Video: `src/offline_sbs_job*.cpp` (job manager, its filesystem access, request checks,
  and worker supervision), `src/offline_sbs_service_owner.cpp` (the process's one service and
  its request facade), `src/offline_sbs_worker*.cpp` (worker entry, I/O, FFprobe, and FFmpeg) and the
  native pass's entry in `src/offline_sbs_pipeline.cpp` (declared in `src/offline_sbs_runner.h`);
  its frame loop is the harness's `run_core`, shared through `src/sbs_bench_harness_internal.h`.
- Web UI pages: `src_assets/common/assets/web/*.html` are thin entries that each mount one page
  component beside them (`HomePage.vue`, `ConfigPage.vue`, `AppsPage.vue`, `PinPage.vue`,
  `OfflineConversionPage.vue`, `TroubleshootingPage.vue`, `LoginPage.vue`, `WelcomePage.vue`);
  `config.html` and `troubleshooting.html` keep their page styles. Shared components are
  beside them (`PrimaryNavigation.vue`, `PrepCommands.vue`, `AuthSubmit.vue`, `OfflineNotice.vue`,
  `Game3dSetup.vue`, `LocalMonitorSession.vue`); settings tabs and their helpers are in
  `configs/` (`configs/tabs/SettingSwitchRow.vue`, `configs/settings-values.js`).
- Windows capture, input, audio, local AR, and virtual display: `src/platform/windows/`; process
  launch, user tokens and scheduling in `process_launch.cpp`, `user_token.cpp`,
  `explorer_restart.cpp`, `network_win32.cpp` and `scheduling_win32.cpp` (each with its own
  header where it has declarations; `misc.h` is the umbrella plus desktop sync and UTF-8); the
  Direct3D 11 encode device in `display_vram.cpp`, its capture backends in
  `display_vram_capture.cpp` and its shader loading in `display_vram_shaders.cpp`; Local
  AR in `ar_glasses*.cpp`; the local presenter in `local_presenter.cpp` with its shutter thread in
  `local_shutter_session.cpp`, shutter timing in `shutter_presentation_clock.h` and
  `shutter_slot_timing.h`, and the IR emitter in `open3d_emitter.*`; Dump 3D in
  `sbs_debug_dump*.cpp` and the dumps' shared PNG writer in `debug_dump_png.h`.
- Host SBS model, state, shaders, and harness: the pass shared by live Host 3D and the offline
  native pass in `src/platform/windows/host_sbs_pipeline.*`, Host 3D's authority decisions in
  `src/platform/windows/host_sbs_authority_tracker.*`, and `src/video_depth_estimator.*` (the
  check of a finished result in `src/video_depth_estimator_authentication.cpp`) with
  `src/tensorrt_engine_pool.*` and the Host 3D building blocks in `src/host_sbs/` (depth field, text mask,
  publication readback, depth timing, shader cache); `src_assets/windows/assets/shaders/directx/`, and
  `src/sbs_bench_harness.*`.
- Text protection: the mask and its spatial groups in `src/host_sbs/text_protection.h` and
  `src/host_sbs/text_groups.h`, the warmed mask context's transfer to a stream in
  `src/live_text_mask_handoff.h`, and the mask network's training tools in `tools/text_mask/`.
- Game 3D: the ReShade add-on in `tools/reshade/`, the text-game helper in `tools/text_hook/`,
  and the browser video probe in `tools/video_dom_probe/`; on the host, `src/game_stereo.h`,
  `src/game_source_tracker.h`, `src/confighttp_game3d.cpp`, and
  `src/platform/windows/game3d_*.cpp` (detection, setup, installation, text hook, dumps) with
  `game_export_pipeline.h` and `text_game_text.*`.
- DualSense: the host client in `src/platform/windows/ds5/` and the sidecar in
  `tools/sunshine-ds5-sidecar/`.
- Evaluator: `tools/sbsbench/` (`run_eval.py` with `run_eval_*.py`, metrics in `sbsbench.py` with
  `sbsbench_*.py`, dump readers in `depth_coordinate_v2_dump_contract.py` with `dump_contract_*.py`).

Product names and where each lives:

| Name in the product | What it is | Main code | Owning document |
|---|---|---|---|
| Host AI 3D (Host 3D) | The host converts a 2D picture to 3D | `host_sbs_pipeline.*`, `video_depth_estimator.*` | [docs/host-sbs.md](docs/host-sbs.md) |
| Game 3D | A game's own stereo through the ReShade add-on | `tools/reshade/`, `game3d_*.cpp` | [docs/reshade-sbs.md](docs/reshade-sbs.md) |
| Convert Video | Offline Host 3D conversion of a file | `offline_sbs_*.cpp` | [docs/whole-clip-sbs-pipeline.md](docs/whole-clip-sbs-pipeline.md) |
| Local AR | 3D on glasses connected to the host (`local_ar_mode`) | `ar_glasses*.cpp` | [docs/sbs-local-ar-glasses.md](docs/sbs-local-ar-glasses.md) |
| Local monitor 3D | 3D on a monitor with shutter glasses (`local_monitor_*`) | `local_presenter.cpp`, `local_shutter_session.cpp` | [docs/sbs-local-monitor.md](docs/sbs-local-monitor.md) |
| Moonlight 3D | The Android XR client, in its own repository | — | [README.md](README.md) |

There is no non-Windows source; CMake rejects non-Windows builds. Vendored dependencies are
submodules under `third-party/`; clone recursively.

## Conventions

- Follow `.clang-format` for C/C++, `.flake8` for Python, and `.prettierrc.json` for web assets.
- Preserve unrelated working-tree changes. Do not reset or rewrite user-owned work.
- Keep configuration, Web UI defaults, localization, generated contracts, and tests consistent.
- Update the single owning document when a contract changes; link to it instead of copying its
  thresholds or schema into another Markdown file.
- In the Game 3D contract (`docs/reshade-sbs.md`) and `tools/reshade/README.md`, write the present
  rule and its reason, without dates and without what held "until" one; history belongs to git and
  the [investigation notes](docs/game-3d-investigation-notes.md).
- This repository is GPL-3.0-only.
