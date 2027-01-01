/**
 * @file tests/unit/test_picture_visibility.cpp
 * @brief Verify desktop Z-order and picture coverage without taking focus.
 */

#include <gtest/gtest.h>

#include "src/platform/windows/picture_visibility.h"
#include "src/platform/windows/foreground_window_region.h"

namespace {
  using platf::picture_visibility::uncovered;
  namespace fg = platf::foreground_window;

  TEST(PictureVisibilityRouting, ActiveWindowOnAnotherOutputCannotSeedACompetingRoot) {
    // The capture is deliberately outside the virtual desktop. This test
    // does not require activation, moving another window, or a second monitor.
    const fg::rect_t output {-10000000, -10000000, -9998720, -9999280};
    const auto discovery = fg::sample_picture_root({}, output, nullptr);
    EXPECT_FALSE(fg::carries_geometry(discovery.root.status));
    fg::continuity_tracker_t tracker;
    const auto prior = tracker.update(discovery.root);
    const auto checked = fg::sample_picture_root({prior.window, prior.process_id}, output, &prior);
    EXPECT_FALSE(fg::carries_geometry(checked.root.status));
  }

  // Keep the test windows off the virtual screen and out of the taskbar. Use a
  // different window for each layer so no activation or input events are needed.
  class PictureVisibility: public testing::Test {
  protected:
    static constexpr RECT picture {-20100, -20100, -19800, -19900};

    static HWND popup(const int left, const DWORD style = 0) {
      return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | style, L"Static", L"",
                             WS_POPUP, left, -20200, 640, 480, nullptr, nullptr, nullptr, nullptr);
    }

    static bool show(const HWND window) {
      return SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                          SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW) != FALSE;
    }

    void SetUp() override {
      previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      ASSERT_NE(nullptr, previous);
      owner = popup(-20200);
      ASSERT_NE(nullptr, owner);
      ASSERT_TRUE(show(owner));
      ASSERT_TRUE(uncovered(owner, picture));
    }

    void TearDown() override {
      if (cover) DestroyWindow(cover);
      if (owner) DestroyWindow(owner);
      if (previous) SetThreadDpiAwarenessContext(previous);
    }

    DPI_AWARENESS_CONTEXT previous {};
    HWND owner {};
    HWND cover {};

    fg::observation_t observation() const {
      const fg::rect_t box {-20200, -20200, -19560, -19720};
      return {.status = fg::status_e::ok,
              .window = reinterpret_cast<std::uintptr_t>(owner),
              .process_id = GetCurrentProcessId(),
              .monitor = 1,
              .client_screen_rect = box,
              .frame_screen_rect = box,
              .observed_at = std::chrono::steady_clock::now()};
    }
  };

  TEST_F(PictureVisibility, BrowserKeepsItsDepthHistoryWhenOnlyTheSidebarIsCovered) {
    fg::continuity_tracker_t tracker;
    auto root = observation();
    const auto output = root.client_screen_rect;
    const fg::picture_target_t player {root.window, root.process_id,
      {picture.left, picture.top, picture.right, picture.bottom}};
    const auto initial = fg::detail::check_picture(root, player, output);
    ASSERT_FALSE(initial.video_only);
    const auto first = tracker.update(initial.root);
    ASSERT_NE(first.generation, 0u);
    cover = popup(picture.right);
    ASSERT_NE(cover, nullptr);
    ASSERT_TRUE(show(cover));
    root.observed_at += std::chrono::milliseconds(20);
    const auto side = fg::detail::check_picture(root, player, output);
    ASSERT_TRUE(side.video_only);
    const auto same = tracker.update(side.root);
    EXPECT_EQ(same.generation, first.generation);
    EXPECT_EQ(same.geometry_valid_since, first.geometry_valid_since);
    EXPECT_TRUE(fg::usable_for_content(same, first.observed_at, same.observed_at));

    // Even one pixel over the video revokes the old, positioned picture.
    ASSERT_TRUE(SetWindowPos(cover, HWND_TOPMOST, picture.right - 1, -20200, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE));
    const auto blocked = fg::detail::check_picture(root, player, output);
    EXPECT_EQ(blocked.root.status, fg::status_e::covered);
    EXPECT_EQ(tracker.update(blocked.root).generation, 0u);
    ShowWindow(cover, SW_HIDE);
    root.observed_at += std::chrono::milliseconds(20);
    const auto resumed = tracker.update(fg::detail::check_picture(root, player, output).root);
    EXPECT_NE(resumed.generation, first.generation);
    EXPECT_NE(resumed.generation, 0u);
    EXPECT_FALSE(fg::usable_for_content(resumed, first.observed_at, resumed.observed_at));
  }

  TEST_F(PictureVisibility, BrowserHoverControlsKeepTheSameCropButCannotHideOtherWindows) {
    // Replay the real 1759 x 989 player and 126 x 66 owned hover widget,
    // translated off screen. A second control appears at the opposite edge.
    const auto module = GetModuleHandleW(nullptr);
    WNDCLASSW wc {};
    wc.hInstance = module;
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"Chrome_WidgetWin_1";
    ASSERT_NE(0, RegisterClassW(&wc));
    const auto widget = [&](HWND parent, int x, int y, int width, int height) {
      return CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"",
                             WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                             x, y, width, height, parent, nullptr, module, nullptr);
    };
    auto root = observation();
    root.frame_screen_rect = root.client_screen_rect = {-20200, -20200, -17643, -18463};
    ASSERT_TRUE(SetWindowPos(owner, HWND_TOPMOST, -20200, -20200, 2557, 1737, SWP_NOACTIVATE));
    const fg::picture_target_t player {root.window, root.process_id, {-20100, -20100, -18341, -19111}};
    const auto sample = [&] { return fg::detail::check_picture(root, player, root.client_screen_rect); };
    fg::continuity_tracker_t tracker;
    const auto initial = tracker.update(sample().root);
    ASSERT_NE(initial.generation, 0u);
    const HWND first = widget(owner, -19284, -20067, 126, 66);
    const HWND second = widget(owner, -18500, -19200, 100, 50);
    ASSERT_TRUE(first && second);
    ASSERT_TRUE(show(first));
    ASSERT_TRUE(show(second));
    const auto hover = sample();
    EXPECT_EQ(hover.root.status, fg::status_e::ok);
    EXPECT_FALSE(hover.video_only);
    EXPECT_EQ(tracker.update(hover.root).generation, initial.generation);
    EXPECT_EQ(fg::detail::check_picture(root, {root.window, root.process_id}, root.client_screen_rect).root.status,
              fg::status_e::covered);
    // A separate window, even with the same class, size and PID, still covers
    // the player. The check must continue past the legitimate controls.
    cover = widget(nullptr, -19284, -20067, 126, 66);
    ASSERT_TRUE(cover && show(cover));
    // Raising an owned widget can raise its owner as a group too. Place the
    // unrelated window directly behind the widget, above the browser.
    ASSERT_TRUE(SetWindowPos(cover, first, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE));
    ASSERT_EQ(GetWindow(first, GW_HWNDNEXT), cover);
    ASSERT_EQ(GetWindow(cover, GW_OWNER), nullptr);
    EXPECT_EQ(sample().root.status, fg::status_e::covered);
    DestroyWindow(cover);
    cover = nullptr;
    EXPECT_EQ(tracker.update(sample().root).generation, initial.generation);
    DestroyWindow(second);
    // Add real controls across the player and then stack them. The sum
    // of the stacked boxes exceeds half the picture, but their union is small.
    std::array<HWND, 24> controls {};
    const auto expect_steady = [&] {
      const auto current = sample();
      EXPECT_EQ(current.root.status, fg::status_e::ok);
      EXPECT_FALSE(current.video_only);
      EXPECT_EQ(tracker.update(current.root).generation, initial.generation);
    };
    for (int i = 0; i < static_cast<int>(controls.size()); ++i) {
      controls[i] = widget(owner, -20090 + (i % 8) * 200, -20090 + (i / 8) * 400, 126, 66);
      ASSERT_TRUE(controls[i] && show(controls[i]));
      expect_steady();
    }
    constexpr auto flags = SWP_NOACTIVATE | SWP_NOZORDER;
    for (int i = 0; i < static_cast<int>(controls.size()); ++i) {
      ASSERT_TRUE(SetWindowPos(controls[i], nullptr, -20000 + i, -20000 + i, 300, 150, flags));
      expect_steady();
    }
    // Spread out eight of the same controls. Their combined footprint now
    // blocks too much of the player, even though each alone would fit.
    for (int i = 0; i < 8; ++i) {
      ASSERT_TRUE(SetWindowPos(controls[i], nullptr, -20000 + (i % 4) * 360, -20000 + (i / 4) * 300, 300, 150, flags));
    }
    EXPECT_EQ(sample().root.status, fg::status_e::covered);
    for (auto control : controls) DestroyWindow(control);
    EXPECT_EQ(sample().root.status, fg::status_e::ok);
    ASSERT_TRUE(SetWindowPos(first, HWND_TOPMOST, -19900, -20050, 600, 400, SWP_NOACTIVATE));
    EXPECT_EQ(sample().root.status, fg::status_e::covered);
    DestroyWindow(first);
    EXPECT_TRUE(UnregisterClassW(wc.lpszClassName, module));
  }

  TEST(PictureControlCoverage, ReplacementsAndOverlapsCountOnceAtTheCoverageBoundary) {
    using platf::picture_visibility::detail::video_controls_t;
    video_controls_t controls({-100, -100, 0, 0});
    EXPECT_TRUE(controls.small({-100, -100, -75, -80}));
    EXPECT_FALSE(controls.small({-100, -100, -75, -79}));
    // Overlapping boxes form a 100 x 20 strip in a 100 x 100 picture.
    for (int x = -100; x <= -25; x += 5) {
      controls.add({x, -100, x + 25, -80});
    }
    EXPECT_TRUE(controls.within_limit());
    controls.add({-99, -95, -83, -80});
    EXPECT_TRUE(controls.within_limit());
    controls.add({-95, -80, -94, -79});
    EXPECT_FALSE(controls.within_limit());
  }

  TEST_F(PictureVisibility, RetainedNativePictureUsesItsCurrentContentChildAndProcess) {
    auto root = observation();
    const auto output = root.client_screen_rect;
    const fg::picture_target_t target {root.window, root.process_id};
    cover = popup(picture.right);
    ASSERT_NE(cover, nullptr);
    ASSERT_TRUE(show(cover));
    const auto blocked = fg::detail::check_picture(root, target, output);
    EXPECT_EQ(blocked.root.status, fg::status_e::covered);
    EXPECT_EQ(blocked.obscured.window, target.window);
    EXPECT_FALSE(blocked.obscured.video.valid());
    root.content_window = 2;
    root.content_screen_rect = {picture.left, picture.top, picture.right, picture.bottom};
    const auto resumed = fg::detail::check_picture(root, blocked.obscured, output);
    EXPECT_EQ(resumed.root.status, fg::status_e::ok);
    EXPECT_EQ(resumed.obscured.window, 0u);
    EXPECT_EQ(fg::detail::check_picture(root, target, {0, 0, 1920, 1080}).root.status, fg::status_e::outside_output);
    ++root.process_id;
    EXPECT_EQ(fg::detail::check_picture(root, target, output).root.status, fg::status_e::foreground_changed);
  }

  TEST_F(PictureVisibility, RejectsMissingHiddenChildAndEmptyPictures) {
    EXPECT_FALSE(uncovered(nullptr, picture));
    EXPECT_FALSE(uncovered(owner, {}));
    const auto child = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 0, 0, 640, 480,
                                       owner, nullptr, nullptr, nullptr);
    ASSERT_NE(nullptr, child);
    EXPECT_FALSE(uncovered(child, picture));
    EXPECT_TRUE(uncovered(owner, picture));
    ShowWindow(owner, SW_HIDE);
    EXPECT_FALSE(uncovered(owner, picture));
  }

  TEST_F(PictureVisibility, AWindowOverTheClientOutsideTheVideoLeavesTheVideoVisible) {
    cover = popup(picture.right);
    ASSERT_NE(nullptr, cover);
    ASSERT_TRUE(show(cover));
    EXPECT_TRUE(uncovered(owner, picture));
    auto wider = picture;
    ++wider.right;
    EXPECT_FALSE(uncovered(owner, wider));
  }

  TEST_F(PictureVisibility, AWindowMustBeVisibleAndAboveThePictureToCoverIt) {
    cover = popup(picture.left);
    ASSERT_NE(nullptr, cover);
    EXPECT_TRUE(uncovered(owner, picture));
    ASSERT_TRUE(show(cover));
    EXPECT_FALSE(uncovered(owner, picture));
    ASSERT_TRUE(show(owner));
    EXPECT_TRUE(uncovered(owner, picture));
    ASSERT_TRUE(show(cover));
    EXPECT_FALSE(uncovered(owner, picture));
    ShowWindow(cover, SW_HIDE);
    EXPECT_TRUE(uncovered(owner, picture));
  }

  TEST_F(PictureVisibility, IncludingAnOwnedDialogDoesNotExemptAnUnrelatedCover) {
    cover = popup(picture.left);
    ASSERT_NE(nullptr, cover);
    ASSERT_TRUE(show(cover));
    EXPECT_TRUE(uncovered(owner, picture, cover));
    const auto other = popup(picture.left);
    ASSERT_NE(nullptr, other);
    EXPECT_TRUE(show(other));
    EXPECT_FALSE(uncovered(owner, picture, cover));
    DestroyWindow(other);
  }

  TEST_F(PictureVisibility, CloakedOrMinimizedWindowsAreAbsentFromTheDesktop) {
    cover = popup(picture.left);
    ASSERT_NE(nullptr, cover);
    ASSERT_TRUE(show(cover));
    BOOL cloaked = TRUE;
    ASSERT_TRUE(SUCCEEDED(DwmSetWindowAttribute(cover, DWMWA_CLOAK, &cloaked, sizeof(cloaked))));
    EXPECT_TRUE(uncovered(owner, picture));
    EXPECT_FALSE(uncovered(cover, picture));
    cloaked = FALSE;
    ASSERT_TRUE(SUCCEEDED(DwmSetWindowAttribute(cover, DWMWA_CLOAK, &cloaked, sizeof(cloaked))));
    EXPECT_FALSE(uncovered(owner, picture));
    ShowWindow(cover, SW_SHOWMINNOACTIVE);
    EXPECT_TRUE(IsIconic(cover));
    EXPECT_TRUE(uncovered(owner, picture));
    EXPECT_FALSE(uncovered(cover, picture));
  }

  TEST_F(PictureVisibility, ClickThroughLayerIsIgnoredOnlyWhenInvisible) {
    cover = popup(picture.left, WS_EX_LAYERED | WS_EX_TRANSPARENT);
    ASSERT_NE(nullptr, cover);
    ASSERT_TRUE(SetLayeredWindowAttributes(cover, 0, 0, LWA_ALPHA));
    ASSERT_TRUE(show(cover));
    EXPECT_TRUE(uncovered(owner, picture));
    ASSERT_TRUE(SetLayeredWindowAttributes(cover, 0, 128, LWA_ALPHA));
    EXPECT_FALSE(uncovered(owner, picture));
  }
}  // namespace
