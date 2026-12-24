#pragma once

// Shared control units for the session, both native producers and local UI.
// The v3 control stream uses 5% detents so the complete snapshot fits in 8 bytes.
namespace stereo_volume {
  inline constexpr int maximum = 350;
  inline constexpr int wire_step = 5;
  inline constexpr int wire_max = maximum / wire_step;
  static_assert(maximum % wire_step == 0 && wire_max <= 255);

  constexpr bool valid(int percent) noexcept {
    return percent >= 0 && percent <= maximum;
  }
}
