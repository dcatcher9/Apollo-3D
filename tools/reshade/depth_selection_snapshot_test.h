// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

// TEST ONLY C ABI. The production add-on does not export this entry point.
struct sunshine_depth_snapshot_test_result {
  static constexpr unsigned rounds = 9;
  std::uint64_t checksum = 0;
  std::uint64_t deep_value_bytes = 0, compact_value_bytes = 0;
  double deep_ns[rounds] {}, compact_ns[rounds] {};
  char error[256] {};
};

// TEST ONLY C ABI. What one draw event costs in the add-on's own handler.
struct sunshine_depth_draw_test_result {
  static constexpr unsigned rounds = 9;
  // immediate: a D3D11 immediate context, which is its own queue, so every
  // draw takes the shared state's lock. recording: a D3D12 command list or a
  // D3D11 deferred context, which takes none.
  double immediate_ns[rounds] {}, recording_ns[rounds] {};
  char error[256] {};
};
