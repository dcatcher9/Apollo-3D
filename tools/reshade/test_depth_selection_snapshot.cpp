// SPDX-License-Identifier: GPL-3.0-only
#include <Windows.h>
#include "depth_selection_snapshot_test.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "Usage: reshade_depth_selection_snapshot_tests <SunshineSBSTest.addon64>\n");
    return 2;
  }
  // Load the same test add-on as the native fixtures, without AddonInit,
  // ReShade registration, a game process, device creation or GPU work.
  HMODULE addon = LoadLibraryA(argv[1]);
  if (!addon) {
    std::fprintf(stderr, "Failed to load test add-on: %lu\n", GetLastError());
    return 2;
  }
  using test_fn = BOOL (*)(unsigned, unsigned, sunshine_depth_snapshot_test_result *);
  using draw_fn = BOOL (*)(unsigned, sunshine_depth_draw_test_result *);
  const auto test = reinterpret_cast<test_fn>(GetProcAddress(addon, "SunshineDepthTestSnapshot"));
  const auto draw_events = reinterpret_cast<draw_fn>(GetProcAddress(addon, "SunshineDepthTestDrawEvents"));
  if (!test || !draw_events) {
    std::fprintf(stderr, "Test-only snapshot or draw entry point is unavailable\n");
    FreeLibrary(addon);
    return 2;
  }
  bool passed = true;
  for (const auto buffers : {0u, 1u, 16u, 64u, 256u}) {
    sunshine_depth_snapshot_test_result result;
    if (!test(buffers, 128, &result)) {
      std::fprintf(stderr, "FAIL depth selection snapshot: %s\n", result.error);
      passed = false;
      break;
    }
    std::sort(std::begin(result.deep_ns), std::end(result.deep_ns));
    std::sort(std::begin(result.compact_ns), std::end(result.compact_ns));
    std::printf("SNAPSHOT buffers=%u iterations=128 rounds=%u "
      "deep_median_ns=%.1f compact_median_ns=%.1f deep_range_ns=%.1f..%.1f compact_range_ns=%.1f..%.1f "
      "deep_value_bytes=%llu compact_value_bytes=%llu checksum=%llu\n",
      buffers, result.rounds,
      result.deep_ns[result.rounds / 2], result.compact_ns[result.rounds / 2],
      result.deep_ns[0], result.deep_ns[result.rounds - 1], result.compact_ns[0], result.compact_ns[result.rounds - 1],
      static_cast<unsigned long long>(result.deep_value_bytes), static_cast<unsigned long long>(result.compact_value_bytes),
      static_cast<unsigned long long>(result.checksum));
  }
  if (passed) {
    constexpr unsigned draws = 20000;
    sunshine_depth_draw_test_result result;
    if (draw_events(draws, &result)) {
      std::sort(std::begin(result.immediate_ns), std::end(result.immediate_ns));
      std::sort(std::begin(result.recording_ns), std::end(result.recording_ns));
      std::printf("DRAW events=%u rounds=%u immediate_median_ns=%.1f recording_median_ns=%.1f "
        "immediate_range_ns=%.1f..%.1f recording_range_ns=%.1f..%.1f\n",
        draws, result.rounds, result.immediate_ns[result.rounds / 2], result.recording_ns[result.rounds / 2],
        result.immediate_ns[0], result.immediate_ns[result.rounds - 1], result.recording_ns[0], result.recording_ns[result.rounds - 1]);
    } else {
      std::fprintf(stderr, "FAIL depth draw events: %s\n", result.error);
      passed = false;
    }
  }
  FreeLibrary(addon);
  if (!passed) return 1;
  std::puts("PASS actual depth-selector snapshot parity, independent ownership, resource lifetime/crop changes and inactive live-candidate evidence retention. "
    "CPU timing includes snapshot construction, a common checksum visit and destruction; value bytes exclude allocator/node/bucket overhead. "
    "DRAW times the add-on's draw handler alone, without ReShade or a graphics driver. No GPU or FPS measurement.");
  return 0;
}
