#include <gtest/gtest.h>

#include <src/host_sbs/adaptive_submission.h>
#include <src/host_subtitle_context.h>

#include <array>

namespace {
  namespace context = models::host_subtitle_context;

  constexpr context::key_t browser_video() {
    return {
      .kind = context::kind_e::browser_video,
      .window = 100u,
      .process_id = 200u,
      .document_id = 3,
      .video_id = 4,
    };
  }

  constexpr context::key_t video_player() {
    auto key = browser_video();
    key.kind = context::kind_e::registered_video_player;
    key.document_id = 0;
    key.video_id = 0;
    return key;
  }

  constexpr context::key_t game_text() {
    auto key = video_player();
    key.kind = context::kind_e::game_text;
    return key;
  }

  TEST(HostSubtitleContextTest, StartsDisabledWithNonzeroGeneration) {
    context::tracker_t tracker;
    EXPECT_FALSE(tracker.eligible());
    EXPECT_EQ(tracker.kind(), context::kind_e::disabled);
    EXPECT_EQ(tracker.generation(), 1u);
    EXPECT_TRUE(tracker.matches(1u));
    EXPECT_FALSE(tracker.matches(0u));
    EXPECT_FALSE(tracker.update({}));
    EXPECT_EQ(tracker.generation(), 1u);
  }

  TEST(HostSubtitleContextTest, RevokeRetiresEarlierSubmissionsWithoutATransition) {
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(video_player()));
    const auto submitted = tracker.generation();
    tracker.revoke();
    // The context itself is unchanged; only what was submitted before is no longer current.
    EXPECT_EQ(tracker.kind(), context::kind_e::registered_video_player);
    EXPECT_FALSE(tracker.matches(submitted));
    EXPECT_TRUE(tracker.matches(tracker.generation()));
    EXPECT_FALSE(tracker.update(video_player()));
    // A disabled context has submissions too.
    context::tracker_t disabled;
    disabled.revoke();
    EXPECT_FALSE(disabled.matches(1u));
    EXPECT_FALSE(disabled.eligible());
  }

  TEST(HostSubtitleContextTest, BrowserAndNativeVideoUseSemanticAuthorityIncludingFullscreen) {
    context::tracker_t tracker;
    // Fullscreen can canonicalize depth geometry to the whole source. This policy still uses
    // the authenticated video identity, without requiring a smaller video rectangle.
    ASSERT_TRUE(tracker.update(browser_video()));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_EQ(tracker.kind(), context::kind_e::browser_video);
    EXPECT_EQ(tracker.generation(), 2u);
    EXPECT_FALSE(tracker.update(browser_video()));
    ASSERT_TRUE(tracker.update(video_player()));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_EQ(tracker.kind(), context::kind_e::registered_video_player);
    EXPECT_EQ(tracker.generation(), 3u);
  }

  TEST(HostSubtitleContextTest, DisabledIdentityNoiseDoesNotCreateTransitions) {
    context::tracker_t tracker;
    auto disabled = browser_video();
    disabled.kind = context::kind_e::disabled;
    EXPECT_FALSE(tracker.update(disabled));
    EXPECT_EQ(tracker.generation(), 1u);
    ASSERT_TRUE(tracker.update(browser_video()));
    ASSERT_TRUE(tracker.update(disabled));
    EXPECT_FALSE(tracker.eligible());
    const auto disabled_generation = tracker.generation();
    disabled.window++;
    disabled.video_id++;
    EXPECT_FALSE(tracker.update(disabled));
    EXPECT_EQ(tracker.generation(), disabled_generation);
  }

  TEST(HostSubtitleContextTest, AuthorityIdentityChangesRevokePreviousGeneration) {
    const auto original = browser_video();
    auto window_changed = original;
    ++window_changed.window;
    auto process_changed = original;
    ++process_changed.process_id;
    auto document_changed = original;
    ++document_changed.document_id;
    auto video_changed = original;
    ++video_changed.video_id;
    for (const auto changed : std::array {window_changed, process_changed, document_changed, video_changed}) {
      context::tracker_t tracker;
      ASSERT_TRUE(tracker.update(original));
      const auto submitted_generation = tracker.generation();
      EXPECT_TRUE(tracker.update(changed));
      EXPECT_FALSE(tracker.matches(submitted_generation));
      EXPECT_EQ(tracker.generation(), submitted_generation + 1u);
      EXPECT_FALSE(tracker.update(changed));
    }
  }

  TEST(HostSubtitleContextTest, VideoDesktopVideoCannotReauthorizePendingSubmission) {
    for (const auto video : std::array {browser_video(), video_player()}) {
      context::tracker_t tracker;
      ASSERT_TRUE(tracker.update(video));
      const auto pending_generation = tracker.generation();
      ASSERT_TRUE(tracker.update({}));
      const auto desktop_generation = tracker.generation();
      EXPECT_FALSE(tracker.matches(pending_generation));
      ASSERT_TRUE(tracker.update(video));
      EXPECT_TRUE(tracker.eligible());
      EXPECT_FALSE(tracker.matches(pending_generation));
      EXPECT_FALSE(tracker.matches(desktop_generation));
      EXPECT_EQ(tracker.generation(), pending_generation + 2u);
    }
  }

  TEST(HostSubtitleContextTest, RegistryReadinessAndLossAreEligibilityTransitions) {
    context::tracker_t tracker;
    // The same foreground window is disabled until registration evidence is ready.
    auto unavailable = video_player();
    unavailable.kind = context::kind_e::disabled;
    EXPECT_FALSE(tracker.update(unavailable));
    ASSERT_TRUE(tracker.update(video_player()));
    const auto ready_generation = tracker.generation();
    EXPECT_TRUE(tracker.eligible());
    ASSERT_TRUE(tracker.update(unavailable));
    EXPECT_FALSE(tracker.eligible());
    EXPECT_FALSE(tracker.matches(ready_generation));
  }

  TEST(HostSubtitleContextTest, MalformedOrUnknownEligibleIdentityFailsClosed) {
    for (const auto valid : std::array {browser_video(), video_player(), game_text()}) {
      auto missing_window = valid;
      missing_window.window = 0u;
      auto missing_process = valid;
      missing_process.process_id = 0u;
      auto unknown_kind = valid;
      unknown_kind.kind = static_cast<context::kind_e>(255u);
      for (const auto malformed : std::array {missing_window, missing_process, unknown_kind}) {
        context::tracker_t tracker;
        ASSERT_TRUE(tracker.update(valid));
        EXPECT_TRUE(tracker.update(malformed));
        EXPECT_FALSE(tracker.eligible());
        EXPECT_EQ(tracker.kind(), context::kind_e::disabled);
        EXPECT_FALSE(tracker.update({}));
      }
    }
    auto missing_document = browser_video();
    missing_document.document_id = 0;
    auto missing_video = browser_video();
    missing_video.video_id = 0;
    for (const auto malformed : std::array {missing_document, missing_video}) {
      context::tracker_t tracker;
      EXPECT_FALSE(tracker.update(malformed));
      EXPECT_FALSE(tracker.eligible());
    }
  }

  TEST(HostSubtitleContextTest, NativePlayerIgnoresBrowserIdentity) {
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(video_player()));
    const auto player_generation = tracker.generation();
    auto unrelated_browser_change = video_player();
    unrelated_browser_change.document_id = -99;
    unrelated_browser_change.video_id = -100;
    EXPECT_FALSE(tracker.update(unrelated_browser_change));
    EXPECT_EQ(tracker.generation(), player_generation);
    EXPECT_TRUE(tracker.eligible());
  }

  TEST(HostSubtitleContextTest, ForegroundAppNeedsTheOwnerSwitchAndRegistrationKeepsItsKind) {
    using context::kind_e;
    EXPECT_EQ(context::native_kind(false, false), kind_e::disabled);
    EXPECT_EQ(context::native_kind(false, true), kind_e::foreground_app);
    EXPECT_EQ(context::native_kind(true, false), kind_e::registered_video_player);
    EXPECT_EQ(context::native_kind(true, true), kind_e::registered_video_player);
    EXPECT_TRUE(context::is_native_kind(kind_e::foreground_app));
    EXPECT_TRUE(context::is_native_kind(kind_e::registered_video_player));
    EXPECT_FALSE(context::is_native_kind(kind_e::browser_video));
    EXPECT_FALSE(context::is_native_kind(kind_e::disabled));
    EXPECT_EQ(context::kind_name(kind_e::foreground_app), "foreground-app");
  }

  TEST(HostSubtitleContextTest, ForegroundAppIsARootAndProcessIdentity) {
    auto app = video_player();
    app.kind = context::kind_e::foreground_app;
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(app));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_EQ(tracker.kind(), context::kind_e::foreground_app);
    const auto generation = tracker.generation();
    auto browser_noise = app;
    browser_noise.document_id = 7;
    browser_noise.video_id = 8;
    EXPECT_FALSE(tracker.update(browser_noise));
    // The same window changing between player and plain application is a new context.
    EXPECT_TRUE(tracker.update(video_player()));
    EXPECT_FALSE(tracker.matches(generation));
    ASSERT_TRUE(tracker.update(app));
    auto other_process = app;
    ++other_process.process_id;
    EXPECT_TRUE(tracker.update(other_process));
    // Turning the switch off for the same window is a hard disable.
    other_process.kind = context::native_kind(false, false);
    EXPECT_TRUE(tracker.update(other_process));
    EXPECT_FALSE(tracker.eligible());
  }

  TEST(HostSubtitleContextTest, GameTextIsANativeKindThatNoOwnerSwitchSelects) {
    using context::kind_e;
    EXPECT_TRUE(context::is_native_kind(kind_e::game_text));
    EXPECT_EQ(context::kind_name(kind_e::game_text), "game-text");
    // Registration and the owner's switch never name a text game: only its helper's game does.
    for (const bool registered : {false, true}) {
      for (const bool owner_enabled : {false, true}) {
        EXPECT_NE(context::native_kind(registered, owner_enabled), kind_e::game_text);
      }
    }
  }

  TEST(HostSubtitleContextTest, ATextGameWithAHelperIsNeverAskedAboutInTheRegistryOrTheList) {
    using context::kind_e;
    constexpr std::uint64_t game_window = 0x5150u;
    constexpr std::uint32_t game = 0x7ffffe20u;
    // Its window in front is the one its text is taken for: the given-text context.
    const auto in_front = context::text_game_key(game_window, game, game_window, game);
    ASSERT_TRUE(in_front);
    EXPECT_EQ(*in_front, (context::key_t {kind_e::game_text, game_window, game}));
    // Another window of the game, as right after it made a new one: decided, and no context.
    // The registry and the owner's list are not asked, whatever they hold for its executable.
    const auto other_window = context::text_game_key(0x6160u, game, game_window, game);
    ASSERT_TRUE(other_window);
    EXPECT_EQ(other_window->kind, kind_e::disabled);
    const auto no_window_yet = context::text_game_key(game_window, game, 0u, game);
    ASSERT_TRUE(no_window_yet);
    EXPECT_EQ(no_window_yet->kind, kind_e::disabled);
    // Another process, or no text game with a helper in front: the ordinary rule decides.
    EXPECT_FALSE(context::text_game_key(game_window, game + 1u, game_window, game));
    EXPECT_FALSE(context::text_game_key(game_window, game, game_window, 0u));
    EXPECT_FALSE(context::text_game_key(game_window, 0u, game_window, 0u));
    // Handles are compared as the 32 bits they are in either process.
    EXPECT_TRUE(context::text_game_key(0xffffffff00005150ull, game, game_window, game)->kind == kind_e::game_text);
  }

  TEST(HostSubtitleContextTest, GameTextIsARootAndProcessIdentity) {
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(game_text()));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_EQ(tracker.kind(), context::kind_e::game_text);
    const auto generation = tracker.generation();
    // Browser identity is no part of it: the key is kept without one.
    auto browser_noise = game_text();
    browser_noise.document_id = 7;
    browser_noise.video_id = 8;
    EXPECT_FALSE(tracker.update(browser_noise));
    EXPECT_EQ(tracker.key(), game_text());
    EXPECT_EQ(tracker.key().document_id, 0);
    EXPECT_EQ(tracker.key().video_id, 0);
    EXPECT_TRUE(tracker.matches(generation));
    // The same window as a listed application or a player is another context: text the host
    // found there is not the text the game's helper gives, and the other way round.
    auto app = game_text();
    app.kind = context::kind_e::foreground_app;
    EXPECT_TRUE(tracker.update(app));
    EXPECT_FALSE(tracker.matches(generation));
    EXPECT_TRUE(tracker.update(game_text()));
    EXPECT_TRUE(tracker.update(video_player()));
    ASSERT_TRUE(tracker.update(game_text()));
    // Another window or process of a text game is another context.
    auto other_window = game_text();
    ++other_window.window;
    EXPECT_TRUE(tracker.update(other_window));
    auto other_process = other_window;
    ++other_process.process_id;
    EXPECT_TRUE(tracker.update(other_process));
    // It needs both a window and a process.
    auto no_window = game_text();
    no_window.window = 0u;
    EXPECT_TRUE(tracker.update(no_window));
    EXPECT_FALSE(tracker.eligible());
    auto no_process = game_text();
    no_process.process_id = 0u;
    EXPECT_FALSE(tracker.update(no_process));
    EXPECT_FALSE(tracker.eligible());
  }

  TEST(HostSubtitleContextTest, SignedBrowserIdentityIsPreserved) {
    auto video = browser_video();
    video.document_id = -35710;
    video.video_id = -35868;
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(video));
    EXPECT_TRUE(tracker.eligible());
    const auto generation = tracker.generation();
    EXPECT_FALSE(tracker.update(video));
    EXPECT_TRUE(tracker.matches(generation));
    video.video_id--;
    EXPECT_TRUE(tracker.update(video));
    EXPECT_FALSE(tracker.matches(generation));
  }

  TEST(HostSubtitleContextTest, PackedSubtitlePresentationCannotCrossGeometryOrModalTransitions) {
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(browser_video()));
    const auto semantic_generation = tracker.generation();
    const context::presentation_authority_t packed {5u, 6u, 7u, false};
    EXPECT_TRUE(packed.permits_packed_repeat(packed, true));
    for (const auto current : std::array {
           context::presentation_authority_t {8u, 6u, 7u, false},
           context::presentation_authority_t {5u, 8u, 7u, false},
           context::presentation_authority_t {5u, 6u, 8u, false},
           context::presentation_authority_t {0u, 0u, 8u, true},
         }) {
      // Semantic video memory survives, but old positioned packed pixels lose repeat authority
      // even if the captured RGB/source timestamp is unchanged or inference remains pending.
      EXPECT_FALSE(tracker.update(browser_video()));
      EXPECT_TRUE(tracker.matches(semantic_generation));
      EXPECT_FALSE(packed.permits_packed_repeat(current, true));
      EXPECT_TRUE(packed.permits_packed_repeat(current, false));
    }
    const context::presentation_authority_t modal {0u, 0u, 8u, true};
    EXPECT_TRUE(modal.permits_packed_repeat(modal, true));
    EXPECT_FALSE(modal.permits_packed_repeat(packed, true));
  }
}  // namespace

#include "src/platform/windows/subtitle_context_policy.h"

namespace {
  namespace foreground = platf::foreground_window;
  namespace dom = platf::video_dom;
  namespace policy = platf::subtitle_context_policy;
  using namespace std::chrono_literals;

  class BrowserSubtitleContextPolicyTest: public testing::Test {
  protected:
    const std::chrono::steady_clock::time_point now {10s};
    std::optional<std::chrono::steady_clock::time_point> content {now - 5ms};
    foreground::capture_target_t target {
      .screen_rect = {0, 0, 1920, 1080}, .width = 1920, .height = 1080, .monitor = 0x200u,
    };
    foreground::snapshot_t root {
      .status = foreground::status_e::ok, .generation = 5u, .window = 0x100u,
      .process_id = 42u, .monitor = 0x200u, .monitor_screen_rect = {0, 0, 1920, 1080},
      .client_screen_rect = {-100, 50, 1850, 1040},
      .frame_screen_rect = {-110, 20, 1860, 1050},
      .observed_at = now - 1ms, .geometry_valid_since = now - 1s,
    };
    dom::snapshot_t browser {
      .status = dom::status_e::ok, .generation = 9u, .helper_sequence = 3u,
      .window = 0x100u, .process_id = 42u, .document_id = 7, .video_id = 8,
      .screen_rect = {200, 200, 1600, 900},
      .received_at = now - 100ms, .geometry_valid_since = now - 1s,
    };

    policy::evaluation_t evaluate(
      const std::uint64_t epoch = 4u,
      const context::key_t previous_context = {}
    ) {
      const auto client_mapping = foreground::map_to_capture(root, target);
      return policy::evaluate(&root, static_cast<bool>(client_mapping), client_mapping, &browser, epoch,
        {target.screen_rect.left, target.screen_rect.top, target.screen_rect.right, target.screen_rect.bottom},
        target.width, target.height, content, now, previous_context);
    }

    void begin_modal_move() {
      root.status = foreground::status_e::interactive_move_size;
      root.generation = 0u;
      root.monitor = 0u;
      root.monitor_screen_rect = {};
      root.client_screen_rect = {};
      root.content_screen_rect = {};
      root.frame_screen_rect = {};
      root.geometry_valid_since = {};
    }

    void expect_disabled() {
      const auto result = evaluate();
      EXPECT_EQ(result.browser_key.kind, context::kind_e::disabled);
      context::tracker_t tracker;
      EXPECT_FALSE(tracker.update(result.browser_key));
      EXPECT_FALSE(tracker.eligible());
    }
  };

  TEST_F(BrowserSubtitleContextPolicyTest, LoadingKeepsDepthAndOnlyFreshClipPixelsCanRestoreSubtitles) {
    browser.media_id = 41;
    browser.media_valid_since = now - 100ms;
    const auto first = evaluate();
    ASSERT_EQ(first.browser_key.video_id, 41);
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(first.browser_key));
    const auto old_generation = tracker.generation();
    browser.media_id = 0;
    browser.media_valid_since = {};
    const auto loading = evaluate();
    ASSERT_TRUE(loading.browser_mapping);
    EXPECT_EQ(loading.browser_mapping->capture_pixels, browser.screen_rect);
    EXPECT_FALSE(loading.registered_player_candidate);
    EXPECT_TRUE(tracker.update(loading.browser_key));
    EXPECT_FALSE(tracker.eligible());
    EXPECT_FALSE(tracker.matches(old_generation));
    browser.media_id = 42;
    browser.media_valid_since = now - 2ms;
    expect_disabled();
    content = now - 1ms;
    const auto ready = evaluate();
    EXPECT_EQ(ready.browser_key.video_id, 42);
    EXPECT_TRUE(tracker.update(ready.browser_key));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_FALSE(tracker.matches(old_generation));
    // A fast change may coalesce the loading notification before capture.
    browser.media_id = 43;
    EXPECT_TRUE(tracker.update(evaluate().browser_key));
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ContainedDomVideoSurvivesPartiallyOutsideClient) {
    const auto client = foreground::map_to_capture(root, target);
    ASSERT_EQ(client.status, foreground::mapping_status_e::partially_outside_capture);
    ASSERT_FALSE(client);
    ASSERT_TRUE(foreground::usable_for_content(root, content, now));
    const auto video = dom::map_screen_rect_to_capture(browser.screen_rect, {0, 0, 1920, 1080}, 1920, 1080);
    ASSERT_TRUE(video);
    EXPECT_EQ(video.capture_pixels, browser.screen_rect);
    const auto result = evaluate();
    EXPECT_TRUE(result.foreground_usable);
    EXPECT_TRUE(result.browser_identity_matches);
    EXPECT_TRUE(result.browser_usable);
    ASSERT_TRUE(result.browser_mapping);
    EXPECT_TRUE(*result.browser_mapping);
    EXPECT_EQ(result.browser_mapping->capture_pixels, video.capture_pixels);
    EXPECT_FALSE(result.registered_player_candidate);
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(result.browser_key));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_EQ(tracker.kind(), context::kind_e::browser_video);
    EXPECT_EQ(result.browser_key, (context::key_t {context::kind_e::browser_video, 0x100u, 42u, 7, 8}));
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ContainedClientKeepsSameBrowserKeyAndNativeFallback) {
    const auto clipped_key = evaluate().browser_key;
    root.client_screen_rect.left = 100;
    root.frame_screen_rect.left = 90;
    ASSERT_TRUE(foreground::map_to_capture(root, target));
    EXPECT_EQ(evaluate().browser_key, clipped_key);
    const auto native = policy::evaluate(&root, true, foreground::map_to_capture(root, target), nullptr, 0u, {0, 0, 1920, 1080}, 1920, 1080, content, now);
    EXPECT_TRUE(native.foreground_usable);
    EXPECT_TRUE(native.registered_player_candidate);
    root.client_screen_rect.left = -100;
    root.frame_screen_rect.left = -110;
    const bool client_mapped = static_cast<bool>(foreground::map_to_capture(root, target));
    ASSERT_FALSE(client_mapped);
    const auto clipped_native = policy::evaluate(&root, client_mapped, foreground::map_to_capture(root, target), nullptr, 0u,
      {0, 0, 1920, 1080}, 1920, 1080, content, now);
    EXPECT_TRUE(clipped_native.foreground_usable);
    EXPECT_FALSE(clipped_native.registered_player_candidate);
    // A client that reaches past the output by no more than a fiftieth of its width keeps its
    // region, mapped to its visible part, and with it the native candidate.
    root.client_screen_rect.left = -30;
    root.frame_screen_rect.left = -40;
    const auto overhanging = foreground::map_to_capture(root, target);
    ASSERT_TRUE(overhanging);
    EXPECT_EQ(overhanging.capture_pixels, (foreground::rect_t {0, 50, 1850, 1040}));
    const auto overhanging_native = policy::evaluate(&root, true, overhanging, nullptr, 0u, {0, 0, 1920, 1080}, 1920, 1080, content, now);
    EXPECT_TRUE(overhanging_native.foreground_usable);
    EXPECT_TRUE(overhanging_native.foreground_target_usable);
    EXPECT_TRUE(overhanging_native.registered_player_candidate);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, CausalGeometryRunsKeepSemanticVideoContext) {
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(evaluate().browser_key));
    const auto accepted_generation = tracker.generation();
    root.generation++;
    root.client_screen_rect.left += 20;
    root.client_screen_rect.right += 20;
    root.frame_screen_rect.left += 20;
    root.frame_screen_rect.right += 20;
    root.geometry_valid_since = now - 10ms;
    browser.generation++;
    browser.screen_rect.left += 20;
    browser.screen_rect.right += 20;
    browser.geometry_valid_since = now - 10ms;
    EXPECT_FALSE(tracker.update(evaluate(5u).browser_key));
    EXPECT_TRUE(tracker.matches(accepted_generation));
    // A resized analysis domain still has its independent depth-history reset. Its causal
    // geometry run alone does not change which semantic video owns the subtitle context.
    root.generation++;
    root.client_screen_rect.right -= 100;
    root.frame_screen_rect.right -= 100;
    browser.generation++;
    browser.screen_rect.right -= 100;
    browser.screen_rect.bottom -= 50;
    EXPECT_FALSE(tracker.update(evaluate(6u).browser_key));
    EXPECT_TRUE(tracker.matches(accepted_generation));
  }

  TEST_F(BrowserSubtitleContextPolicyTest, SemanticVideoChangesRevokeContextEvenWithSameGeometryEpoch) {
    for (const bool change_document : {false, true}) {
      context::tracker_t tracker;
      ASSERT_TRUE(tracker.update(evaluate().browser_key));
      const auto accepted_generation = tracker.generation();
      if (change_document) browser.document_id++;
      else browser.video_id++;
      ASSERT_TRUE(tracker.update(evaluate().browser_key));
      EXPECT_TRUE(tracker.eligible());
      EXPECT_FALSE(tracker.matches(accepted_generation));
    }
  }

  TEST_F(BrowserSubtitleContextPolicyTest, OutsideVideoAndInvalidCaptureStayDisabled) {
    browser.screen_rect.left = -2;
    ASSERT_EQ(dom::map_screen_rect_to_capture(browser.screen_rect, {0, 0, 1920, 1080}, 1920, 1080).status,
      dom::mapping_status_e::outside_capture);
    expect_disabled();
    browser.screen_rect.left = 200;
    target.width = 1919;
    EXPECT_EQ(foreground::map_to_capture(root, target).status, foreground::mapping_status_e::invalid_capture_target);
    EXPECT_FALSE(evaluate().foreground_target_usable);
    EXPECT_FALSE(evaluate().browser_mapping);
    expect_disabled();
  }

  TEST_F(BrowserSubtitleContextPolicyTest, WrongIdentityOrMissingBrowserAuthorityStaysDisabled) {
    browser.process_id++;
    expect_disabled();
    browser.process_id--;
    browser.window++;
    expect_disabled();
    browser.window--;
    EXPECT_EQ(evaluate(0u).browser_key.kind, context::kind_e::disabled);
    const auto missing_root = policy::evaluate(nullptr, false, foreground::map_to_capture(root, target), &browser, 4u,
      {0, 0, 1920, 1080}, 1920, 1080, content, now);
    EXPECT_FALSE(missing_root.foreground_usable);
    EXPECT_EQ(missing_root.browser_key.kind, context::kind_e::disabled);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, InteractiveMoveStaleAndNoncausalContentStayDisabled) {
    root.status = foreground::status_e::interactive_move_size;
    expect_disabled();
    root.status = foreground::status_e::ok;
    root.observed_at = now - 251ms;
    expect_disabled();
    root.observed_at = now - 1ms;
    browser.received_at = now - 2501ms;
    expect_disabled();
    browser.received_at = now - 100ms;
    root.geometry_valid_since = *content + 1ms;
    expect_disabled();
    root.geometry_valid_since = now - 1s;
    browser.geometry_valid_since = *content + 1ms;
    expect_disabled();
    browser.geometry_valid_since = now - 1s;
    content = now + 1ms;
    expect_disabled();
    content.reset();
    expect_disabled();
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ModalMoveRetainsFreshBrowserIdentityWithoutGeometryAuthority) {
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(evaluate().browser_key));
    const auto accepted_generation = tracker.generation();
    const auto previous = tracker.key();
    begin_modal_move();
    // A current heartbeat may report the video's new position before the captured pixels.
    // Retention uses only its fresh semantic identity, never that unproven rectangle.
    browser.screen_rect.left += 30;
    browser.screen_rect.right += 30;
    browser.geometry_valid_since = now;
    const auto retained = evaluate(0u, previous);
    EXPECT_TRUE(retained.retained_for_interactive_move_size);
    EXPECT_FALSE(retained.foreground_usable);
    EXPECT_FALSE(retained.foreground_target_usable);
    EXPECT_FALSE(retained.browser_mapping);
    EXPECT_FALSE(retained.registered_player_candidate);
    EXPECT_EQ(retained.browser_key, previous);
    EXPECT_EQ(evaluate(99u, previous).browser_key, previous);
    EXPECT_FALSE(tracker.update(retained.browser_key));
    EXPECT_TRUE(tracker.matches(accepted_generation));
    EXPECT_EQ(models::select_depth_optional_work_mode(true, false, retained.retained_for_interactive_move_size),
      models::depth_optional_work_mode_e::suppress_subtitle);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ModalMoveCannotAdmitAnUnseenContextOrReviveLostAuthority) {
    const auto previous = evaluate().browser_key;
    begin_modal_move();
    EXPECT_FALSE(evaluate(0u).retained_for_interactive_move_size);
    EXPECT_EQ(evaluate(0u).browser_key.kind, context::kind_e::disabled);
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(previous));
    const auto accepted_generation = tracker.generation();
    browser.received_at = now - 2501ms;
    ASSERT_TRUE(tracker.update(evaluate(0u, tracker.key()).browser_key));
    EXPECT_FALSE(tracker.matches(accepted_generation));
    browser.received_at = now;
    EXPECT_FALSE(evaluate(0u, tracker.key()).retained_for_interactive_move_size);
    EXPECT_EQ(evaluate(0u, tracker.key()).browser_key.kind, context::kind_e::disabled);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ResizeRecoversAfterChangedHelperWithFreshCausalGeometry) {
    target = {{0, 0, 3840, 2160}, 3840, 2160, 0x200u, true};
    root.monitor_screen_rect = target.screen_rect;
    root.client_screen_rect = {1449, 295, 3568, 2032};
    root.frame_screen_rect = {1439, 265, 3578, 2042};
    browser.screen_rect = {1626, 704, 3367, 1680};
    const auto initial_root = root;
    const auto initial_browser = browser;
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(evaluate().browser_key));
    ASSERT_TRUE(tracker.eligible());
    const auto initial_key = tracker.key();
    const auto pending_generation = tracker.generation();
    const context::presentation_authority_t packed {root.generation, root.generation, 4u, false};

    begin_modal_move();
    const auto retained = evaluate(0u, tracker.key());
    ASSERT_TRUE(retained.retained_for_interactive_move_size);
    EXPECT_FALSE(tracker.update(retained.browser_key));
    browser = {.status = dom::status_e::changed, .generation = 10u,
      .helper_sequence = 8u, .received_at = now - 4ms};
    const auto changed = evaluate(0u, tracker.key());
    EXPECT_FALSE(changed.retained_for_interactive_move_size);
    ASSERT_TRUE(tracker.update(changed.browser_key));
    EXPECT_FALSE(tracker.eligible());
    EXPECT_FALSE(tracker.matches(pending_generation));

    // Even a positive helper heartbeat cannot revive a lost context inside the modal loop.
    browser = initial_browser;
    browser.generation++;
    browser.helper_sequence = 9u;
    browser.screen_rect = {2000, 400, 3760, 1390};
    browser.received_at = now - 1ms;
    browser.geometry_valid_since = now - 1ms;
    EXPECT_EQ(evaluate(0u, tracker.key()).browser_key.kind, context::kind_e::disabled);

    root = initial_root;
    root.generation++;
    root.client_screen_rect = {1922, 0, 3838, 2086};
    root.frame_screen_rect = {1912, -30, 3848, 2096};
    root.geometry_valid_since = now - 3ms;
    // Old content predates the new foreground run. A later frame can authenticate the root
    // while still predating the helper's new geometry run; both cases remain disabled.
    EXPECT_FALSE(evaluate(6u, tracker.key()).foreground_usable);
    EXPECT_EQ(evaluate(6u, tracker.key()).browser_key.kind, context::kind_e::disabled);
    content = now - 2ms;
    const auto premature = evaluate(6u, tracker.key());
    EXPECT_TRUE(premature.foreground_usable);
    EXPECT_FALSE(premature.browser_usable);
    EXPECT_EQ(premature.browser_key.kind, context::kind_e::disabled);

    content = now;
    browser.received_at = now - 2501ms;
    EXPECT_EQ(evaluate(6u, tracker.key()).browser_key.kind, context::kind_e::disabled);
    browser.received_at = now - 1ms;
    browser.window++;
    EXPECT_FALSE(evaluate(6u, tracker.key()).browser_identity_matches);
    EXPECT_EQ(evaluate(6u, tracker.key()).browser_key.kind, context::kind_e::disabled);
    browser.window = root.window;
    const auto recovered = evaluate(6u, tracker.key());
    EXPECT_TRUE(recovered.foreground_usable);
    EXPECT_TRUE(recovered.browser_usable);
    ASSERT_TRUE(recovered.browser_mapping);
    EXPECT_TRUE(*recovered.browser_mapping);
    EXPECT_FALSE(recovered.retained_for_interactive_move_size);
    EXPECT_EQ(recovered.browser_key, initial_key);
    ASSERT_TRUE(tracker.update(recovered.browser_key));
    EXPECT_TRUE(tracker.eligible());
    EXPECT_FALSE(tracker.matches(pending_generation));
    const context::presentation_authority_t current {root.generation, root.generation, 6u, false};
    EXPECT_FALSE(packed.permits_packed_repeat(current, true));
    EXPECT_FALSE(tracker.update(evaluate(6u, tracker.key()).browser_key));
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ModalMoveRejectsStaleReplacedOrUnavailableBrowserAuthority) {
    const auto previous = evaluate().browser_key;
    begin_modal_move();
    const auto original_root = root;
    const auto original_browser = browser;
    const auto expect_lost = [&]() {
      for (const auto geometry_epoch : {0u, 99u}) {
        const auto rejected = evaluate(geometry_epoch, previous);
        EXPECT_FALSE(rejected.retained_for_interactive_move_size);
        EXPECT_EQ(rejected.browser_key.kind, context::kind_e::disabled);
        EXPECT_FALSE(rejected.registered_player_candidate);
      }
    };
    root.observed_at = now - 251ms;
    expect_lost();
    root.observed_at = now + 1ms;
    expect_lost();
    root = original_root;
    root.window++;
    expect_lost();
    root = original_root;
    root.process_id++;
    expect_lost();
    root = original_root;
    browser.document_id++;
    expect_lost();
    browser = original_browser;
    browser.video_id++;
    expect_lost();
    browser = original_browser;
    browser.status = dom::status_e::stopped;
    expect_lost();
    browser = original_browser;
    browser.received_at = now - 2501ms;
    expect_lost();
    browser.received_at = now + 1ms;
    expect_lost();
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ModalNativePlayerRequiresAnExistingMatchingRegisteredContext) {
    root.client_screen_rect.left = 100;
    root.frame_screen_rect.left = 90;
    context::tracker_t tracker;
    const context::key_t player {context::kind_e::registered_video_player, root.window, root.process_id};
    ASSERT_TRUE(tracker.update(player));
    const auto accepted_generation = tracker.generation();
    begin_modal_move();
    const auto retained = evaluate(0u, tracker.key());
    EXPECT_TRUE(retained.registered_player_candidate);
    EXPECT_TRUE(retained.retained_for_interactive_move_size);
    EXPECT_FALSE(retained.browser_mapping);
    EXPECT_FALSE(tracker.update(player));
    EXPECT_TRUE(tracker.matches(accepted_generation));
    EXPECT_FALSE(evaluate(0u).registered_player_candidate);
    root.process_id++;
    EXPECT_FALSE(evaluate(0u, tracker.key()).registered_player_candidate);
    root.process_id--;
    root.observed_at = now - 251ms;
    EXPECT_FALSE(evaluate(0u, tracker.key()).registered_player_candidate);
    root.observed_at = now - 1ms;
    // Loss of current registry membership still makes the caller select hard disable.
    EXPECT_TRUE(tracker.update({}));
    EXPECT_FALSE(evaluate(0u, tracker.key()).registered_player_candidate);
    EXPECT_FALSE(tracker.matches(accepted_generation));
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ModalForegroundAppRetainsOnlyItsOwnExistingContext) {
    root.client_screen_rect.left = 100;
    root.frame_screen_rect.left = 90;
    context::tracker_t tracker;
    const context::key_t app {context::kind_e::foreground_app, root.window, root.process_id};
    ASSERT_TRUE(tracker.update(app));
    begin_modal_move();
    const auto retained = evaluate(0u, tracker.key());
    EXPECT_TRUE(retained.registered_player_candidate);
    EXPECT_TRUE(retained.retained_for_interactive_move_size);
    EXPECT_FALSE(retained.browser_mapping);
    // The modal loop cannot admit a foreground app that was not already admitted.
    EXPECT_FALSE(evaluate(0u).registered_player_candidate);
    root.window++;
    EXPECT_FALSE(evaluate(0u, tracker.key()).registered_player_candidate);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ModalGameTextRetainsOnlyItsOwnExistingContext) {
    root.client_screen_rect.left = 100;
    root.frame_screen_rect.left = 90;
    context::tracker_t tracker;
    const context::key_t game {context::kind_e::game_text, root.window, root.process_id};
    ASSERT_TRUE(tracker.update(game));
    const auto accepted_generation = tracker.generation();
    begin_modal_move();
    // A text game dragged by its title bar keeps its context as the other native kinds do; the
    // caller still rechecks that its helper's game is the one in front.
    const auto retained = evaluate(0u, tracker.key());
    EXPECT_TRUE(retained.registered_player_candidate);
    EXPECT_TRUE(retained.retained_for_interactive_move_size);
    EXPECT_FALSE(retained.browser_mapping);
    EXPECT_FALSE(tracker.update(game));
    EXPECT_TRUE(tracker.matches(accepted_generation));
    // The modal loop cannot admit a text game that was not already admitted.
    EXPECT_FALSE(evaluate(0u).registered_player_candidate);
    root.process_id++;
    EXPECT_FALSE(evaluate(0u, tracker.key()).registered_player_candidate);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, FullscreenClaimStillRequiresWholeCapture) {
    browser.status = dom::status_e::ok_fullscreen;
    const auto fullscreen = evaluate();
    ASSERT_TRUE(fullscreen.browser_mapping);
    EXPECT_TRUE(*fullscreen.browser_mapping);
    EXPECT_FALSE(fullscreen.fullscreen_match);
    expect_disabled();
    browser.screen_rect = {0, 0, 1920, 1080};
    EXPECT_EQ(evaluate().browser_key.kind, context::kind_e::browser_video);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, VerifiedWindowedFullClientVideoCanAuthorizeSubcaptureViewport) {
    root.client_screen_rect = {200, 100, 1600, 900};
    root.frame_screen_rect = {190, 70, 1610, 910};
    browser.screen_rect = {200, 100, 1600, 900};
    ASSERT_TRUE(foreground::map_to_capture(root, target));
    const auto windowed = evaluate();
    ASSERT_TRUE(windowed.browser_mapping);
    EXPECT_TRUE(*windowed.browser_mapping);
    EXPECT_TRUE(windowed.fullscreen_match);
    EXPECT_EQ(windowed.browser_key.kind, context::kind_e::browser_video);
    // An independently verified viewport remains valid when it also fills the whole output.
    root.client_screen_rect = target.screen_rect;
    root.frame_screen_rect = target.screen_rect;
    browser.screen_rect = {0, 0, 1920, 1080};
    EXPECT_EQ(evaluate().browser_key.kind, context::kind_e::browser_video);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, StallRetainsOnlyAnAdmittedClipAndWaitsForFreshPixelsOnResume) {
    browser.media_id = 41;
    browser.media_valid_since = now - 500ms;
    const auto previous = evaluate().browser_key;
    ASSERT_EQ(previous.kind, context::kind_e::browser_video);
    browser.buffering = true;
    EXPECT_EQ(evaluate().browser_key.kind, context::kind_e::disabled);
    const auto stalled = evaluate(5u, previous);
    EXPECT_EQ(stalled.browser_key, previous);
    EXPECT_TRUE(stalled.retained_for_buffering);
    EXPECT_FALSE(stalled.retained_for_browser_geometry);
    ASSERT_TRUE(stalled.browser_mapping);
    EXPECT_EQ(stalled.browser_mapping->capture_pixels, browser.screen_rect);
    browser.media_id = 42;
    EXPECT_EQ(evaluate(5u, previous).browser_key.kind, context::kind_e::disabled);
    browser.media_id = 41;
    browser.buffering = false;
    browser.received_at = browser.resumed_at = now - 1ms;
    EXPECT_TRUE(evaluate(6u, previous).retained_for_buffering);
    EXPECT_EQ(evaluate(6u).browser_key.kind, context::kind_e::disabled);
    content = browser.resumed_at;
    const auto resumed = evaluate(6u, previous);
    EXPECT_FALSE(resumed.retained_for_buffering);
    EXPECT_EQ(resumed.browser_key, previous);
    EXPECT_TRUE(resumed.browser_usable);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ScrollKeepsReadyClipButNeverProjectsNewBoundsOntoOldPixels) {
    using work = models::depth_optional_work_mode_e;
    browser.media_id = 41;
    browser.media_valid_since = now - 500ms;
    content = now - 200ms;
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(evaluate().browser_key));
    const auto generation = tracker.generation();
    const context::presentation_authority_t packed {.browser_epoch = 4u};
    auto moved_at = *content;
    for (const auto lag : {1ms, 11ms, 25ms, 41ms}) {
      moved_at += 50ms;
      content = moved_at - lag;
      browser.screen_rect.top -= 50;
      browser.screen_rect.bottom -= 50;
      browser.geometry_valid_since = browser.received_at = moved_at;
      const auto epoch = ++browser.generation;
      const auto gap = evaluate(epoch, tracker.key());
      EXPECT_TRUE(gap.retained_for_browser_geometry);
      EXPECT_FALSE(gap.browser_usable);
      EXPECT_FALSE(gap.browser_mapping);
      EXPECT_FALSE(gap.registered_player_candidate);
      EXPECT_FALSE(tracker.update(gap.browser_key));
      EXPECT_TRUE(tracker.matches(generation));
      EXPECT_FALSE(packed.permits_packed_repeat({.browser_epoch = epoch}, true));
      EXPECT_EQ(models::select_depth_optional_work_mode(false, false, tracker.eligible(), gap.retained_for_browser_geometry),
        work::suppress_subtitle);
      EXPECT_EQ(models::select_depth_optional_work_mode(false, true, tracker.eligible(), gap.retained_for_browser_geometry),
        work::disable_subtitle);
      EXPECT_EQ(evaluate(epoch).browser_key.kind, context::kind_e::disabled);
      content = moved_at;
      const auto matched = evaluate(epoch, tracker.key());
      EXPECT_FALSE(matched.retained_for_browser_geometry);
      ASSERT_TRUE(matched.browser_mapping);
      EXPECT_EQ(matched.browser_mapping->capture_pixels, browser.screen_rect);
      EXPECT_FALSE(tracker.update(matched.browser_key));
      EXPECT_TRUE(tracker.matches(generation));
      EXPECT_EQ(models::select_depth_optional_work_mode(false, false, tracker.eligible(), matched.retained_for_browser_geometry),
        work::ordinary);
    }
  }

  TEST_F(BrowserSubtitleContextPolicyTest, ScrollCannotBridgeLostAuthorityOrAReplacedClip) {
    browser.media_id = 41;
    browser.media_valid_since = now - 500ms;
    const auto previous = evaluate().browser_key;
    ASSERT_EQ(previous.kind, context::kind_e::browser_video);
    browser.geometry_valid_since = browser.received_at = now;
    browser.screen_rect.top = 0;
    const auto moved = browser;
    ASSERT_TRUE(evaluate(5u, previous).retained_for_browser_geometry);
    EXPECT_EQ(evaluate(0u, previous).browser_key.kind, context::kind_e::disabled);
    const auto reject = [&] {
      const auto result = evaluate(5u, previous);
      EXPECT_EQ(result.browser_key.kind, context::kind_e::disabled);
      EXPECT_FALSE(result.retained_for_browser_geometry);
      EXPECT_FALSE(result.browser_mapping);
      EXPECT_FALSE(result.registered_player_candidate);
      browser = moved;
    };
    ++browser.document_id;
    reject();
    ++browser.video_id;
    reject();
    browser.media_id = 42;
    reject();
    browser.media_id = 0;
    reject();
    browser.media_valid_since = now - 100ms;
    reject();
    browser.status = dom::status_e::no_video;
    reject();
    browser.status = dom::status_e::ok_fullscreen;
    reject();
    browser.screen_rect.left = -20;
    reject();
    browser.received_at = now - 3s;
    reject();
    content = browser.media_valid_since - 1ms;
    reject();
    content.reset();
    reject();
    content = now;
    browser.media_valid_since = now;
    EXPECT_NE(evaluate(5u, previous).browser_key, previous);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, NoncausalBrowserRevokesPreviousContextWithoutNativeFallback) {
    root.client_screen_rect.left = 100;
    root.frame_screen_rect.left = 90;
    context::tracker_t tracker;
    ASSERT_TRUE(tracker.update(evaluate().browser_key));
    const auto accepted_generation = tracker.generation();
    browser.received_at = now - 1ms;
    browser.geometry_valid_since = now - 1ms;
    const auto rejected = evaluate(5u, tracker.key());
    EXPECT_FALSE(rejected.registered_player_candidate);
    ASSERT_TRUE(tracker.update(rejected.browser_key));
    EXPECT_FALSE(tracker.eligible());
    EXPECT_FALSE(tracker.matches(accepted_generation));
  }

  TEST_F(BrowserSubtitleContextPolicyTest, RealManual139GeometryRemainsBrowserEligible) {
    target = {{0, 0, 3840, 2160}, 3840, 2160, 0x200u, true};
    root.window = 0x140B14u;
    root.process_id = 3172u;
    root.generation = 8u;
    root.monitor_screen_rect = target.screen_rect;
    root.client_screen_rect = {875, 10, 3949, 1739};
    root.frame_screen_rect = {865, -20, 3959, 1749};
    browser.window = root.window;
    browser.process_id = root.process_id;
    browser.document_id = -35710;
    browser.video_id = -35868;
    browser.screen_rect = {1089, 425, 2984, 1492};
    browser.received_at = now - 426ms;
    browser.geometry_valid_since = now - 223208ms;
    content = now;
    ASSERT_EQ(foreground::map_to_capture(root, target).status, foreground::mapping_status_e::partially_outside_capture);
    const auto result = evaluate();
    EXPECT_TRUE(result.foreground_target_usable);
    EXPECT_EQ(result.browser_key.kind, context::kind_e::browser_video);
    EXPECT_EQ(result.browser_key.window, root.window);
    EXPECT_EQ(result.browser_key.process_id, root.process_id);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, SpanningBrowserCanAuthorizeVideoOnOutputOtherThanItsRootMonitor) {
    root.monitor = 0x201u;
    root.monitor_screen_rect = {1920, 0, 3840, 1080};
    root.client_screen_rect = {100, 50, 4000, 1040};
    root.frame_screen_rect = {90, 20, 4010, 1050};
    ASSERT_EQ(foreground::map_to_capture(root, target).status, foreground::mapping_status_e::monitor_mismatch);
    const auto spanning = evaluate();
    EXPECT_TRUE(spanning.foreground_target_usable);
    EXPECT_TRUE(spanning.browser_identity_matches);
    EXPECT_TRUE(spanning.browser_usable);
    ASSERT_TRUE(spanning.browser_mapping);
    EXPECT_TRUE(*spanning.browser_mapping);
    EXPECT_EQ(spanning.browser_key.kind, context::kind_e::browser_video);
    EXPECT_FALSE(spanning.registered_player_candidate);
    // Generic/native authority still cannot use the other monitor's root.
    const auto native = policy::evaluate(&root, false, foreground::map_to_capture(root, target), nullptr, 0u, {0, 0, 1920, 1080}, 1920, 1080, content, now);
    EXPECT_FALSE(native.foreground_target_usable);
    EXPECT_FALSE(native.registered_player_candidate);

    browser.screen_rect = {2200, 200, 3600, 900};
    const auto disjoint_video = evaluate();
    ASSERT_TRUE(disjoint_video.browser_mapping);
    EXPECT_EQ(disjoint_video.browser_mapping->status, dom::mapping_status_e::outside_capture);
    expect_disabled();
    browser.screen_rect = {200, 200, 1600, 900};
    browser.received_at = now - 2501ms;
    EXPECT_FALSE(evaluate().browser_usable);
    expect_disabled();
    browser.received_at = now - 100ms;
    browser.geometry_valid_since = *content + 1ms;
    EXPECT_FALSE(evaluate().browser_usable);
    expect_disabled();
    browser.geometry_valid_since = now - 1s;
    browser.process_id++;
    EXPECT_FALSE(evaluate().browser_identity_matches);
    expect_disabled();
    browser.process_id--;
    EXPECT_FALSE(evaluate(0u).foreground_target_usable);
    EXPECT_EQ(evaluate(0u).browser_key.kind, context::kind_e::disabled);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, DistinctExactCloneMonitorRemainsEligible) {
    target.monitor = 0x201u;
    root.monitor_screen_rect = target.screen_rect;
    ASSERT_EQ(foreground::map_to_capture(root, target).status, foreground::mapping_status_e::partially_outside_capture);
    EXPECT_EQ(evaluate().browser_key.kind, context::kind_e::browser_video);
    root.client_screen_rect.left = 100;
    root.frame_screen_rect.left = 90;
    ASSERT_TRUE(foreground::map_to_capture(root, target));
    EXPECT_EQ(evaluate().browser_key.kind, context::kind_e::browser_video);
  }

  TEST_F(BrowserSubtitleContextPolicyTest, UnsupportedOrientationExtentAndFailedTargetStayDisabled) {
    // Exercise invalid targets even when the root belongs mostly to another output.
    root.monitor = 0x201u;
    root.monitor_screen_rect = {1920, 0, 3840, 1920};
    // Covers180 degrees and square90 degrees: matching extents alone never grant orientation.
    for (const auto square : {false, true}) {
      target.identity_orientation = false;
      if (square) {
        target.screen_rect = {0, 0, 1920, 1920};
        target.height = 1920;
      }
      ASSERT_EQ(foreground::map_to_capture(root, target).status, foreground::mapping_status_e::unsupported_orientation);
      EXPECT_FALSE(evaluate().foreground_target_usable);
      EXPECT_FALSE(evaluate().browser_mapping);
      expect_disabled();
    }
    target.identity_orientation = true;
    target.width--;
    ASSERT_EQ(foreground::map_to_capture(root, target).status, foreground::mapping_status_e::invalid_capture_target);
    expect_disabled();
    target.width++;
    // Failed GetDesc must remain invalid even if COM wrote apparently valid output coordinates.
    const foreground::mapping_result_t failed_target {.status = foreground::mapping_status_e::invalid_capture_target};
    const auto rejected = policy::evaluate(&root, false, failed_target, &browser, 4u, {0, 0, 1920, 1920}, 1920, 1920, content, now);
    EXPECT_FALSE(rejected.foreground_target_usable);
    EXPECT_FALSE(rejected.browser_mapping);
    EXPECT_EQ(rejected.browser_key.kind, context::kind_e::disabled);
  }
}  // namespace
