/**
 * @file tests/unit/test_stereo_depth.cpp
 * @brief The 3D depth: its range, the settings of the screens on this PC with their file and their
 * web interface, and the client's control requests for its own depths and for Focus.
 */
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <winsock2.h>

// Keep Boost.Asio/Winsock2 ahead of the Windows headers stream.h brings in.
// clang-format off
#include <src/stream.h>
// clang-format on

#include <src/config.h>
#include <src/confighttp_routes.h>
#include <src/platform/windows/ar_glasses.h>
#include <src/platform/windows/ar_glasses_requests.h>
#include <src/platform/windows/misc.h>
#include <src/rtsp.h>
#include <src/stereo_depth.h>
#include <src/stereo_depth_settings.h>
#include <src/utility.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

using stereo_depth::mode_e;
using stereo_depth_settings::screen_e;

namespace stereo_depth {
  void PrintTo(const setting_t &setting, std::ostream *output) {
    *output << setting.front << " in front, " << setting.behind << " behind";
  }
}  // namespace stereo_depth

namespace {
  constexpr double not_a_number = std::numeric_limits<double>::quiet_NaN();
  constexpr double infinite = std::numeric_limits<double>::infinity();

  std::string depth_request(const unsigned front, const unsigned behind, const std::uint8_t mode = 0, const std::uint8_t version = 4) {
    std::string body {static_cast<char>(version), static_cast<char>(mode)};
    for (const auto value : {front, behind}) {
      body.push_back(static_cast<char>(value & 0xFF));
      body.push_back(static_cast<char>(value >> 8));
    }
    return body;
  }

  /** The program with a settings file of its own. */
  class StereoDepthSettings: public testing::Test {
  protected:
    void SetUp() override {
      path_ = std::filesystem::temp_directory_path() / std::format("sunshine3d-stereo-depth-{}.conf", GetCurrentProcessId());
      previous_file_ = std::exchange(config::sunshine.config_file, platf::to_utf8(path_.native()));
      start_with("");
    }

    void TearDown() override {
      start_with("");
      config::sunshine.config_file = previous_file_;
      std::error_code error;
      std::filesystem::remove(path_, error);
      EXPECT_FALSE(error) << error.message();
    }

    void start_with(const std::string_view contents) {
      {
        std::ofstream output(path_, std::ios::binary | std::ios::trunc);
        output << contents;
        ASSERT_TRUE(output.good());
      }
      start();
    }

    /** What a start of the program reads from the file as it is. */
    void start() {
      auto options = config::parse_config(file());
      config::video.local_ar_depth = config::parse_screen_depth(options, screen_e::local_ar);
      config::video.local_monitor_depth = config::parse_screen_depth(options, screen_e::local_monitor);
      stereo_depth_settings::reload_for_test();
    }

    std::string file() const {
      std::ifstream input(path_, std::ios::binary);
      return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }

    /** All a screen has in the file. */
    static std::string lines(const std::string_view screen, const std::string_view host, const std::string_view game, const std::string_view width) {
      const auto depth = [&](const std::string_view mode, const std::string_view numbers) {
        const auto space = numbers.find(' ');
        return std::format("{0}_{1}_depth_front = {2}\n{0}_{1}_depth_behind = {3}\n", screen, mode, numbers.substr(0, space), numbers.substr(space + 1));
      };
      return depth("host", host) + depth("game", game) + std::format("{}_screen_width = {}\n", screen, width);
    }

    static stereo_depth::setting_t wish(const screen_e screen, const mode_e mode) {
      return stereo_depth_settings::current(screen, mode).depth;
    }

    static stereo_depth::setting_t shown(const screen_e screen, const mode_e mode) {
      return stereo_depth_settings::live(screen, mode)->load();
    }

    std::filesystem::path path_;

  private:
    std::string previous_file_;
  };
}  // namespace

TEST(FocusRequest, StatusRequiresMatchingRouteGenerationAndDraw) {
  config::focus_control_t state;
  state.publish(42, 1, config::focus_control_t::off);
  state.requested.store(1);
  EXPECT_EQ(state.status(42, 1), config::focus_control_t::pending);
  state.publish(42, 1, config::focus_control_t::applied);
  EXPECT_EQ(state.status(42, 1), config::focus_control_t::applied);
  EXPECT_EQ(state.status(43, 1), config::focus_control_t::unavailable);
  EXPECT_EQ(state.status(42, 3), config::focus_control_t::unavailable);
  state.publish(42, 3, config::focus_control_t::unavailable);
  EXPECT_EQ(state.status(42, 3), config::focus_control_t::unavailable);
  const auto query = stream::decode_focus_v2(std::string {2, 2, 3, 1});
  ASSERT_TRUE(query);
  EXPECT_EQ(query->sequence, 259);
  EXPECT_FALSE(stream::decode_focus_v2(std::string {2, 3, 1, 0}));
  EXPECT_FALSE(stream::decode_focus_v2(std::string {2, 1, 0, 0}));
}

TEST(FocusRequest, OnlyAcceptsV1ModesAndZeroReservedBytes) {
  for (unsigned i = 0; i < 256; ++i) {
    const std::string body {1, static_cast<char>(i), 0, 0};
    const auto decoded = stream::decode_focus_payload(body);
    ASSERT_EQ(decoded.has_value(), i < 2);
    if (decoded) {
      EXPECT_EQ(*decoded, i);
    }
  }
  EXPECT_FALSE(stream::decode_focus_payload(""));
  EXPECT_FALSE(stream::decode_focus_payload(std::string(5, 0)));
  EXPECT_FALSE(stream::decode_focus_payload(std::string {2, 1, 0, 0}));
  EXPECT_FALSE(stream::decode_focus_payload(std::string {1, 1, 1, 0}));
  EXPECT_FALSE(stream::decode_focus_payload(std::string {1, 1, 0, 1}));
}

TEST(StereoDepthRequest, CarriesTenthsOfAPercent) {
  stream::host_sbs_depth_request_t request {};
  for (unsigned front = 0; front <= 122; ++front) {
    for (unsigned behind = 0; behind <= 33; ++behind) {
      const bool valid = behind <= 31 && front + behind <= 120;
      ASSERT_EQ(stream::decode_host_sbs_depth_payload(depth_request(front, behind), request), valid ? stream::host_sbs_depth_decode_e::ok : stream::host_sbs_depth_decode_e::invalid)
        << front << ", " << behind;
      if (valid) {
        EXPECT_FLOAT_EQ(request.depth.front, front / 10.0f);
        EXPECT_FLOAT_EQ(request.depth.behind, behind / 10.0f);
      }
    }
  }
  // What the session description announces is exactly how far a request goes.
  EXPECT_EQ(stream::HOST_SBS_DEPTH_TOTAL_MAX, 120);
  EXPECT_EQ(stream::decode_host_sbs_depth_payload(depth_request(stream::HOST_SBS_DEPTH_TOTAL_MAX, 0), request), stream::host_sbs_depth_decode_e::ok);
  EXPECT_EQ(stream::decode_host_sbs_depth_payload(depth_request(stream::HOST_SBS_DEPTH_TOTAL_MAX + 1, 0), request), stream::host_sbs_depth_decode_e::invalid);
  // Both bytes of a number count.
  EXPECT_EQ(stream::decode_host_sbs_depth_payload(depth_request(256, 0), request), stream::host_sbs_depth_decode_e::invalid);
  EXPECT_EQ(stream::decode_host_sbs_depth_payload(depth_request(0, 256), request), stream::host_sbs_depth_decode_e::invalid);
}

TEST(StereoDepthRequest, ReadsTheBytesOfTheClient) {
  struct row_t {
    std::string bytes;
    mode_e mode;
    stereo_depth::setting_t depth;
  };

  // HostSbsDepthControlTest.c of the client has the same rows.
  for (const auto &[bytes, mode, depth] : {
         row_t {{4, 0, 50, 0, 0, 0}, mode_e::host, {5.0f, 0.0f}},
         row_t {{4, 0, 63, 0, 17, 0}, mode_e::host, {6.3f, 1.7f}},
         row_t {{4, 0, 120, 0, 0, 0}, mode_e::host, {12.0f, 0.0f}},
         row_t {{4, 1, 49, 0, 31, 0}, mode_e::game, {4.9f, 3.1f}},
         row_t {{4, 0, 0, 0, 0, 0}, mode_e::host, {0.0f, 0.0f}},
       }) {
    SCOPED_TRACE(testing::PrintToString(depth));
    stream::host_sbs_depth_request_t request {mode == mode_e::host ? mode_e::game : mode_e::host, {1.0f, 1.0f}};
    ASSERT_EQ(stream::decode_host_sbs_depth_payload(bytes, request), stream::host_sbs_depth_decode_e::ok);
    EXPECT_EQ(request.mode, mode);
    EXPECT_EQ(request.depth, depth);
  }
}

TEST(StereoDepthRequest, IgnoresEarlierVersionsAndRefusesEveryOtherShape) {
  constexpr stereo_depth::setting_t untouched {1.0f, 1.0f};
  stream::host_sbs_depth_request_t request {mode_e::game, untouched};
  for (unsigned version = 0; version < 256; ++version) {
    if (version == 4) {
      continue;
    }
    const auto expected = version >= 1 && version < 4 ? stream::host_sbs_depth_decode_e::ignored : stream::host_sbs_depth_decode_e::invalid;
    EXPECT_EQ(stream::decode_host_sbs_depth_payload(depth_request(50, 0, 0, static_cast<std::uint8_t>(version)), request), expected) << version;
  }
  // The strength 2.0 of a client that knows version 1.
  EXPECT_EQ(stream::decode_host_sbs_depth_payload(std::string {1, 0, 0, 0, 0, 0, 0, '\x40'}, request), stream::host_sbs_depth_decode_e::ignored);
  // There is no third mode.
  for (unsigned mode = 2; mode < 256; ++mode) {
    EXPECT_EQ(stream::decode_host_sbs_depth_payload(depth_request(50, 0, static_cast<std::uint8_t>(mode)), request), stream::host_sbs_depth_decode_e::invalid) << mode;
  }
  for (std::size_t size = 0; size <= 16; ++size) {
    if (size == stream::HOST_SBS_DEPTH_PAYLOAD_SIZE) {
      continue;
    }
    auto body = depth_request(50, 0);
    body.resize(size, '\0');
    EXPECT_EQ(stream::decode_host_sbs_depth_payload(body, request), stream::host_sbs_depth_decode_e::invalid) << size;
  }
  EXPECT_EQ(request.mode, mode_e::game);
  EXPECT_EQ(request.depth, untouched);
}

TEST(StereoDepthRequest, AStreamStartsWithTheDefaultAndFollowsItsOwnClientInEveryMode) {
  const auto new_session = [] {
    stream::config_t stream_config {};
    rtsp_stream::launch_session_t launch {};
    launch.perm = crypto::PERM::_default;
    launch.gcm_key.resize(16);
    launch.iv.resize(16);
    return stream::session::alloc(stream_config, launch);
  };
  const auto session = new_session();
  const auto other = new_session();
  auto &monitor = stream::session::monitor_config_for_test(*session);
  const auto live = monitor.sbs_config.live_depth;
  const auto live_game = monitor.sbs_config.live_game_depth;
  const auto &other_config = stream::session::monitor_config_for_test(*other).sbs_config;
  ASSERT_TRUE(live && live_game && other_config.live_depth && other_config.live_game_depth);
  EXPECT_EQ(live->load(), stereo_depth::setting_t {});
  EXPECT_EQ(live_game->load(), stereo_depth::setting_t {});
  unsigned wakes = 0;
  monitor.encode_wake->install([&] {
    ++wakes;
  });

  stream::session::receive_host_sbs_depth(*session, depth_request(63, 17));
  EXPECT_EQ(live->load(), (stereo_depth::setting_t {6.3f, 1.7f}));
  EXPECT_EQ(live_game->load(), stereo_depth::setting_t {});
  EXPECT_EQ(wakes, 1u);
  // The picture stays the same: the same depth, one that is out of range, and an earlier version.
  for (const auto &body : {depth_request(63, 17), depth_request(121, 0), depth_request(20, 0, 0, 3), std::string {}}) {
    stream::session::receive_host_sbs_depth(*session, body);
  }
  EXPECT_EQ(live->load(), (stereo_depth::setting_t {6.3f, 1.7f}));
  EXPECT_EQ(wakes, 1u);
  stream::session::receive_host_sbs_depth(*session, depth_request(0, 0, 1));
  EXPECT_EQ(live->load(), (stereo_depth::setting_t {6.3f, 1.7f}));
  EXPECT_EQ(live_game->load(), (stereo_depth::setting_t {0.0f, 0.0f}));
  EXPECT_EQ(wakes, 2u);
  EXPECT_EQ(monitor.sbs_config.live_depth, live);
  EXPECT_EQ(monitor.sbs_config.live_game_depth, live_game);
  EXPECT_EQ(other_config.live_depth->load(), stereo_depth::setting_t {});
  EXPECT_EQ(other_config.live_game_depth->load(), stereo_depth::setting_t {});
}

TEST(StereoDepthRange, HasOneTotalForBothEndsAndALimitBehind) {
  EXPECT_EQ(stereo_depth::setting_t {}, (stereo_depth::setting_t {5.0f, 0.0f}));
  for (const auto &[front, behind] : {std::pair {0.0, 0.0}, {5.0, 0.0}, {12.0, 0.0}, {8.9, 3.1}, {0.0, 3.1}}) {
    EXPECT_TRUE(stereo_depth::valid(front, behind)) << front << ", " << behind;
    EXPECT_TRUE(stereo_depth::valid(stereo_depth::setting_t {static_cast<float>(front), static_cast<float>(behind)})) << front << ", " << behind;
  }
  for (const auto &[front, behind] : {std::pair {-0.1, 0.0}, {0.0, -0.1}, {12.1, 0.0}, {0.0, 3.2}, {9.0, 3.1}, {not_a_number, 0.0}, {0.0, not_a_number}, {infinite, 0.0}, {0.0, infinite}, {-infinite, 0.0}}) {
    EXPECT_FALSE(stereo_depth::valid(front, behind)) << front << ", " << behind;
  }
  for (const double width : {0.0, 0.2, 3.56, 30.0}) {
    EXPECT_TRUE(stereo_depth::valid_screen_width(width)) << width;
  }
  for (const double width : {-1.0, 0.1, 30.1, not_a_number, infinite}) {
    EXPECT_FALSE(stereo_depth::valid_screen_width(width)) << width;
  }
}

TEST(StereoDepthRange, AWiderScreenAllowsLessBehindItAndStartsWithLessInFront) {
  struct case_t {
    double width;
    double behind_limit;
    double front;
  };

  // The eyes are 6.3 cm apart: on a screen 2.4 m wide that is 2.625 percent.
  for (const auto &[width, behind_limit, front] : {case_t {0.0, 1.7, 5.0}, {0.6, 3.1, 5.0}, {2.0, 3.1, 5.0}, {2.4, 2.6, 5.0}, {3.56, 1.7, 5.0}, {4.5, 1.4, 4.0}, {10.0, 0.6, 1.8}}) {
    SCOPED_TRACE(width);
    EXPECT_NEAR(stereo_depth::behind_limit(width), behind_limit, 1e-9);
    EXPECT_FLOAT_EQ(stereo_depth::initial_for(width).front, static_cast<float>(front));
    EXPECT_EQ(stereo_depth::initial_for(width).behind, 0.0f);
  }
}

TEST_F(StereoDepthSettings, OwnsEveryOptionOfItsScreensAndNoOther) {
  for (const auto screen : stereo_depth_settings::screens) {
    const auto options = stereo_depth_settings::option_names(screen);
    EXPECT_TRUE(stereo_depth_settings::owns_option(options.width)) << options.width;
    for (const auto &[front, behind] : options.depth) {
      EXPECT_TRUE(stereo_depth_settings::owns_option(front)) << front;
      EXPECT_TRUE(stereo_depth_settings::owns_option(behind)) << behind;
    }
  }
  for (const std::string_view other : {"", "local_ar", "local_ar_mode", "local_ar_pop_strength", "local_ar_depth_front"}) {
    EXPECT_FALSE(stereo_depth_settings::owns_option(other)) << other;
  }
}

TEST_F(StereoDepthSettings, StartsWithTheFileOrWithWhatTheScreenNeeds) {
  for (const auto screen : stereo_depth_settings::screens) {
    for (const auto mode : stereo_depth::modes) {
      EXPECT_EQ(wish(screen, mode), stereo_depth::setting_t {});
      EXPECT_EQ(stereo_depth_settings::current(screen, mode).screen_width, 0.0);
      EXPECT_EQ(shown(screen, mode), stereo_depth::setting_t {});
    }
  }

  start_with("local_ar_host_depth_front = 4.5\nlocal_ar_host_depth_behind = 2.5\nlocal_ar_screen_width = 2.4\n"
             "local_monitor_game_depth_front = 3.0\nlocal_monitor_game_depth_behind = 1.0\nlocal_monitor_screen_width = 4.5\n");
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.5f, 2.5f}));
  EXPECT_EQ(shown(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.5f, 2.5f}));
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::game), stereo_depth::setting_t {});
  EXPECT_EQ(stereo_depth_settings::current(screen_e::local_ar, mode_e::game).screen_width, 2.4);
  EXPECT_EQ(wish(screen_e::local_monitor, mode_e::host), (stereo_depth::setting_t {4.0f, 0.0f}));
  EXPECT_EQ(wish(screen_e::local_monitor, mode_e::game), (stereo_depth::setting_t {3.0f, 1.0f}));

  // One end alone does not count, and the two modes do not complete each other.
  start_with("local_monitor_host_depth_front = 6.0\nlocal_monitor_game_depth_behind = 1.0\n");
  EXPECT_EQ(wish(screen_e::local_monitor, mode_e::host), stereo_depth::setting_t {});
  EXPECT_EQ(wish(screen_e::local_monitor, mode_e::game), stereo_depth::setting_t {});
}

TEST_F(StereoDepthSettings, AChangeIsInEffectAtOnceInItsModeAloneAndAfterTheNextStart) {
  const auto live = stereo_depth_settings::live(screen_e::local_ar, mode_e::host);
  EXPECT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {4.5f, 1.0f}));
  EXPECT_EQ(live->load(), (stereo_depth::setting_t {4.5f, 1.0f}));
  EXPECT_EQ(stereo_depth_settings::live(screen_e::local_ar, mode_e::host), live);
  EXPECT_EQ(shown(screen_e::local_ar, mode_e::game), stereo_depth::setting_t {});
  EXPECT_EQ(file(), lines("local_ar", "4.5 1.0", "5.0 0.0", "0"));

  EXPECT_TRUE(stereo_depth_settings::set_depth(screen_e::local_monitor, mode_e::game, {6.0f, 1.5f}));
  EXPECT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_monitor, 0.605));
  const auto saved = lines("local_ar", "4.5 1.0", "5.0 0.0", "0") + lines("local_monitor", "5.0 0.0", "6.0 1.5", "0.61");
  EXPECT_EQ(file(), saved);

  start();
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.5f, 1.0f}));
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::game), stereo_depth::setting_t {});
  EXPECT_EQ(wish(screen_e::local_monitor, mode_e::host), stereo_depth::setting_t {});
  EXPECT_EQ(wish(screen_e::local_monitor, mode_e::game), (stereo_depth::setting_t {6.0f, 1.5f}));
  EXPECT_EQ(stereo_depth_settings::current(screen_e::local_monitor, mode_e::host).screen_width, 0.61);
  EXPECT_EQ(file(), saved);
}

TEST_F(StereoDepthSettings, KeepsWholeStepsWithinTheTotal) {
  EXPECT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {4.44f, 1.26f}));
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.4f, 1.3f}));
  // Both round up, to 12.1 together.
  EXPECT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {8.95003f, 3.05003f}));
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {9.0f, 3.0f}));
  EXPECT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {0.0f, 0.0f}));
  EXPECT_EQ(file(), lines("local_ar", "0.0 0.0", "5.0 0.0", "0"));
}

TEST_F(StereoDepthSettings, RefusesWhatIsOutOfRangeAndChangesNothing) {
  ASSERT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::game, {3.0f, 1.0f}));
  ASSERT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_ar, 2.0));
  const auto before = file();
  for (const auto &[front, behind] : {std::pair {12.1f, 0.0f}, {0.0f, 3.2f}, {9.0f, 3.1f}, {-0.1f, 0.0f}, {static_cast<float>(not_a_number), 0.0f}, {static_cast<float>(infinite), 0.0f}}) {
    EXPECT_FALSE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::game, {front, behind})) << front << ", " << behind;
  }
  for (const double width : {-1.0, 0.1, 30.1, not_a_number, infinite}) {
    EXPECT_FALSE(stereo_depth_settings::set_screen_width(screen_e::local_ar, width)) << width;
  }
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::game), (stereo_depth::setting_t {3.0f, 1.0f}));
  EXPECT_EQ(stereo_depth_settings::current(screen_e::local_ar, mode_e::game).screen_width, 2.0);
  EXPECT_EQ(file(), before);
}

TEST_F(StereoDepthSettings, AWideScreenCutsWhatIsShownAndKeepsTheWish) {
  ASSERT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {4.0f, 2.5f}));
  ASSERT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::game, {3.0f, 1.5f}));
  // As long as nobody has said how wide the screen is, it may be a wide one.
  EXPECT_EQ(shown(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.0f, 1.7f}));
  for (const auto &[width, host, game] : {std::tuple {2.4, 2.5f, 1.5f}, {4.5, 1.4f, 1.4f}, {10.0, 0.6f, 0.6f}, {2.4, 2.5f, 1.5f}}) {
    ASSERT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_ar, width));
    EXPECT_EQ(shown(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.0f, host})) << width;
    EXPECT_EQ(shown(screen_e::local_ar, mode_e::game), (stereo_depth::setting_t {3.0f, game})) << width;
    EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.0f, 2.5f})) << width;
  }
}

TEST_F(StereoDepthSettings, OnlyWhatStandsAtTheDefaultGoesAlongWithTheWidth) {
  ASSERT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::game, {6.0f, 0.0f}));
  ASSERT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_ar, 4.5));
  EXPECT_EQ(shown(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {4.0f, 0.0f}));
  EXPECT_EQ(shown(screen_e::local_ar, mode_e::game), (stereo_depth::setting_t {6.0f, 0.0f}));
  EXPECT_EQ(file(), lines("local_ar", "4.0 0.0", "6.0 0.0", "4.5"));
  ASSERT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_ar, 2.0));
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), stereo_depth::setting_t {});
}

TEST_F(StereoDepthSettings, ASaveLeavesEveryOtherLineAsItIs) {
  start_with("# my settings\r\n"
             "sbs_3d_volume = enabled\r\n"
             "  local_ar_host_depth_front=3.0 # as before\r\n"
             "local_ar_pop_strength = 2.25\r\n"
             "\r\n"
             "some_other_version = 1\r\n"
             "local_ar_host_depth_behind = 0.5\r\n"
             "sunshine_name = XR host");
  ASSERT_EQ(wish(screen_e::local_ar, mode_e::host), (stereo_depth::setting_t {3.0f, 0.5f}));
  ASSERT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {3.5f, 0.0f}));
  EXPECT_EQ(file(), "# my settings\r\n"
                    "sbs_3d_volume = enabled\r\n"
                    "local_ar_host_depth_front = 3.5\r\n"
                    "local_ar_pop_strength = 2.25\r\n"
                    "\r\n"
                    "some_other_version = 1\r\n"
                    "local_ar_host_depth_behind = 0.0\r\n"
                    "sunshine_name = XR host\r\n"
                    "local_ar_game_depth_front = 5.0\r\n"
                    "local_ar_game_depth_behind = 0.0\r\n"
                    "local_ar_screen_width = 0\r\n");
}

TEST_F(StereoDepthSettings, AChangeThatCannotBeSavedIsInEffectAndSavedWithTheNext) {
  ASSERT_TRUE(std::filesystem::remove(path_));
  EXPECT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::game, {6.0f, 0.0f}));
  EXPECT_EQ(shown(screen_e::local_ar, mode_e::game), (stereo_depth::setting_t {6.0f, 0.0f}));
  EXPECT_FALSE(std::filesystem::exists(path_));

  std::ofstream(path_).close();
  EXPECT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_ar, 2.0));
  EXPECT_EQ(file(), lines("local_ar", "5.0 0.0", "6.0 0.0", "2"));
}

TEST_F(StereoDepthSettings, ASaveAndTheSettingsPageDoNotDisturbEachOther) {
  start_with("sunshine_name = XR host\n");
  std::atomic<bool> dragging {true};
  unsigned not_saved = 0;
  std::jthread web_page([&] {
    for (unsigned tenths = 0; tenths < 20; ++tenths) {
      stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {tenths / 10.0f, 0.0f});
      not_saved += !file().contains(std::format("local_ar_host_depth_front = {}.{}\n", tenths / 10, tenths % 10));
    }
    dragging = false;
  });
  unsigned not_read = 0;
  while (dragging) {
    const auto contents = ar_glasses::read_config();
    not_read += !contents || !contents->starts_with("sunshine_name = XR host\n");
    std::this_thread::yield();
  }
  web_page.join();
  EXPECT_EQ(not_saved, 0u);
  EXPECT_EQ(not_read, 0u);
}

TEST_F(StereoDepthSettings, TheWebInterfaceReportsTheChosenDisplayInBothModes) {
  const auto before = config::video.local_surface;
  const auto cleanup = util::fail_guard([&] {
    config::video.local_surface = before;
  });
  ASSERT_TRUE(stereo_depth_settings::set_screen_width(screen_e::local_ar, 4.5));
  ASSERT_TRUE(stereo_depth_settings::set_depth(screen_e::local_ar, mode_e::host, {4.4f, 2.5f}));
  config::video.local_surface = config::video_t::local_surface_e::ar_glasses;
  auto expected = nlohmann::json::parse(R"({
    "front": 4.4, "behind": 2.5, "front_default": 4.0, "behind_default": 0.0,
    "total_limit": 12.0, "behind_limit": 1.4, "behind_maximum": 3.1, "screen_width": 4.5, "reference_width": 3.56
  })");
  EXPECT_EQ(confighttp::local_depth_json(false), expected);
  expected["front"] = 4.0;
  expected["behind"] = 0.0;
  EXPECT_EQ(confighttp::local_depth_json(true), expected);

  config::video.local_surface = config::video_t::local_surface_e::shutter_monitor;
  EXPECT_EQ(confighttp::local_depth_json(false), nlohmann::json::parse(R"({
    "front": 5.0, "behind": 0.0, "front_default": 5.0, "behind_default": 0.0,
    "total_limit": 12.0, "behind_limit": 1.7, "behind_maximum": 3.1, "screen_width": 0.0, "reference_width": 3.56
  })"));
  config::video.local_surface = config::video_t::local_surface_e::off;
  EXPECT_TRUE(confighttp::local_depth_json(false).is_null());
}

TEST_F(StereoDepthSettings, TheWebInterfaceChangesTheModeThatIsNamedAndTheWidth) {
  const auto before = config::video.local_surface;
  const auto cleanup = util::fail_guard([&] {
    config::video.local_surface = before;
  });
  config::video.local_surface = config::video_t::local_surface_e::shutter_monitor;
  const auto host = confighttp::change_local_depth({{"action", "depth"}, {"source", "host"}, {"front", 4.5}, {"behind", 1}});
  EXPECT_EQ(host.at("front"), 4.5);
  EXPECT_EQ(host.at("behind"), 1.0);
  const auto game = confighttp::change_local_depth({{"action", "depth"}, {"source", "game"}, {"front", 0}, {"behind", 3.1}});
  EXPECT_EQ(game.at("front"), 0.0);
  EXPECT_EQ(game.at("behind"), 3.1);
  const auto wide = confighttp::change_local_depth({{"action", "screen_width"}, {"source", "game"}, {"screen_width", 30}});
  EXPECT_EQ(wide, confighttp::local_depth_json(true));
  EXPECT_EQ(wide.at("screen_width"), 30.0);
  EXPECT_EQ(wide.at("behind_limit"), 0.2);
  EXPECT_EQ(shown(screen_e::local_monitor, mode_e::host), (stereo_depth::setting_t {4.5f, 0.2f}));
  EXPECT_EQ(shown(screen_e::local_monitor, mode_e::game), (stereo_depth::setting_t {0.0f, 0.2f}));
  EXPECT_EQ(file(), lines("local_monitor", "4.5 1.0", "0.0 3.1", "30"));
}

TEST_F(StereoDepthSettings, TheWebInterfaceRefusesWhatDoesNotFitAndChangesNothing) {
  const auto before = config::video.local_surface;
  const auto cleanup = util::fail_guard([&] {
    config::video.local_surface = before;
  });
  config::video.local_surface = config::video_t::local_surface_e::ar_glasses;
  constexpr auto source = "Choose Host 3D or Game 3D for a local display that is turned on.";
  constexpr auto width = "The width of the screen must be 0.2 to 30 metres, or 0 when it is not known.";
  constexpr auto depth = "The depth must be 0 to 12 percent in front of the screen and 0 to 3.1 behind it, together at most 12.";
  // Without an answer of its own: what the JSON reader says.
  for (const auto &[request, answer] : {
         std::pair {R"({"action": "depth", "front": 4.5, "behind": 1.0})", ""},
         {R"({"action": "depth", "source": 1, "front": 4.5, "behind": 1.0})", ""},
         {R"({"action": "depth", "source": "movie", "front": 4.5, "behind": 1.0})", source},
         {R"({"action": "depth", "source": "host", "front": 4.5})", ""},
         {R"({"action": "depth", "source": "host", "front": "4.5", "behind": 1.0})", ""},
         {R"({"action": "depth", "source": "host", "front": 4.5, "behind": null})", ""},
         {R"({"action": "depth", "source": "host", "front": true, "behind": 0})", ""},
         {R"({"action": "screen_width", "source": "host"})", ""},
         {R"({"action": "screen_width", "source": "host", "screen_width": 0.1})", width},
         {R"({"action": "screen_width", "source": "host", "screen_width": 31})", width},
         {R"({"action": "depth", "source": "host", "front": 12.1, "behind": 0})", depth},
         {R"({"action": "depth", "source": "host", "front": -0.1, "behind": 0})", depth},
         {R"({"action": "depth", "source": "host", "front": 0, "behind": 3.2})", depth},
         {R"({"action": "depth", "source": "host", "front": 9.0, "behind": 3.1})", depth},
         {R"({"action": "depth", "source": "host", "front": 1e300, "behind": 0})", depth},
       }) {
    SCOPED_TRACE(request);
    try {
      confighttp::change_local_depth(nlohmann::json::parse(request));
      ADD_FAILURE() << "accepted";
    } catch (const std::exception &error) {
      if (*answer) {
        EXPECT_STREQ(error.what(), answer);
      }
    }
  }
  config::video.local_surface = config::video_t::local_surface_e::off;
  EXPECT_THROW(confighttp::change_local_depth({{"action", "depth"}, {"source", "host"}, {"front", 4.5}, {"behind", 1.0}}), std::invalid_argument);
  EXPECT_EQ(wish(screen_e::local_ar, mode_e::host), stereo_depth::setting_t {});
  EXPECT_EQ(file(), "");
}
