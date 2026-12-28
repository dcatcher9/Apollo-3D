/**
 * @file tests/unit/platform/test_host_sbs_authority_tracker.cpp
 * @brief The Host 3D authority tracker decides from its own state and reports depth effects.
 */
#include "../../tests_common.h"

#include <src/platform/windows/host_sbs_authority_tracker.h>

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
  // The fixture's context is a player's: its text is found by the host, not given to it, and its
  // window counts as a picture in a window.
  EXPECT_FALSE(slot.subtitle_text_given);
  EXPECT_TRUE(slot.video_player);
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
  EXPECT_FALSE(slot.video_player);
}
