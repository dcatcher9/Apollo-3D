/**
 * @file src/stereo_depth_settings.h
 * @brief The running depths of the screens on this PC: one owner for the web UI and the settings file.
 *
 * AR glasses and the shutter monitor each have a depth for Host 3D and one for Game 3D. A change is
 * in effect at once, in a conversion that runs too, and is written to the settings file. A headset
 * keeps the depths of its own screen and sends them to its stream.
 */
#pragma once

// standard includes
#include <array>
#include <memory>
#include <string_view>

// local includes
#include "stereo_depth.h"

namespace stereo_depth_settings {
  enum class screen_e {
    local_ar,  ///< AR glasses connected to this PC.
    local_monitor,  ///< A monitor with shutter glasses.
  };

  inline constexpr std::array screens {screen_e::local_ar, screen_e::local_monitor};

  /// One screen's options in the settings file.
  struct option_names_t {
    struct depth_t {
      std::string_view front;  ///< Percent of the picture's width. Counts only together with behind.
      std::string_view behind;
    };

    std::array<depth_t, stereo_depth::modes.size()> depth;  ///< By stereo_depth::mode_e.
    std::string_view width;
  };

  [[nodiscard]] option_names_t option_names(screen_e screen);
  /// Whether an option of the settings file is one of the above.
  [[nodiscard]] bool owns_option(std::string_view option);

  struct state_t {
    /// What was asked for. The screen may allow less behind it: stereo_depth::behind_limit().
    stereo_depth::setting_t depth;
    double screen_width = 0;  ///< Metres; 0 = nobody has entered it.
  };

  [[nodiscard]] state_t current(screen_e screen, stereo_depth::mode_e mode);

  /// The value a conversion for this screen follows: what was asked for, cut to what the screen
  /// allows. The object is the same as long as the process runs.
  [[nodiscard]] std::shared_ptr<stereo_depth::live_t> live(screen_e screen, stereo_depth::mode_e mode);

  /// The settings file holds the change when the call returns. False, with nothing changed, for a
  /// value out of range. A change that cannot be saved is in effect all the same, and the next one
  /// saves it too.
  bool set_depth(screen_e screen, stereo_depth::mode_e mode, stereo_depth::setting_t depth);
  /// As above. A mode that stands at its default goes along when the width moves it.
  bool set_screen_width(screen_e screen, double metres);

#ifdef SUNSHINE_TESTS
  /// Start again from config::video, as the next process does.
  void reload_for_test();
#endif
}  // namespace stereo_depth_settings
