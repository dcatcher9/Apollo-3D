#pragma once

#include <bit>
#include <cmath>
#include <cstdint>

#include <src/depth_coordinate_v2.h>

namespace host_sbs_test {
  /** What include/scene_depth.hlsl makes of In front + Behind, in the same unit. */
  inline float scene_depth(const float total) {
    const float asked = total / 1.15f;
    return asked / std::hypot(1.0f, asked / 16.0f);
  }

  /** The record that the producer's passes leave for a picture of an ordinary scene. Tests that only
   * draw or authenticate use it without running the producer. */
  inline models::depth_coordinate_v2::state_words_t depth_state(
    const stereo_depth::setting_t setting = {},
    const std::uint64_t clock_us = 1u,
    const float page = 1.0f
  ) {
    namespace v2 = models::depth_coordinate_v2;
    v2::state_words_t words {};
    const auto put = [&words](const std::size_t index, const float value) {
      words[index] = std::bit_cast<std::uint32_t>(value);
    };
    words[v2::state_tag] = words[v2::state_authorised] = v2::contract_tag;
    words[v2::state_pictures] = 1u;
    words[v2::state_clock_low] = static_cast<std::uint32_t>(clock_us);
    words[v2::state_clock_high] = static_cast<std::uint32_t>(clock_us >> 32u);
    put(v2::state_far_end, 1.0f);
    put(v2::state_scale, 6.0f);
    put(v2::state_far_tail, 1.0f);
    put(v2::state_near_tail, 10.0f);
    put(v2::state_finite_share, 1.0f);
    put(v2::state_in_front, setting.front);
    put(v2::state_behind, setting.behind);
    put(v2::state_page, page);
    return words;
  }
}  // namespace host_sbs_test
