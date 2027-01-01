# Joint workflow tests

The local gate runs Sunshine 3D native workflow tests, the Game 3D add-on's tests, evaluator contract/provenance tests,
Moonlight 3D native packet/FEC, control, 3D depth, and stream-gamma tests, and JVM tests in sequence.
It checks connection ownership, permissions, mode transitions,
offline job/transport bounds, and capture/presentation timing without opening the host or using a
headset. Local AR lifecycle, shared local/remote scheduling ownership, immutable DDup image delivery,
and client reconnect intent/settings transitions are included.
The gate also exercises exact client Start/Resume/Replace decisions, asynchronous EGL lifecycle,
stable physical HDR targets, and shared conversion-demand and display-retirement policies. Packed chroma
regressions execute the production D3D shaders through WARP's software renderer, including transfer
order and independent eye boundaries. Shutdown coverage bounds the live-mode worker and media workers
separately, and rejects delayed watchdog callbacks after each join completes, including during app
cleanup. Retained-source tests cover WGC images without DDup content metadata. Client surface
failure tests hold renderer locks to verify that timeout recovery remains responsive. Run it with
both checkouts available and their existing build prerequisites configured:

```powershell
& tools/joint-workflow/Invoke-JointWorkflowTests.ps1 `
  -ClientRoot ../moonlight-android `
  -JavaHome 'C:\path\to\the\client-supported-jdk' `
  -SbsbenchPython 'C:\path\to\the\validated\python.exe'
```

On the development machine, use the interpreter and native runtime described in [AGENTS.md](../AGENTS.md).
The script's default interpreter is that machine's validated runtime; another machine must pass its
validated interpreter explicitly. The client owns its JDK/SDK requirements in its build guide.
The script reads Ninja, compiler and TensorRT locations from the existing host CMake cache, uses
official Windows Node, and installs nothing. It builds `sunshine` and `test_sunshine` before testing;
`-SkipBuild` is for a caller that has already built these sources. A failed stage stops the gate.
The packet test compiles the actual client ANNOUNCE writer, receive queue, AES-GCM, Reed–Solomon and depacketizer
implementations with the host's configured C compiler. It checks first, interior and final data-shard
loss at three packet sizes for HEVC and AV1 through the decoder callback.
When the client carries `video-decode.patch`, the gate runs `:app:prepareVideoDecodeCore` with
Git on PATH and compiles the same generated depacketizer as the APK, including its matching
packet tests. These check bounded catch-up after delivery gaps and recovery from overflow.
The control test compiles the production control writer, parser and callback queue through
`ControlTelemetryTest.c`, checking Game provider capability negotiation, exact mode-request bytes,
provider-status validation and delivery, and telemetry subscription bounds and coalescing.
The required `client-depth` stage runs `HostSbsDepthControlTest.c` against the client's native code:
capability gating, how far the depth goes on each host, the exact bytes of the question and of the 3D
depth, and which answers of the host it takes. The host's stage checks the same bytes from its side, the range of the depth setting, and
that it ignores the strength messages of released clients. When the
client's tracked stream-gamma core patch is present, the gate prepares it with the idempotent Gradle
task before compiling native fixtures. The gamma fixture exercises the production request writer
and acknowledgement dispatcher, including capability gating, exact bytes, and invalid proof rejection.
All native client fixtures are compiled into the evidence directory on every run, including with
`-SkipBuild`. Host stream-gamma tests execute the real HLSL through WARP and verify the default
conversion, shadow curves, reference white, and preserved neutral HDR highlights; client tests cover
desired versus proven state, reconnect, and the shared session setting.
Automatic-setting coverage checks debounce, request serialization, pane reopening, deliberate
retry, rapid mode cancellation, and ownership-bound reconnects without an Apply button.

Game 3D coverage includes host provider discovery, source revisions and presentation generations,
full-resolution SBS limits, and the ReShade receiver's resource identity, shared fences, HDR transfer,
and producer replacement. `ReShadeBridgeGpu` uses hardware D3D11 and D3D12 shared-resource support.
These functional checks do not require closing Sunshine or games; keep GPU tests that share
resources or fixtures serial. Performance measurements require an otherwise idle GPU. Unsupported
hardware or interfaces produce explicit skips in `host.xml`, not proof that those paths passed.
Where the ReShade add-on's [own build](../tools/reshade/README.md#build) exists
(`-Game3DBuildDirectory`, by default `cmake-build-reshade`), the gate builds it with
`SUNSHINE_SBS_RUNTIME_TESTS=ON` and its `game3d` stage runs `ctest -LE gpu` there: every test of the
add-on except its [GPU tests](../tools/reshade/README.md#gpu-tests), which need the graphics card to
themselves and are run by hand. Without that build the gate says that it ran none of them. It also
names each test that CTest skipped because something is missing on this computer, for example the
ReShade setup that the installer's test needs: a skipped test proves nothing.
The existing chroma tests still use software WARP. The JVM gate also includes Game transport reconnect
policy, authored Movie/Game presentation, and Game provider mode/readiness integration.

Each run writes logs, native XML, both checkout commits, runtime identity and stage exit codes below
`cmake-build-relwithdebinfo/joint-workflow-<time>/`. Client XML remains under the client's standard
`app/build/test-results/testNonRoot_gameDebugUnitTest/` directory. Uncommitted changes are included
in a local run, so commit identities alone are not a source-integrity attestation.

The optional shared-client feature check compiles the production host PCM encoder
with the actual shared common-C parser from an explicitly selected checkout. It
checks versioned capability negotiation, all stream flags, empty and maximum-size
packets, exact samples and 64-bit timing, malformed reserved fields, and copying
borrowed callback data. It needs C/C++20 compilers and CMake, with no host runtime,
GoogleTest, headset, Android SDK, or adjacent checkout requirement for ordinary
host builds:

```text
cmake -S tools/joint-workflow/client-features -B cmake-build-client-features -DCMAKE_BUILD_TYPE=Release -DCLIENT_COMMON_ROOT=/path/to/moonlight-common-c
cmake --build cmake-build-client-features
ctest --test-dir cmake-build-client-features --output-on-failure
```

`HOST_ROOT` defaults to this host checkout and can also be passed explicitly. In
the Android checkout, the shared core is at
`app/src/main/jni/moonlight-core/moonlight-common-c`. On the local Windows machine,
use the existing UCRT64 compilers and keep their runtime directory on the child
`PATH` as described in [the build guide](building.md). This source-level check does not
replace the microphone or physical DualSense acceptance procedure.

The companion Moonlight 3D repository runs two portable jobs:

- [Transport contracts](https://github.com/dcatcher9/moonlight-android/blob/moonlight-noir/.github/workflows/transport-contracts.yml)
  compiles the production ANNOUNCE/FEC/depacketizer fixture using a C compiler and OpenSSL.
- [Presentation contracts](https://github.com/dcatcher9/moonlight-android/blob/moonlight-noir/.github/workflows/presentation-contracts.yml)
  uses its existing Gradle wrapper and JDK 25 to run the production shared transaction and swap
  proof with the same JUnit tests used by the Android suite. From the client checkout, run
  `.\gradlew.bat -p tools/workflow-tests test`; see the client's
  [standalone project](https://github.com/dcatcher9/moonlight-android/blob/moonlight-noir/tools/workflow-tests/README.md).
  This build does not configure Android plugins or require Android SDK, model assets, or native libraries.

These boundary suites do not exercise Windows capture, TensorRT, NVENC, an Android compositor,
packet loss on a real network, or physical input/display transitions. Use the canonical
[Host SBS evaluation loop](../tools/sbsbench/README.md#required-evaluation-loop) and the explicit
[offline worker smoke](../tests/integration/Invoke-OfflineSbsWorkerSmoke.ps1) when those paths change;
GPU runs remain serial. Device acceptance still follows each repository's physical-test procedure.
