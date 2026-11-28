/**
 * @file src/platform/windows/text_game_plane.h
 * @brief Where the text of a Game 3D text game sits in depth.
 */
#pragma once

// standard includes
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

// local includes
#include "src/generated/depth_coordinate_v2_contract.h"

namespace platf::dxgi {
  /**
   * The rule a plane of text follows over a scene, read from the one file that holds it for
   * Host 3D subtitles and for text games alike. That file is written in what HLSL and C++ have
   * in common; the names below are the shader language's own that it uses.
   */
  namespace text_plane_rule {
    using uint = std::uint32_t;
    using std::ceil;
    using std::exp;
    using std::max;
    using std::min;

    [[nodiscard]] inline float clamp(const float value, const float low, const float high) noexcept {
      return std::min(std::max(value, low), high);
    }

#define TEXT_PLANE_FUNCTION [[nodiscard]] inline
#define precise
#define V2_SUBTITLE_PLANE_MAX_TICK_GAP_MS ::models::depth_coordinate_v2::subtitle_plane_max_tick_gap_ms
#define V2_SUBTITLE_PLANE_SMOOTHING_TIME_CONSTANT_MS ::models::depth_coordinate_v2::subtitle_plane_smoothing_time_constant_ms
#define V2_SUBTITLE_PLANE_SLEW_SOURCE_PIXELS_PER_SECOND ::models::depth_coordinate_v2::subtitle_plane_slew_source_pixels_per_second
#include "src_assets/windows/assets/shaders/directx/include/text_plane_rule.hlsl"
#undef V2_SUBTITLE_PLANE_SLEW_SOURCE_PIXELS_PER_SECOND
#undef V2_SUBTITLE_PLANE_SMOOTHING_TIME_CONSTANT_MS
#undef V2_SUBTITLE_PLANE_MAX_TICK_GAP_MS
#undef precise
#undef TEXT_PLANE_FUNCTION
  }  // namespace text_plane_rule

  /**
   * The text plane of a text game, placed by that rule from the scene under the helper's text.
   * The text pass counts each texel of the text at the first level that clears the scene under
   * it; this class finds the goal in those counts and follows it.
   *
   * It differs from the Host 3D subtitle plane only in where it runs. The GPU places a subtitle
   * plane within its own frame; this one is placed from counts read back a frame or two later.
   * So text that has gone leaves the plane where it was instead of at the screen, and the first
   * frames of the next line are drawn there, which is where that line's own goal mostly is.
   */
  class text_game_plane_t {
  public:
    /// Words of counts the text pass keeps: the shader's TextGamePlaneLevels and one more.
    static constexpr std::size_t count_words = 513u;

    struct observation_t {
      std::uint64_t scope = 0u;  ///< The game and the size of its picture; another is other text.
      std::uint64_t time_us = 0u;  ///< When the observed draw was prepared.
      std::uint32_t width = 0u;  ///< Source width in pixels. The plane is in source widths.
      std::uint32_t bound_width = 0u;  ///< Width of the game's picture, which the display bound is 4% of.
      std::uint32_t content = 0u;  ///< Pixels of the game's picture.
      float limit = 0.0f;  ///< The scene's display bound: the plane comes no further forward.
      std::uint32_t covered = 0u;  ///< Texels of the text whose scene was read.
      /// For each level the texels it is the first to clear, then those that none clears.
      std::span<const std::uint32_t> first_clear;
    };

    /** Take the observation of one draw. */
    void observe(const observation_t &seen) {
      namespace rule = text_plane_rule;
      const auto last = rule::TextPlaneLastLevel(seen.bound_width);
      if (seen.width == 0u || seen.bound_width == 0u || !std::isfinite(seen.limit) || seen.limit < 0.0f ||
          last + 2u > seen.first_clear.size()) {
        return;
      }
      if (seen.covered == 0u) {
        text_gone();
        return;
      }
      // A texel conflicts with every level below the first that clears it. The goal is the
      // first level within the limits, and the bound itself where none is.
      std::uint32_t conflicts = 0u;
      for (rule::uint level = 0u; level <= last + 1u; ++level) {
        conflicts += seen.first_clear[level];
      }
      rule::uint required = last;
      bool found = false;
      for (rule::uint level = 0u; level <= last && !found; ++level) {
        conflicts -= seen.first_clear[level];
        if (rule::TextPlaneWithinBudget(conflicts, seen.covered, seen.content)) {
          required = level;
          found = true;
        }
      }
      const float goal = rule::TextPlaneLevel(required, last, seen.width, seen.limit);
      goal_ = goal;
      capped_ = !found;
      applied_ = std::min(applied_, seen.limit);
      if (!presented_ || seen.scope != scope_) {
        applied_ = goal;
      } else if (seen.time_us > time_us_) {
        const float seconds = std::min(static_cast<float>(seen.time_us - time_us_) * 1.0e-6f, rule::TextPlaneLongestTick());
        applied_ = rule::TextPlaneFollow(applied_, goal, seconds, seen.width);
      } else {
        // An observation that is not newer spends no time.
        return;
      }
      presented_ = true;
      scope_ = seen.scope;
      time_us_ = seen.time_us;
    }

    /** No text is drawn now: the next text takes its own goal at once. */
    void text_gone() noexcept {
      presented_ = false;
    }

    void reset() noexcept {
      *this = {};
    }

    /// The plane in force, in source widths in front of the screen.
    [[nodiscard]] float applied() const noexcept {
      return applied_;
    }

    /// The plane the latest observation asks for.
    [[nodiscard]] float goal() const noexcept {
      return goal_;
    }

    /// Even the scene's display bound leaves more of the text behind the scene than the limits allow.
    [[nodiscard]] bool capped() const noexcept {
      return capped_;
    }

  private:
    float applied_ = 0.0f;
    float goal_ = 0.0f;
    bool capped_ = false;
    bool presented_ = false;
    std::uint64_t scope_ = 0u;
    std::uint64_t time_us_ = 0u;
  };
}  // namespace platf::dxgi
