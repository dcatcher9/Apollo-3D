/**
 * @file src/stereo_depth.h
 * @brief The depth setting of a 3D conversion: In front of the screen and Behind it.
 *
 * Both numbers are the distance between the left and the right picture, in percent of the
 * picture's width. "In front" is about where the nearest things of a scene stand, "Behind" where its
 * far end lies. 0 and 0 is the untouched flat picture. docs/host-sbs.md owns what a picture does with
 * them; this file owns their range, their defaults and the value a running conversion follows.
 * Host AI 3D and Game 3D each have their own pair of them.
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace stereo_depth {
  /// Whose pair it is. The numbers are those of the client's 0x300E request.
  enum class mode_e : std::uint8_t {
    host = 0,  ///< Host AI 3D
    game = 1,  ///< Game 3D
  };

  inline constexpr std::array modes {mode_e::host, mode_e::game};

  /// In front alone, and both ends together. On a screen of the reference width the nearest things then
  /// stand at a seventh of its distance; much closer than that no eyes follow.
  inline constexpr double total_maximum = 12.0;
  inline constexpr double behind_maximum = 3.1;
  /// Behind the screen as long as nobody has said how wide the screen is.
  inline constexpr double behind_of_unknown_screen = 1.7;
  inline constexpr double front_initial = 5.0;
  inline constexpr double behind_initial = 0.0;
  inline constexpr double step = 0.1;
  /// Metres. Up to this width the initial depth is comfortable as it is.
  inline constexpr double reference_screen_width = 3.56;
  inline constexpr double screen_width_minimum = 0.2;
  inline constexpr double screen_width_maximum = 30.0;
  /// The distance between two eyes in percent of a screen one metre wide. A far end that lies
  /// further apart than the eyes themselves would force them to turn outwards.
  inline constexpr double eyes_on_one_metre = 6.3;

  struct setting_t {
    float front = static_cast<float>(front_initial);
    float behind = static_cast<float>(behind_initial);

    [[nodiscard]] constexpr float total() const noexcept {
      return front + behind;
    }

    [[nodiscard]] constexpr bool operator==(const setting_t &) const noexcept = default;
  };

  /// A value that arrived from outside. The limit of one screen is behind_limit(); it is a rule for
  /// what a control offers, so that a value set for a smaller screen never becomes an error.
  [[nodiscard]] constexpr bool valid(const double front, const double behind) noexcept {
    // The comparisons are false for a value that is not a number.
    return front >= 0.0 && behind >= 0.0 && behind <= behind_maximum + 1e-4 && front + behind <= total_maximum + 1e-4;
  }

  [[nodiscard]] constexpr bool valid(const setting_t &setting) noexcept {
    return valid(setting.front, setting.behind);
  }

  [[nodiscard]] constexpr bool valid_screen_width(const double metres) noexcept {
    return metres == 0.0 || (metres >= screen_width_minimum && metres <= screen_width_maximum);
  }

  /// To whole steps, as the number that reads with one decimal.
  [[nodiscard]] inline double rounded(const double percent) noexcept {
    constexpr double steps_per_percent = 1.0 / step;
    return static_cast<double>(std::lround(percent * steps_per_percent)) / steps_per_percent;
  }

  /// The furthest "Behind" a screen of this width allows, in whole steps. 0 metres: not known.
  [[nodiscard]] constexpr double behind_limit(const double screen_width_metres) noexcept {
    if (screen_width_metres <= 0.0) {
      return behind_of_unknown_screen;
    }
    const auto steps = static_cast<int>(eyes_on_one_metre / screen_width_metres / step + 1e-6);
    return std::min(behind_maximum, steps * step);
  }

  /// What a screen starts with. A wider screen needs a smaller share of its width.
  [[nodiscard]] constexpr setting_t initial_for(const double screen_width_metres) noexcept {
    if (screen_width_metres <= reference_screen_width) {
      return {};
    }
    const auto steps = static_cast<int>(front_initial * reference_screen_width / screen_width_metres / step + 0.5);
    return {static_cast<float>(steps * step), static_cast<float>(behind_initial)};
  }

  /// The value a running conversion follows. Both numbers change in one step, so a picture never
  /// combines the new one of a drag with the old other one.
  class live_t {
    static_assert(std::atomic<setting_t>::is_always_lock_free);
    std::atomic<setting_t> value_;

  public:
    explicit live_t(const setting_t setting = {}) noexcept: value_(setting) {}

    [[nodiscard]] setting_t load() const noexcept {
      return value_.load(std::memory_order_relaxed);
    }

    void store(const setting_t setting) noexcept {
      value_.store(setting, std::memory_order_relaxed);
    }
  };
}  // namespace stereo_depth
