/**
 * @file src/stereo_depth_settings.cpp
 * @brief Definitions for the running depths of the screens on this PC.
 */

// standard includes
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <mutex>
#include <utility>

// local includes
#include "config.h"
#include "logging.h"
#include "stereo_depth_settings.h"

#include "platform/windows/ar_glasses_config_store.h"

using namespace std::literals;

namespace stereo_depth_settings {
  namespace {
    /// In the order of screen_e and mode_e.
    constexpr std::array<option_names_t, screens.size()> options {{
      {{{{"local_ar_host_depth_front", "local_ar_host_depth_behind"}, {"local_ar_game_depth_front", "local_ar_game_depth_behind"}}}, "local_ar_screen_width"},
      {{{{"local_monitor_host_depth_front", "local_monitor_host_depth_behind"}, {"local_monitor_game_depth_front", "local_monitor_game_depth_behind"}}}, "local_monitor_screen_width"},
    }};

    struct state_of_screen_t {
      std::array<stereo_depth::setting_t, stereo_depth::modes.size()> depth;
      double screen_width = 0;
    };

    struct entry_t {
      state_of_screen_t state;
      std::array<std::shared_ptr<stereo_depth::live_t>, stereo_depth::modes.size()> live {
        std::make_shared<stereo_depth::live_t>(),
        std::make_shared<stereo_depth::live_t>(),
      };
      bool unsaved = false;  ///< The settings file does not hold the state yet.
    };

    template<class T>
    constexpr std::size_t index(const T screen_or_mode) {
      return static_cast<std::size_t>(screen_or_mode);
    }

    /// Both ends in whole steps. When both round up past the total, the far end gives way.
    stereo_depth::setting_t in_steps(const stereo_depth::setting_t &depth) {
      const double front = stereo_depth::rounded(depth.front);
      const double behind = std::min(stereo_depth::rounded(depth.behind), stereo_depth::rounded(stereo_depth::total_maximum - front));
      return {static_cast<float>(front), static_cast<float>(behind)};
    }

    double in_centimetres(const double metres) {
      return std::round(metres * 100.0) / 100.0;
    }

    /// A screen that allows less behind it cuts what is shown and leaves the wish alone, so a
    /// smaller screen brings the wished number back.
    stereo_depth::setting_t shown_depth(const stereo_depth::setting_t &depth, const double screen_width) {
      const auto limit = stereo_depth::rounded(stereo_depth::behind_limit(screen_width));
      return {depth.front, std::min(depth.behind, static_cast<float>(limit))};
    }

    /// What a mode has as long as nobody has set it.
    stereo_depth::setting_t initial_depth(const double screen_width) {
      return in_steps(stereo_depth::initial_for(screen_width));
    }

    void start(entry_t &entry, const screen_e screen) {
      const auto &saved = screen == screen_e::local_ar ? config::video.local_ar_depth : config::video.local_monitor_depth;
      entry.state.screen_width = in_centimetres(saved.width);
      for (const auto mode : stereo_depth::modes) {
        auto &depth = entry.state.depth[index(mode)];
        depth = saved.depth[index(mode)] ? in_steps(*saved.depth[index(mode)]) : initial_depth(entry.state.screen_width);
        entry.live[index(mode)]->store(shown_depth(depth, entry.state.screen_width));
      }
    }

    /// Guards the entries. A thread that also needs the settings file locks the file first.
    std::mutex entries_mutex;

    entry_t &entry_of(const screen_e screen) {
      static auto entries = [] {
        std::array<entry_t, screens.size()> started;
        for (const auto each : screens) {
          start(started[index(each)], each);
        }
        return started;
      }();
      return entries[index(screen)];
    }

    void save(const screen_e screen) {
      using namespace ar_glasses::internal;

      // The state is taken under the file's lock. So of two changes that are saved at the same
      // time, the newer one is what the file holds in the end.
      std::lock_guard file_lock {device_mutex};
      state_of_screen_t state;
      {
        std::lock_guard lock {entries_mutex};
        auto &entry = entry_of(screen);
        if (!std::exchange(entry.unsaved, false)) {
          return;
        }
        state = entry.state;
      }

      bool saved = false;
      if (const auto contents = read_config_file_strict()) {
        // Always all of them, also where they equal a default: what the next start of the program
        // reads is then what this one uses.
        const auto names = option_names(screen);
        auto updated = *contents;
        for (const auto mode : stereo_depth::modes) {
          const auto &[front, behind] = names.depth[index(mode)];
          updated = replace_config_value(std::move(updated), front, std::format("{:.1f}", state.depth[index(mode)].front));
          updated = replace_config_value(std::move(updated), behind, std::format("{:.1f}", state.depth[index(mode)].behind));
        }
        updated = replace_config_value(std::move(updated), names.width, std::format("{}", state.screen_width));
        saved = updated == *contents || write_config_atomically(updated);
      }
      if (!saved) {
        BOOST_LOG(warning) << "Could not save the 3D depth of the local display to the configuration file. "
                              "It is in effect until Sunshine 3D ends."sv;
        std::lock_guard lock {entries_mutex};
        entry_of(screen).unsaved = true;
      }
    }

    /// Conversions that run follow the changed state at once.
    void change(const screen_e screen, const auto &edit) {
      {
        std::lock_guard lock {entries_mutex};
        auto &entry = entry_of(screen);
        edit(entry.state);
        entry.unsaved = true;
        for (const auto mode : stereo_depth::modes) {
          auto &live = *entry.live[index(mode)];
          if (const auto depth = shown_depth(entry.state.depth[index(mode)], entry.state.screen_width); depth != live.load()) {
            live.store(depth);
            BOOST_LOG(debug) << (mode == stereo_depth::mode_e::game ? "Game 3D"sv : "Host 3D"sv) << " depth of the local display: "sv
                             << depth.front << " % in front of the screen, "sv << depth.behind << " % behind it"sv;
          }
        }
      }
      save(screen);
    }
  }  // namespace

  option_names_t option_names(const screen_e screen) {
    return options[index(screen)];
  }

  bool owns_option(const std::string_view option) {
    return std::ranges::any_of(options, [option](const option_names_t &names) {
      return option == names.width || std::ranges::any_of(names.depth, [option](const auto &depth) {
               return option == depth.front || option == depth.behind;
             });
    });
  }

  state_t current(const screen_e screen, const stereo_depth::mode_e mode) {
    std::lock_guard lock {entries_mutex};
    const auto &state = entry_of(screen).state;
    return {state.depth[index(mode)], state.screen_width};
  }

  std::shared_ptr<stereo_depth::live_t> live(const screen_e screen, const stereo_depth::mode_e mode) {
    std::lock_guard lock {entries_mutex};
    return entry_of(screen).live[index(mode)];
  }

  bool set_depth(const screen_e screen, const stereo_depth::mode_e mode, const stereo_depth::setting_t depth) {
    if (!stereo_depth::valid(depth)) {
      return false;
    }
    change(screen, [&](state_of_screen_t &state) {
      state.depth[index(mode)] = in_steps(depth);
    });
    return true;
  }

  bool set_screen_width(const screen_e screen, const double metres) {
    if (!stereo_depth::valid_screen_width(metres)) {
      return false;
    }
    change(screen, [&](state_of_screen_t &state) {
      const auto initial_before = initial_depth(state.screen_width);
      state.screen_width = in_centimetres(metres);
      std::ranges::replace(state.depth, initial_before, initial_depth(state.screen_width));
    });
    return true;
  }

#ifdef SUNSHINE_TESTS
  void reload_for_test() {
    std::lock_guard lock {entries_mutex};
    for (const auto screen : screens) {
      auto &entry = entry_of(screen);
      entry.unsaved = false;
      start(entry, screen);
    }
  }
#endif
}  // namespace stereo_depth_settings
