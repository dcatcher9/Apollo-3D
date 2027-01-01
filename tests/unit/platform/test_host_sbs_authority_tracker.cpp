/**
 * @file tests/unit/platform/test_host_sbs_authority_tracker.cpp
 * @brief The Host 3D authority tracker decides from its own state and reports depth effects.
 */
#include "../../tests_common.h"

#include <src/platform/windows/host_sbs_authority_tracker.h>
#include <src/platform/windows/host_sbs_pipeline.h>
#include <src/platform/windows/video_player_context.h>

namespace {
  using platf::dxgi::host_sbs_authority_tracker_t;
  using platf::dxgi::host_sbs_region_attribution_t;
  namespace subtitle = models::host_subtitle_context;

  D3D11_TEXTURE2D_DESC source(const UINT width, const UINT height) {
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width;
    desc.Height = height;
    return desc;
  }

  bool any(const host_sbs_authority_tracker_t::effects_t &effects) {
    return effects.depth_reprocess || effects.window_changed || effects.browser_changed ||
           effects.subtitle_context_changed;
  }
}  // namespace

TEST(HostSbsAuthorityTrackerTest, OrdinaryDesktopStaysFullSourceWhenAWindowIsDropped) {
  using kind = subtitle::kind_e;
  namespace fg = platf::foreground_window;
  host_sbs_authority_tracker_t tracker;
  host_sbs_authority_tracker_t::inputs_t inputs;
  host_sbs_authority_tracker_t::observation_t observation;
  auto &root = observation.foreground;
  root.window = 1;
  root.process_id = 2;
  root.client_screen_rect = {1185, 800, 2701, 1726};
  root.content_window = 3;
  root.content_screen_rect = {1193, 841, 2693, 1718};
  const auto desc = source(3840, 2160);
  const auto now = std::chrono::steady_clock::now();
  for (const auto status : {fg::status_e::ok, fg::status_e::interactive_move_size, fg::status_e::ok}) {
    root.status = status;
    observation.native_picture = inputs.selects_native_picture(root, {});
    EXPECT_FALSE(observation.native_picture);
    host_sbs_region_attribution_t frame;
    frame.window_region = tracker.capture_foreground_window_region(
      desc, nullptr, 1, now, now, observation, frame.window_region_observer_status, frame.window_region_mapping_status);
    EXPECT_EQ(frame.window_region_observer_status, status == fg::status_e::ok ? "desktop" : "interactive-move-size");
    tracker.select_depth_input_region(frame, desc);
    EXPECT_FALSE(frame.depth_input_region.is_video_region());
    EXPECT_EQ(frame.depth_input_region.right, desc.Width);
    EXPECT_EQ(frame.depth_input_region.bottom, desc.Height);
  }
  EXPECT_FALSE(inputs.selects_native_picture(root, {kind::browser_video, 1, 2, 3, 4}));
  for (const auto app : {kind::registered_video_player, kind::foreground_app, kind::game_text}) {
    EXPECT_TRUE(inputs.selects_native_picture(root, {app, 1, 2}));
    EXPECT_FALSE(inputs.selects_native_picture(root, {app, 1, 7}));
    EXPECT_FALSE(inputs.selects_native_picture(root, {app, 7, 2}));
  }
  inputs.converted_game = {1, 2};
  EXPECT_TRUE(inputs.selects_native_picture(root, {}));
  inputs.converted_game = {1, 3};
  EXPECT_FALSE(inputs.selects_native_picture(root, {}));
  EXPECT_FALSE(inputs.selects_native_picture(root, {kind::registered_video_player, 1, 2}));
}

TEST(HostSbsAuthorityTrackerTest, FitChangeRepositionsBothEyesWithoutChangingAnalysisOrStartingAScroll) {
  using namespace std::chrono_literals;
  namespace dom = platf::video_dom;
  namespace pipeline = platf::dxgi::host_sbs_pipeline;
  const auto desc = source(3840, 2160);
  const auto start = std::chrono::steady_clock::now() - 1s;
  host_sbs_authority_tracker_t tracker;
  dom::snapshot_t tab {
    .status = dom::status_e::ok, .window = 1, .process_id = 2, .document_id = 3, .video_id = 4,
    .screen_rect = {-3563, 416, -1029, 1841}, .received_at = start, .geometry_valid_since = start,
    .media_id = 5, .active_picture = {-3563, 585, -1029, 1672},
  };
  host_sbs_region_attribution_t frame;
  auto &region = frame.window_region.emplace();
  region.source_width = desc.Width;
  region.source_height = desc.Height;
  region.left = 277;
  region.top = 416;
  region.right = 2811;
  region.bottom = 1841;
  region.hwnd = tab.window;
  region.process_id = tab.process_id;
  region.document_id = tab.document_id;
  region.video_id = tab.video_id;
  const auto observe = [&] {
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(tab), tab.received_at);
    // A headless test has no USER32 foreground. Observing its disappearance
    // would independently revoke the analysis domain on every iteration.
    auto obs = tracker.observe_browser_frame_for_test();
    obs.capture_target = platf::foreground_window::capture_target_t {
      .screen_rect = {-3840, 0, 0, 2160}, .width = desc.Width, .height = desc.Height,
    };
    tracker.select_depth_input_region(frame, desc);
    return obs;
  };
  auto first = observe();
  ASSERT_TRUE(first.browser_authority);
  ASSERT_TRUE(frame.depth_input_region.is_video_region());
  const auto original = frame.depth_input_region;
  frame.video_picture = first.video_picture_for(region, subtitle::kind_e::browser_video);
  EXPECT_TRUE(frame.uses_positioned_pixels());
  EXPECT_EQ(frame.video_picture, (dom::normalized_rect_t {277 / 3840.f, 585 / 2160.f, 2811 / 3840.f, 1672 / 2160.f}));
  const auto geometry = pipeline::geometry_constants(1, 1, &original, nullptr, frame.video_picture);
  ASSERT_TRUE(geometry);
  EXPECT_EQ(geometry->video_roi_top, 416 / 2160.f);
  EXPECT_EQ(geometry->picture_top, 585 / 2160.f);
  EXPECT_FALSE(pipeline::geometry_constants(1, 1, &original, nullptr, {0, 0, .7f, .7f}));
  tab.geometry_valid_since = tab.received_at = start + 50ms;
  tab.active_picture = tab.screen_rect;
  const auto next = observe();
  EXPECT_TRUE(next.effects.browser_changed);
  EXPECT_NE(next.browser_authority_epoch, first.browser_authority_epoch);
  EXPECT_FALSE(next.browser_region_settling);
  EXPECT_EQ(frame.depth_input_region, original);
  EXPECT_EQ(next.video_picture_for(region, subtitle::kind_e::browser_video).top, geometry->video_roi_top);
  EXPECT_FALSE(observe().effects.browser_changed);
  first.capture_target->identity_orientation = false;
  EXPECT_FALSE(first.video_picture_for(region, subtitle::kind_e::browser_video).valid());
}

TEST(HostSbsAuthorityTrackerTest, FullscreenMediaHasAnIndependentRectAndFallbackRequiresAVideo) {
  using kind = subtitle::kind_e;
  namespace pipeline = platf::dxgi::host_sbs_pipeline;
  namespace dom = platf::video_dom;
  host_sbs_authority_tracker_t::observation_t obs;
  obs.capture_target = platf::foreground_window::capture_target_t {
    .screen_rect = {0, 0, 3840, 2160}, .width = 3840, .height = 2160,
  };
  auto &browser = obs.browser_authority.emplace();
  browser.status = dom::status_e::ok_fullscreen;
  browser.screen_rect = {0, 0, 3840, 2160};
  browser.active_picture = {0, 257, 3840, 1905};
  platf::sbs_debug::window_region_snapshot region {
    .source_width = 3840, .source_height = 2160, .right = 3840, .bottom = 2160,
  };
  const auto full = obs.video_picture_for(region, kind::browser_video);
  ASSERT_TRUE(full.valid());
  const auto geometry = pipeline::geometry_constants(1, 1, nullptr, nullptr, full);
  ASSERT_TRUE(geometry);
  EXPECT_EQ(geometry->video_roi_active, 0);
  EXPECT_EQ(geometry->picture_top, 257 / 2160.f);
  EXPECT_EQ(geometry->picture_bottom, 1905 / 2160.f);
  browser.active_picture = {};
  EXPECT_FALSE(obs.video_picture_for(region, kind::browser_video).valid());
  region.right = region.bottom = 1080;
  browser.status = dom::status_e::ok;
  browser.screen_rect = {0, 0, 1080, 1080};
  const dom::normalized_rect_t expected {0, 0, 1080 / 3840.f, .5f};
  EXPECT_EQ(obs.video_picture_for(region, kind::browser_video), expected);
  region.authority_kind = platf::sbs_debug::window_region_authority_kind_e::foreground_client;
  EXPECT_EQ(obs.video_picture_for(region, kind::registered_video_player), expected);
  for (const auto app : {kind::disabled, kind::game_text, kind::foreground_app, kind::browser_video}) {
    EXPECT_FALSE(obs.video_picture_for(region, app).valid());
  }
}

TEST(HostSbsAuthorityTrackerTest, UncoveredNativePlayerRemainsDiscoverableUntilFreshPixelsArrive) {
  using namespace std::chrono_literals;
  namespace fg = platf::foreground_window;
  using inputs = host_sbs_authority_tracker_t::inputs_t;
  fg::continuity_tracker_t continuity;
  const auto start = std::chrono::steady_clock::now() - 1s;
  fg::observation_t player {
    .status = fg::status_e::ok, .window = 1, .process_id = 2, .monitor = 3,
    .client_screen_rect = {100, 100, 1400, 900}, .frame_screen_rect = {90, 70, 1410, 910},
    .observed_at = start,
  };
  const auto initial = continuity.update(player);
  ASSERT_TRUE(inputs {}.selects_native_picture(initial, {subtitle::kind_e::registered_video_player, 1, 2}));
  const fg::picture_target_t admitted {initial.window, initial.process_id};
  auto cover = player;
  cover.window = 4;
  cover.observed_at += 10ms;
  auto hint = inputs::retain_native_hint(admitted, admitted, continuity.update(cover), start);
  ASSERT_EQ(hint.window, player.window);
  EXPECT_FALSE(hint.video.valid());

  // Focus stays with the other app. The first clear observation is too new
  // for the capture, including when the copy is rechecked immediately.
  player.observed_at += 30ms;
  for (int i = 0; i < 2; ++i) {
    const auto clear = continuity.update(player);
    EXPECT_FALSE(fg::usable_for_content(clear, start + 20ms, player.observed_at));
    EXPECT_FALSE(inputs {}.selects_native_picture(clear, {}));
    hint = inputs::retain_native_hint(hint, {}, clear, start + 20ms);
    ASSERT_EQ(hint.window, player.window);
    EXPECT_EQ(hint.process_id, player.process_id);
    player.observed_at += 1ms;
  }
  const auto ready = continuity.update(player);
  ASSERT_TRUE(fg::usable_for_content(ready, start + 31ms, player.observed_at));
  EXPECT_EQ(inputs::retain_native_hint(hint, {}, ready, start + 31ms).window, 0u);
  EXPECT_EQ(inputs::retain_native_hint({}, admitted, ready, start).window, 0u);
  auto invalid = ready;
  invalid.status = fg::status_e::minimized;
  EXPECT_EQ(inputs::retain_native_hint(hint, {}, invalid, start).window, 0u);
  invalid = ready;
  ++invalid.process_id;
  EXPECT_EQ(inputs::retain_native_hint(hint, {}, invalid, start).window, 0u);
}

TEST(HostSbsAuthorityTrackerTest, DraggingAnotherWindowDoesNotExpireTheStationaryBrowser) {
  using namespace std::chrono_literals;
  namespace fg = platf::foreground_window;
  namespace dom = platf::video_dom;
  host_sbs_authority_tracker_t tracker;
  const auto start = std::chrono::steady_clock::now() - 1s;
  dom::snapshot_t video {
    .status = dom::status_e::ok, .window = 1, .process_id = 2, .document_id = 3, .video_id = 4,
    .screen_rect = {100, 100, 1400, 900}, .received_at = start, .geometry_valid_since = start,
  };
  const auto poll = [&](auto elapsed, std::uintptr_t moving = 0u) {
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(video), start + elapsed);
    return tracker.observe_browser_for_test({
      .status = moving ? fg::status_e::interactive_move_size : fg::status_e::ok,
      .window = moving ? moving : 1u, .process_id = 2, .observed_at = start + elapsed,
    }).browser_changed;
  };
  ASSERT_TRUE(poll(0ms));
  EXPECT_FALSE(poll(10ms, 5));
  EXPECT_FALSE(poll(20ms, 5));
  EXPECT_FALSE(poll(30ms));
  EXPECT_FALSE(tracker.browser_revocation_pending());

  // Moving the browser itself still retires its report. A heartbeat that
  // arrives during the move cannot authorize pixels after the drop.
  EXPECT_TRUE(poll(40ms, 1));
  video.received_at = start + 45ms;
  EXPECT_FALSE(poll(50ms, 1));
  EXPECT_FALSE(poll(60ms));
  EXPECT_FALSE(poll(70ms, 5));
  EXPECT_FALSE(poll(80ms));
  video.received_at = start + 85ms;
  EXPECT_TRUE(poll(90ms));
  EXPECT_FALSE(poll(100ms));
}

TEST(HostSbsAuthorityTrackerTest, ScrollingRejectsTransientVideoCropsAndRearmsOnceAtRest) {
  namespace dom = platf::video_dom;
  using namespace std::chrono_literals;
  host_sbs_authority_tracker_t tracker;
  const auto desc = source(3840, 2160);
  const auto start = std::chrono::steady_clock::now() - 1s;
  dom::snapshot_t tab {
    .status = dom::status_e::ok,
    .window = 1, .process_id = 2, .document_id = 3, .video_id = 4,
    .screen_rect = {817, 450, 2449, 1368},
    .geometry_valid_since = start,
    .media_id = 5,
  };
  const auto publish = [&](auto elapsed) {
    tab.received_at = start + elapsed;
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(tab), tab.received_at);
  };
  publish(0ms);
  const auto first = tracker.observe(desc, start, {});
  ASSERT_TRUE(first.browser_authority);
  EXPECT_FALSE(first.browser_region_settling);
  auto epoch = first.browser_authority_epoch;
  auto elapsed = 0ms;
  for (const int y : {412, 398, 366, 347, 221, 191, 161, 132}) {
    elapsed += 22ms;
    tab.screen_rect = {817, y, 2449, y == 132 ? 1016 : y + 918};
    tab.geometry_valid_since = start + elapsed;
    publish(elapsed);
    EXPECT_TRUE(tracker.browser_revocation_pending());
    const auto move = tracker.observe(desc, tab.geometry_valid_since - 1ms, {});
    EXPECT_NE(epoch, move.browser_authority_epoch);
    epoch = move.browser_authority_epoch;
    EXPECT_TRUE(move.browser_region_settling);
    EXPECT_TRUE(move.effects.browser_changed);
    const auto caught_up = tracker.observe(desc, tab.geometry_valid_since + 1ms, {});
    EXPECT_TRUE(caught_up.browser_region_settling);
    EXPECT_FALSE(caught_up.effects.browser_changed);
    EXPECT_FALSE(tracker.browser_revocation_pending());
  }
  publish(elapsed + 119ms);
  EXPECT_FALSE(tracker.browser_settle_due());
  EXPECT_TRUE(tracker.observe(desc, tab.received_at, {}).browser_region_settling);
  publish(elapsed + 120ms);
  EXPECT_TRUE(tracker.browser_settle_due());
  EXPECT_TRUE(tracker.browser_settle_due());
  const auto settled = tracker.observe(desc, tab.received_at, {});
  EXPECT_FALSE(settled.browser_region_settling);
  EXPECT_NE(epoch, settled.browser_authority_epoch);
  EXPECT_TRUE(settled.effects.browser_changed);
  EXPECT_FALSE(tracker.browser_settle_due());
  EXPECT_FALSE(tracker.observe(desc, tab.received_at, {}).effects.browser_changed);

  tab.status = dom::status_e::warming;
  publish(elapsed + 130ms);
  EXPECT_FALSE(tracker.observe(desc, tab.received_at, {}).browser_authority);
  tab.status = dom::status_e::ok;
  publish(elapsed + 140ms);
  EXPECT_TRUE(tracker.observe(desc, tab.received_at, {}).browser_region_settling);
  ++tab.document_id;
  publish(elapsed + 150ms);
  EXPECT_FALSE(tracker.observe(desc, tab.received_at, {}).browser_region_settling);
}

TEST(HostSbsAuthorityTrackerTest, OldBrowserCropCannotReturnInsideEnlargedWindow) {
  using namespace std::chrono_literals;
  namespace fg = platf::foreground_window;
  namespace dom = platf::video_dom;
  host_sbs_authority_tracker_t tracker;
  const auto start = std::chrono::steady_clock::now() - 200ms;
  dom::snapshot_t tab {
    .status = dom::status_e::ok, .window = 1, .process_id = 2, .document_id = 3, .video_id = 4,
    .screen_rect = {712, 514, 2469, 1503}, .received_at = start, .geometry_valid_since = start,
    .media_id = 5, .browser_client = {638, 105, 3195, 1842},
  };
  const auto sample = [&](auto elapsed, fg::rect_t client) {
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(tab), start + elapsed);
    return tracker.observe_browser_for_test({
      .status = fg::status_e::ok, .window = 1u, .process_id = 2,
      .client_screen_rect = client, .observed_at = start + elapsed,
    }).browser_changed;
  };
  const fg::rect_t fullscreen {0, 0, 3840, 2160};
  EXPECT_TRUE(sample(0ms, {638, 105, 3195, 1842}));
  EXPECT_TRUE(sample(10ms, fullscreen));
  tab.received_at = start + 16ms;
  EXPECT_FALSE(sample(22ms, fullscreen));
  tab.browser_client = tab.screen_rect = {0, 0, 3840, 2160};
  tab.status = dom::status_e::ok_fullscreen;
  tab.received_at = tab.geometry_valid_since = start + 125ms;
  EXPECT_TRUE(sample(125ms, fullscreen));
  EXPECT_FALSE(tracker.browser_settle_due());
}

TEST(HostSbsAuthorityTrackerTest, ScrollPausesDoNotFlashPartialCropsAndFullReturnIsPrompt) {
  namespace dom = platf::video_dom;
  using namespace std::chrono_literals;
  host_sbs_authority_tracker_t tracker;
  const auto desc = source(3840, 2160);
  const auto start = std::chrono::steady_clock::now() - 2100ms;
  const dom::rect_t full {712, 514, 2469, 1503};
  dom::snapshot_t tab {
    .status = dom::status_e::ok, .window = 1, .process_id = 2, .document_id = 3, .video_id = 4,
    .screen_rect = full, .geometry_valid_since = start, .media_id = 5,
    .browser_client = {638, 105, 3195, 1842},
  };
  const auto settling = [&](auto elapsed, dom::rect_t box, bool clipped) {
    if (box != tab.screen_rect || tab.clipped != clipped) tab.geometry_valid_since = start + elapsed;
    tab.screen_rect = box;
    tab.clipped = clipped;
    tab.received_at = start + elapsed;
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(tab), tab.received_at);
    const auto observation = tracker.observe(desc, tab.received_at, {});
    EXPECT_TRUE(observation.browser_authority);
    return observation.browser_region_settling;
  };
  EXPECT_FALSE(settling(0ms, full, false));
  const dom::rect_t partial {712, 237, 2469, 1008};
  EXPECT_TRUE(settling(30ms, partial, true));
  EXPECT_TRUE(settling(390ms, partial, true));
  EXPECT_TRUE(settling(391ms, {712, 237, 2469, 678}, true));
  EXPECT_TRUE(settling(594ms, {712, 237, 2469, 678}, true));
  EXPECT_TRUE(settling(600ms, full, false));
  EXPECT_TRUE(settling(639ms, full, false));
  EXPECT_FALSE(settling(640ms, full, false));
  EXPECT_TRUE(settling(800ms, partial, true));
  EXPECT_TRUE(settling(1199ms, partial, true));
  EXPECT_FALSE(settling(1200ms, partial, true));
  EXPECT_TRUE(settling(1300ms, full, false));
  const dom::rect_t end {712, 534, 2469, 1523};
  EXPECT_TRUE(settling(1320ms, end, false));
  EXPECT_TRUE(settling(1359ms, end, false));
  EXPECT_FALSE(settling(1360ms, end, false));
  EXPECT_TRUE(settling(1500ms, full, false));
  EXPECT_TRUE(settling(1619ms, full, false));
  EXPECT_FALSE(settling(1620ms, full, false));
  // A new fully visible clip is immediate. A first clipped strip needs
  // a second observation and must never flash for a single frame.
  tab.media_id = 6;
  EXPECT_TRUE(settling(1700ms, partial, true));
  EXPECT_TRUE(settling(1739ms, partial, true));
  EXPECT_FALSE(settling(1740ms, partial, true));
  tab.media_id = 7;
  EXPECT_FALSE(settling(1750ms, full, false));
}

TEST(HostSbsAuthorityTrackerTest, AccessibilityScrollWaitsForValidBoundsAfterLongAndBriefLosses) {
  namespace dom = platf::video_dom;
  using namespace std::chrono_literals;
  host_sbs_authority_tracker_t tracker;
  const auto desc = source(3840, 2160);
  const auto start = std::chrono::steady_clock::now() - 2300ms;
  dom::snapshot_t tab {
    .status = dom::status_e::ok,
    .window = 1, .process_id = 2, .document_id = -241993, .video_id = -242220,
    .screen_rect = {943, 528, 2702, 1517},
    .geometry_valid_since = start,
  };
  const auto observe = [&](auto elapsed) {
    tab.received_at = start + elapsed;
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(tab), tab.received_at);
    return tracker.observe(desc, tab.received_at, {});
  };
  const auto first = observe(0ms);
  ASSERT_TRUE(first.browser_authority);
  EXPECT_FALSE(first.browser_region_settling);
  tab.status = dom::status_e::warming;
  EXPECT_FALSE(observe(10ms).browser_authority);
  EXPECT_FALSE(observe(1250ms).browser_authority);
  tab.status = dom::status_e::ok;
  tab.screen_rect = {943, 251, 2702, 1022};
  tab.geometry_valid_since = start + 1310ms;
  EXPECT_TRUE(observe(1310ms).browser_region_settling);
  EXPECT_TRUE(observe(1497ms).browser_region_settling);
  tab.status = dom::status_e::changed;
  EXPECT_FALSE(observe(1498ms).browser_authority);
  tab.status = dom::status_e::ok;
  tab.geometry_valid_since = start + 1510ms;
  EXPECT_TRUE(observe(1510ms).browser_region_settling);
  tab.screen_rect.bottom += 1;
  tab.geometry_valid_since = start + 1819ms;
  EXPECT_TRUE(observe(1819ms).browser_region_settling);
  EXPECT_TRUE(observe(2138ms).browser_region_settling);
  const auto stable = observe(2139ms);
  EXPECT_TRUE(stable.effects.browser_changed);
  EXPECT_FALSE(stable.browser_region_settling);
  EXPECT_FALSE(observe(2140ms).effects.browser_changed);
}

TEST(HostSbsAuthorityTrackerTest, ClippedScrollRevokesVideoWithoutResettingForegroundHistory) {
  namespace dom = platf::video_dom;
  using namespace std::chrono_literals;
  using kind = platf::sbs_debug::window_region_authority_kind_e;
  host_sbs_authority_tracker_t tracker;
  const auto desc = source(3840, 2160);
  auto now = std::chrono::steady_clock::now() - 1s;
  dom::snapshot_t video {
    .status = dom::status_e::ok,
    .window = 1, .process_id = 2, .document_id = 3, .video_id = 4,
    .screen_rect = {817, 161, 2449, 1079},
  };
  const auto observe = [&] {
    now += 22ms;
    video.received_at = video.geometry_valid_since = now;
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(video), now);
    EXPECT_TRUE(tracker.observe_browser_for_test().browser_changed);
    EXPECT_FALSE(tracker.browser_revocation_pending());
  };
  const auto select = [&](kind route, int bottom) {
    host_sbs_region_attribution_t slot;
    auto &window = slot.window_region.emplace();
    window.authority_kind = route;
    window.source_width = desc.Width;
    window.source_height = desc.Height;
    window.hwnd = video.window;
    window.process_id = video.process_id;
    window.left = window.top = 0;
    window.right = 3840;
    window.bottom = bottom;
    if (route == kind::chromium_video) {
      window.document_id = video.document_id;
      window.video_id = video.video_id;
    }
    tracker.select_depth_input_region(slot, desc);
    EXPECT_TRUE(slot.depth_input_region.is_video_region());
    return slot.depth_input_region;
  };
  observe();
  const auto foreground = select(kind::foreground_client, 2088);
  for (const int bottom : {1016, 984, 952}) {
    video.screen_rect = {817, 132, 2449, bottom};
    observe();
    EXPECT_EQ(select(kind::foreground_client, 2088), foreground);
  }
  video.status = dom::status_e::warming;
  observe();
  EXPECT_EQ(select(kind::foreground_client, 2088), foreground);
  video.status = dom::status_e::ok;
  observe();
  EXPECT_EQ(select(kind::foreground_client, 2088), foreground);
  EXPECT_FALSE(select(kind::foreground_client, 2000).same_analysis_domain(foreground));

  // The video itself must still lose its history even if the same rectangle
  // returns before another analysis input is submitted.
  const auto before = select(kind::chromium_video, 1800);
  video.status = dom::status_e::warming;
  observe();
  video.status = dom::status_e::ok;
  observe();
  EXPECT_FALSE(select(kind::chromium_video, 1800).same_analysis_domain(before));
}

TEST(HostSbsAuthorityTrackerTest, PausedBrowserRetiresThePreviousTabWithoutNewDesktopPixels) {
  namespace dom = platf::video_dom;
  using namespace std::chrono_literals;
  host_sbs_authority_tracker_t tracker;
  const auto desc = source(1920, 1080);
  const auto now = std::chrono::steady_clock::now();
  dom::snapshot_t tab {
    .status = dom::status_e::ok,
    .window = 1,
    .process_id = 2,
    .document_id = 3,
    .video_id = 4,
    .screen_rect = {92, 88, 1464, 530},
    .received_at = now - 100ms,
    .geometry_valid_since = now - 150ms,
  };
  const auto publish = [&] {
    tracker.set_browser_snapshot_for_test(std::make_shared<const dom::snapshot_t>(tab));
  };
  publish();
  EXPECT_FALSE(tracker.browser_revocation_pending());
  const auto first = tracker.observe(desc, std::nullopt, {});
  ASSERT_TRUE(first.browser_authority);
  tab.received_at = now;
  ++tab.helper_sequence;
  ++tab.generation;
  publish();
  EXPECT_FALSE(tracker.browser_revocation_pending());

  // A clip transition must wake a paused desktop even with unchanged bounds.
  for (const auto media : {41, 0, 42, 43}) {
    tab.media_id = media;
    publish();
    EXPECT_TRUE(tracker.browser_revocation_pending());
    const auto clip = tracker.observe(desc, std::nullopt, {});
    EXPECT_TRUE(clip.effects.browser_changed);
    ASSERT_TRUE(clip.browser_authority);
    EXPECT_EQ(clip.browser_authority->geometry_valid_since, tab.geometry_valid_since);
    EXPECT_FALSE(tracker.browser_revocation_pending());
  }

  // Loading and ready can both arrive between captures with identical IDs and bounds.
  tab.media_valid_since = now - 50ms;
  publish();
  EXPECT_TRUE(tracker.browser_revocation_pending());
  EXPECT_TRUE(tracker.observe(desc, std::nullopt, {}).effects.browser_changed);
  EXPECT_FALSE(tracker.browser_revocation_pending());

  // A stall, resume and even a second stall/resume coalesced between two
  // captures must each retire the previous positioned output on a paused tab.
  tab.buffering = true;
  publish();
  EXPECT_TRUE(tracker.browser_revocation_pending());
  EXPECT_TRUE(tracker.observe(desc, std::nullopt, {}).effects.browser_changed);
  tab.buffering = false;
  for (const auto resume : {now - 10ms, now}) {
    tab.resumed_at = resume;
    publish();
    EXPECT_TRUE(tracker.browser_revocation_pending());
    const auto resumed = tracker.observe(desc, std::nullopt, {});
    EXPECT_TRUE(resumed.effects.browser_changed);
    ASSERT_TRUE(resumed.browser_authority);
    EXPECT_EQ(resumed.browser_authority->media_valid_since, tab.media_valid_since);
    EXPECT_FALSE(tracker.browser_revocation_pending());
  }

  // The new tab can share the same Chromium HWND, PID and even the same video bounds.
  ++tab.document_id;
  ++tab.video_id;
  tab.geometry_valid_since = now;
  publish();
  EXPECT_TRUE(tracker.browser_revocation_pending());
  EXPECT_TRUE(tracker.browser_revocation_pending());  // A poll must not consume it.
  const auto next = tracker.observe(desc, std::nullopt, {});
  EXPECT_TRUE(next.effects.browser_changed);
  EXPECT_NE(first.browser_authority_epoch, next.browser_authority_epoch);
  EXPECT_FALSE(tracker.subtitle_context().eligible());
  EXPECT_FALSE(tracker.browser_revocation_pending());

  tab.screen_rect = {92, 366, 1464, 935};
  publish();
  EXPECT_TRUE(tracker.browser_revocation_pending());
  EXPECT_TRUE(tracker.observe(desc, std::nullopt, {}).effects.browser_changed);
  EXPECT_FALSE(tracker.browser_revocation_pending());

  tab.status = dom::status_e::warming;
  publish();
  EXPECT_TRUE(tracker.browser_revocation_pending());
  EXPECT_FALSE(tracker.observe(desc, std::nullopt, {}).browser_authority);
  EXPECT_FALSE(tracker.browser_revocation_pending());
  tab.status = dom::status_e::ok;
  publish();
  EXPECT_FALSE(tracker.browser_revocation_pending());
  ASSERT_TRUE(tracker.observe(desc, std::nullopt, {}).browser_authority);
  tab.received_at = now - 3s;
  publish();
  EXPECT_TRUE(tracker.browser_revocation_pending());
  EXPECT_FALSE(tracker.observe(desc, std::nullopt, {}).browser_authority);
  EXPECT_FALSE(tracker.browser_revocation_pending());
}

TEST(HostSbsAuthorityTrackerTest, FixtureObservationClaimsOnlyItsSyntheticContext) {
  host_sbs_authority_tracker_t tracker;
  const platf::dxgi::converter_test_observer::context_t context {.width = 64, .height = 32, .instance = 7};
  tracker.set_test_context(&context);

  const auto matched = tracker.observe(source(64, 32), std::nullopt, {});
  EXPECT_FALSE(any(matched.effects));
  EXPECT_EQ(tracker.subtitle_context().kind(), subtitle::kind_e::registered_video_player);
  const auto generation = tracker.subtitle_context().generation();
  EXPECT_NE(generation, 0u);
  EXPECT_EQ(tracker.presentation_authority(), subtitle::presentation_authority_t {});

  // The same fixture source keeps its context; another raster loses it.
  (void) tracker.observe(source(64, 32), std::nullopt, {});
  EXPECT_EQ(tracker.subtitle_context().generation(), generation);
  (void) tracker.observe(source(65, 32), std::nullopt, {});
  EXPECT_FALSE(tracker.subtitle_context().eligible());
  EXPECT_NE(tracker.subtitle_context().generation(), generation);
}

TEST(HostSbsAuthorityTrackerTest, FixtureRenderAuthorityFollowsTheContextInstance) {
  host_sbs_authority_tracker_t tracker;
  const platf::dxgi::converter_test_observer::context_t context {.width = 64, .height = 32, .instance = 7};
  tracker.set_test_context(&context);
  const auto desc = source(64, 32);
  (void) tracker.observe(desc, std::nullopt, {});

  host_sbs_region_attribution_t slot;
  tracker.select_depth_input_region(slot, desc);
  tracker.attribute_subtitles(slot, desc);
  EXPECT_EQ(slot.test_instance, 7u);
  EXPECT_TRUE(slot.subtitle_context_eligible);
  // The fixture's context is a player's: its text is found by the host, not given to it.
  EXPECT_FALSE(slot.subtitle_text_given);
  EXPECT_EQ(slot.subtitle_context_generation, tracker.subtitle_context().generation());
  EXPECT_TRUE(tracker.window_region_authorized_for_render(slot));

  slot.test_instance = 8u;
  EXPECT_FALSE(tracker.window_region_authorized_for_render(slot));
  slot.test_instance = 7u;
  tracker.revoke_subtitle_context();
  EXPECT_FALSE(tracker.window_region_authorized_for_render(slot));
}

TEST(HostSbsAuthorityTrackerTest, NoWindowRegionSelectsTheCompleteSource) {
  host_sbs_authority_tracker_t tracker;
  host_sbs_region_attribution_t slot;
  tracker.select_depth_input_region(slot, source(1920, 1080));
  const auto &region = slot.depth_input_region;
  EXPECT_TRUE(region.valid());
  EXPECT_FALSE(region.is_video_region());
  EXPECT_EQ(region.authority, models::depth_analysis_authority_e::full_source);
  EXPECT_EQ(region.right, 1920u);
  EXPECT_EQ(region.bottom, 1080u);
  EXPECT_EQ(region.analysis_generation, 0u);
  EXPECT_FALSE(slot.depth_video_plan.has_value());
  EXPECT_FALSE(slot.window_region.has_value());
}

TEST(HostSbsAuthorityTrackerTest, BrowserAndPlayerSelectByWindowSizeAndRearmAfterFullCapture) {
  using kind = platf::sbs_debug::window_region_authority_kind_e;
  using authority = models::depth_analysis_authority_e;
  for (const auto route : {kind::chromium_video, kind::foreground_client}) {
    SCOPED_TRACE(platf::sbs_debug::window_region_authority_kind_name(route));
    host_sbs_authority_tracker_t tracker;
    host_sbs_region_attribution_t slot;
    const auto desc = source(1920, 1080);
    auto &window = slot.window_region.emplace();
    window.authority_kind = route;
    window.source_width = desc.Width;
    window.source_height = desc.Height;
    window.hwnd = 91u;
    window.process_id = 7u;
    window.left = 30;
    window.top = 40;
    window.right = 570;
    window.bottom = 1000;
    tracker.select_depth_input_region(slot, desc);
    ASSERT_TRUE(slot.depth_video_plan);
    ASSERT_TRUE(slot.window_region);
    ASSERT_TRUE(slot.depth_input_region.valid());
    EXPECT_EQ(slot.depth_input_region.authority,
              route == kind::chromium_video ? authority::chromium_video : authority::foreground_client);
    EXPECT_EQ(slot.depth_video_plan->tensor_shape, (models::depth_tensor_shape_t {434, 770}));
    EXPECT_EQ(slot.depth_input_region.tensor_content, (models::depth_tensor_content_rect_t {0u, 0u, 433u, 770u}));
    const auto portrait = slot.depth_input_region;

    window.left += 112;
    window.right += 112;
    tracker.select_depth_input_region(slot, desc);
    ASSERT_TRUE(slot.depth_video_plan);
    ASSERT_TRUE(slot.window_region);
    EXPECT_TRUE(slot.depth_input_region.same_analysis_domain(portrait));
    EXPECT_EQ(slot.depth_input_region.left, 142u);
    EXPECT_EQ(slot.depth_video_plan->source_rect, (models::depth_source_rect_t {142u, 40u, 682u, 1000u}));

    window.right = window.left + 960;
    window.bottom = window.top + 600;
    tracker.select_depth_input_region(slot, desc);
    ASSERT_TRUE(slot.depth_video_plan);
    ASSERT_TRUE(slot.window_region);
    EXPECT_EQ(slot.depth_video_plan->tensor_shape, (models::depth_tensor_shape_t {700, 434}));
    EXPECT_EQ(slot.depth_input_region.tensor_content, (models::depth_tensor_content_rect_t {3u, 0u, 697u, 434u}));
    const auto landscape = slot.depth_input_region;
    EXPECT_NE(landscape.analysis_generation, portrait.analysis_generation);

    window.right = window.left + 600;
    tracker.select_depth_input_region(slot, desc);
    ASSERT_TRUE(slot.depth_video_plan);
    ASSERT_TRUE(slot.window_region);
    EXPECT_EQ(slot.depth_video_plan->tensor_shape, (models::depth_tensor_shape_t {434, 434}));
    EXPECT_TRUE(slot.depth_input_region.tensor_content.full({434, 434}));
    EXPECT_NE(slot.depth_input_region.analysis_generation, landscape.analysis_generation);
    const auto square = slot.depth_input_region;

    window.left = 0;
    window.top = 0;
    window.right = 1920;
    window.bottom = 1080;
    tracker.select_depth_input_region(slot, desc);
    ASSERT_TRUE(slot.window_region);
    EXPECT_FALSE(slot.depth_video_plan);
    EXPECT_EQ(slot.depth_input_region.authority, authority::full_source);
    EXPECT_TRUE(slot.depth_input_region.tensor_content.full({770, 434}));
    EXPECT_EQ(slot.depth_input_region.analysis_generation, 0u);

    window.right = 600;
    window.bottom = 600;
    tracker.select_depth_input_region(slot, desc);
    ASSERT_TRUE(slot.depth_video_plan);
    EXPECT_EQ(slot.depth_video_plan->tensor_shape, (models::depth_tensor_shape_t {434, 434}));
    EXPECT_NE(slot.depth_input_region.analysis_generation, square.analysis_generation);
  }
}

TEST(HostSbsAuthorityTrackerTest, FixedPlayerIdentityStillConsumesRegistryReadiness) {
  host_sbs_authority_tracker_t tracker;
  const platf::dxgi::converter_test_observer::context_t context {.width = 64, .height = 32, .instance = 7};
  tracker.set_test_context(&context);
  std::promise<std::vector<std::wstring>> census;
  platf::video_player::registry_t registry {census.get_future().share()};
  (void) tracker.observe(source(64, 32), std::nullopt, {.registry = &registry});
  EXPECT_FALSE(tracker.registry_ready_observed());
  census.set_value({});
  (void) tracker.observe(source(64, 32), std::nullopt, {.registry = &registry});
  EXPECT_TRUE(tracker.registry_ready_observed());
}

TEST(HostSbsAuthorityTrackerTest, ResetForgetsTheSubtitleContext) {
  host_sbs_authority_tracker_t tracker;
  const platf::dxgi::converter_test_observer::context_t context {.width = 64, .height = 32, .instance = 7};
  tracker.set_test_context(&context);
  (void) tracker.observe(source(64, 32), std::nullopt, {});
  ASSERT_TRUE(tracker.subtitle_context().eligible());
  tracker.reset();
  EXPECT_FALSE(tracker.subtitle_context().eligible());
  EXPECT_EQ(tracker.subtitle_context().generation(), subtitle::tracker_t {}.generation());
  EXPECT_FALSE(tracker.registry_ready_observed());
  EXPECT_EQ(tracker.presentation_authority(), subtitle::presentation_authority_t {});
}

// The window in front is read from Windows itself, so a test cannot put the text game there:
// only the side without one is proved here.
TEST(HostSbsAuthorityTrackerTest, ATextGamesIdsAloneGrantNoSubtitleContext) {
  host_sbs_authority_tracker_t tracker;
  const auto desc = source(1920, 1080);
  const auto generation = tracker.subtitle_context().generation();
  // No frame content is observed, so no window in front is sampled: naming the text game's
  // window and process is not what gives its text a context.
  const auto observed = tracker.observe(desc, std::nullopt, {.text_game_window = 0x5150u, .text_game_process_id = 0x7ffffe20u});
  EXPECT_FALSE(observed.effects.subtitle_context_changed);
  EXPECT_FALSE(tracker.subtitle_context().eligible());
  EXPECT_EQ(tracker.subtitle_context().kind(), subtitle::kind_e::disabled);
  EXPECT_EQ(tracker.subtitle_context().generation(), generation);

  host_sbs_region_attribution_t slot;
  tracker.select_depth_input_region(slot, desc);
  tracker.attribute_subtitles(slot, desc);
  EXPECT_FALSE(slot.subtitle_context_eligible);
  EXPECT_FALSE(slot.subtitle_text_given);
}
