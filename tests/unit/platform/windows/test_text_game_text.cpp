// SPDX-License-Identifier: GPL-3.0-only
/**
 * @file tests/unit/platform/windows/test_text_game_text.cpp
 * @brief The text of a Game 3D text game: which game is in front, the mask its helper's text is
 *        given as and the rows it covers, what the setup card is told, and when the packed route
 *        switches.
 */
#include "src/platform/windows/text_game_text.h"
#include "tools/text_hook/text_hook_shared.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <d3d11.h>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include <windows.h>
#include <wrl/client.h>

namespace {
  namespace foreground_window = platf::foreground_window;
  namespace hook = platf::game3d::text_hook;
  namespace shared = sunshine_text_hook;
  using controller_t = platf::dxgi::text_game_text_t;
  using mask_t = models::given_text_mask_t;
  using Microsoft::WRL::ComPtr;
  using namespace std::chrono_literals;

  constexpr std::uint64_t created = 0x01dc0000'2468ace0ull;
  constexpr foreground_window::rect_t screen {0, 0, 1920, 1080};
  // The game's 640x480 picture, placed at (100, 50) of this display.
  constexpr foreground_window::rect_t client {100, 50, 740, 530};
  constexpr std::uint32_t surface_width = 640u, surface_height = 480u;
  constexpr std::uintptr_t game_window = 0x5150u;
  constexpr float sdr_white = 203.0f / 80.0f;
  using rows_t = std::array<UINT, 2u>;  // first row, and how many

  /** What a helper publishes, made by the test under a process id no process has. */
  class fake_helper_t {
  public:
    explicit fake_helper_t(const std::uint32_t process_id) {
      const auto state_name = std::wstring {shared::section_prefix} + std::to_wstring(process_id);
      state_section_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0u, sizeof(shared::snapshot_t), state_name.c_str());
      state = state_section_ ? static_cast<shared::snapshot_t *>(MapViewOfFile(state_section_, FILE_MAP_ALL_ACCESS, 0u, 0u, sizeof(shared::snapshot_t))) : nullptr;
      constexpr std::size_t bytes = std::size_t {surface_width} * surface_height * 4u;
      const auto coverage_name = std::wstring {shared::coverage_prefix} + std::to_wstring(process_id) + L"-" + std::to_wstring(surface_width) + L"x" + std::to_wstring(surface_height);
      coverage_section_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0u, static_cast<DWORD>(bytes), coverage_name.c_str());
      pixels_ = coverage_section_ ? static_cast<std::uint8_t *>(MapViewOfFile(coverage_section_, FILE_MAP_ALL_ACCESS, 0u, 0u, bytes)) : nullptr;
      if (state && pixels_) {
        *state = {};
        state->magic = shared::magic;
        state->version = shared::version;
        state->process_created = created;
        state->source = shared::source_direct3d11;
        state->surface_width = surface_width;
        state->surface_height = surface_height;
        // White text coverage on the rows that hold text.
        paint(400u, 440u, 0xffu);
      }
    }

    fake_helper_t(const fake_helper_t &) = delete;
    fake_helper_t &operator=(const fake_helper_t &) = delete;

    ~fake_helper_t() {
      for (auto *view : {static_cast<void *>(state), static_cast<void *>(pixels_)}) {
        if (view) {
          UnmapViewOfFile(view);
        }
      }
      for (const HANDLE handle : {state_section_, coverage_section_}) {
        if (handle) {
          CloseHandle(handle);
        }
      }
    }

    [[nodiscard]] bool ready() const {
      return state && pixels_;
    }

    /** Draw the surface rows [top, bottom): every byte of their premultiplied picture is `value`. */
    void paint(const std::uint32_t top, const std::uint32_t bottom, const std::uint8_t value) {
      std::memset(pixels_ + std::size_t {top} * surface_width * 4u, value, std::size_t {bottom - top} * surface_width * 4u);
    }

    /** Publish one complete state: text on surface rows [top, bottom), none when they are equal. */
    void publish(const std::uint32_t top, const std::uint32_t bottom, const std::uint32_t source = shared::source_direct3d11) {
      state->sequence = state->sequence + 1u;
      state->source = source;
      state->text_top = top;
      state->text_bottom = bottom;
      state->window = window;
      state->sequence = state->sequence + 1u;
    }

    shared::snapshot_t *state = nullptr;
    std::uint64_t window = game_window;  ///< The window the helper says its text is drawn in; zero when it does not know.

  private:
    HANDLE state_section_ = nullptr;
    HANDLE coverage_section_ = nullptr;
    std::uint8_t *pixels_ = nullptr;
  };

  /** The foreground as foreground_window::sample_picture_root() reports it. */
  foreground_window::observation_t in_front(
    const std::uint32_t process_id,
    const foreground_window::status_e status = foreground_window::status_e::ok,
    const foreground_window::rect_t &picture = client
  ) {
    foreground_window::observation_t observation;
    observation.status = status;
    observation.window = game_window;
    observation.process_id = process_id;
    observation.client_screen_rect = picture;
    return observation;
  }

  /** Real windows of this process, placed in physical pixels off every screen and never activated. */
  class test_windows_t {
  public:
    test_windows_t() = default;
    test_windows_t(const test_windows_t &) = delete;
    test_windows_t &operator=(const test_windows_t &) = delete;

    ~test_windows_t() {
      for (const HWND window : roots_) {
        DestroyWindow(window);  // Its children go with it.
      }
      SetThreadDpiAwarenessContext(previous_);
    }

    HWND root(const int left) {
      const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"Static", L"", WS_POPUP, left, -20000, 640, 480, nullptr, nullptr, nullptr, nullptr);
      if (window) {
        roots_.push_back(window);
        ShowWindow(window, SW_SHOWNOACTIVATE);
      }
      return window;
    }

    static HWND child_filling(const HWND parent) {
      return CreateWindowExW(0u, L"Static", L"", WS_CHILD | WS_VISIBLE, 0, 0, 640, 480, parent, nullptr, nullptr, nullptr);
    }

  private:
    const DPI_AWARENESS_CONTEXT previous_ = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::vector<HWND> roots_;
  };

  rows_t rows_of(const mask_t &mask) {
    return {mask.top, mask.rows};
  }

  constexpr hook::protection_t unprotected(const hook::unprotected_e reason) {
    return {hook::protection_e::none, reason};
  }
  constexpr hook::protection_t game_text {hook::protection_e::game_text, hook::unprotected_e::none};

  class TextGameText: public testing::Test {
  protected:
    void SetUp() override {
      constexpr D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
      if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, &requested, 1u, D3D11_SDK_VERSION, &device, nullptr, &context))) {
        GTEST_SKIP() << "the WARP device is unavailable";
      }
    }

    void TearDown() override {
      for (const auto process : approved) {
        hook::set_converted(process, created, false);
      }
    }

    /** A game its owner approved, under a process id no process has. */
    std::uint32_t approve(const std::uint32_t process) {
      hook::set_converted(process, created, true);
      approved.push_back(process);
      return process;
    }

    std::optional<controller_t::identity_t> observe(controller_t &controller, const controller_t::time_point_t now, const foreground_window::observation_t &foreground) {
      return controller.observe(now, screen, [&] {
        ++samples;
        return foreground;
      }, [&](std::uint32_t) {
        ++creation_queries;
        return created;
      });
    }

    /** When the next frame is submitted; a test moves it to age the rows the mask keeps. */
    controller_t::time_point_t given_at = std::chrono::steady_clock::now();

    /** Ask for the helper's text on a captured picture, as the converter does for a frame. */
    std::optional<mask_t> give(controller_t &controller, const UINT width = 1920u, const UINT height = 1080u) {
      D3D11_TEXTURE2D_DESC captured {};
      captured.Width = width;
      captured.Height = height;
      return controller.give_text(device.Get(), context.Get(), captured, sdr_white, given_at);
    }

    /** One texel of the mask's coverage picture, 0xAARRGGBB; empty when it cannot be read. */
    std::optional<std::uint32_t> coverage_texel(const mask_t &mask, const UINT x, const UINT y, D3D11_TEXTURE2D_DESC *described = nullptr) {
      ComPtr<ID3D11Resource> resource;
      ComPtr<ID3D11Texture2D> texture, staging;
      if (!mask.coverage) {
        return std::nullopt;
      }
      mask.coverage->GetResource(&resource);
      if (FAILED(resource.As(&texture))) {
        return std::nullopt;
      }
      D3D11_TEXTURE2D_DESC desc {};
      texture->GetDesc(&desc);
      if (described) {
        *described = desc;
      }
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (x >= desc.Width || y >= desc.Height || FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) {
        return std::nullopt;
      }
      context->CopyResource(staging.Get(), texture.Get());
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return std::nullopt;
      }
      std::uint32_t texel = 0u;
      std::memcpy(&texel, static_cast<const std::uint8_t *>(mapped.pData) + std::size_t {y} * mapped.RowPitch + std::size_t {x} * 4u, sizeof(texel));
      context->Unmap(staging.Get(), 0u);
      return texel;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    std::vector<std::uint32_t> approved;
    int samples = 0;
    int creation_queries = 0;
  };

  TEST_F(TextGameText, ObservesOnlyAnApprovedGameInFrontOnThisDisplay) {
    const auto now = std::chrono::steady_clock::now();
    const auto process = approve(0x7ffffe01u);
    // Its helper is loaded, so the game names a text context while it is in front.
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    // No game is known to be in front: nothing names a text context.
    EXPECT_EQ(controller.window(), 0u);
    EXPECT_EQ(controller.process_id(), 0u);
    // Approved, and its picture lies on this display.
    const auto identity = observe(controller, now, in_front(process));
    ASSERT_TRUE(identity);
    EXPECT_EQ(*identity, (controller_t::identity_t {process, created, 0u}));
    // Its window and process name the game's text context.
    EXPECT_EQ(controller.window(), game_window);
    EXPECT_EQ(controller.process_id(), process);
    // The foreground is sampled a few times a second, not at every conversion.
    EXPECT_EQ(observe(controller, now + 100ms, in_front(process)), identity);
    EXPECT_EQ(samples, 1);
    // A game its owner did not approve is not converted, and names no context.
    EXPECT_FALSE(observe(controller, now + 300ms, in_front(0x7ffffe02u)));
    EXPECT_EQ(controller.window(), 0u);
    EXPECT_EQ(controller.process_id(), 0u);
    // Nor one whose picture leaves this display: its process is not even opened.
    creation_queries = 0;
    EXPECT_FALSE(observe(controller, now + 600ms, in_front(process, foreground_window::status_e::ok, {1800, 50, 2440, 530})));
    EXPECT_FALSE(observe(controller, now + 900ms, in_front(process, foreground_window::status_e::minimized)));
    EXPECT_EQ(creation_queries, 0);
    EXPECT_TRUE(observe(controller, now + 1200ms, in_front(process)));
    // While its window is dragged, the game stays the one in front, with its place unknown: it
    // keeps its context, and its text is not given.
    ASSERT_TRUE(give(controller));
    EXPECT_EQ(observe(controller, now + 1500ms, in_front(process, foreground_window::status_e::interactive_move_size, {})), identity);
    EXPECT_EQ(controller.window(), game_window);
    EXPECT_EQ(controller.process_id(), process);
    EXPECT_FALSE(give(controller));
    // A new session starts with no game known to be in front.
    controller.restart_session();
    EXPECT_EQ(controller.window(), 0u);
    EXPECT_EQ(controller.process_id(), 0u);
    samples = 0;
    EXPECT_TRUE(observe(controller, now + 1600ms, in_front(process)));
    EXPECT_EQ(samples, 1);
  }

  TEST_F(TextGameText, TextThatCannotBeTrustedIsNotGiven) {
    const auto process = approve(0x7ffffe03u);
    const auto now = std::chrono::steady_clock::now();
    controller_t controller;
    // No game is in front: nothing is given, and the setup card is told nothing.
    EXPECT_FALSE(give(controller));
    controller.note_submission(1u, true, false, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), hook::protection_t {});

    ASSERT_TRUE(observe(controller, now, in_front(process)));
    // No helper runs in the game.
    EXPECT_FALSE(give(controller));
    EXPECT_EQ(controller.rows(), rows_t {});
    controller.note_submission(2u, true, false, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::no_helper));

    // A helper that reports no text.
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(0u, 0u);
    EXPECT_FALSE(give(controller));
    controller.note_submission(3u, true, false, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::no_text));

    // A helper not sure of what it follows.
    helper.publish(0u, 0u, shared::source_unsure);
    EXPECT_FALSE(give(controller));
    controller.note_submission(4u, true, false, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unsure));
    // It is not trusted with rows of text either.
    helper.publish(400u, 440u, shared::source_unsure);
    EXPECT_FALSE(give(controller));

    // A helper that knows its window reports for that one only.
    helper.window = game_window + 1u;
    helper.publish(400u, 440u);
    EXPECT_FALSE(give(controller));
    EXPECT_EQ(controller.rows(), rows_t {});
    // Window handles are 32 bits in either process.
    helper.window = 0xffffffff'00000000ull | game_window;
    helper.publish(400u, 440u);
    EXPECT_TRUE(give(controller));
    // One that does not know its window reports for the game's window in front.
    helper.window = 0u;
    helper.publish(400u, 440u);
    EXPECT_TRUE(give(controller));

    // A host that cannot take a given mask at all says so, whatever the helper reports.
    controller.note_submission(5u, false, false, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unavailable));
  }

  TEST_F(TextGameText, TextInAChildWindowIsTheGamesWhileTheChildFillsItsWindow) {
    test_windows_t windows;
    const HWND game = windows.root(-20000), other = windows.root(-19000);
    ASSERT_TRUE(game && other);
    const HWND child = test_windows_t::child_filling(game), other_child = test_windows_t::child_filling(other);
    ASSERT_TRUE(child && other_child);
    const auto process = approve(GetCurrentProcessId());
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    auto foreground = in_front(process, foreground_window::status_e::ok, {-20000, -20000, -19360, -19520});
    foreground.window = reinterpret_cast<std::uintptr_t>(game);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    const auto look = [&](const controller_t::time_point_t at) {
      return controller.observe(at, {-20100, -20050, -18180, -18970}, [&] {
        return foreground;
      }, [](std::uint32_t) {
        return created;
      });
    };
    const auto text_in = [&](const HWND window) {
      helper.window = reinterpret_cast<std::uintptr_t>(window);
      helper.publish(400u, 440u);
      return give(controller);
    };
    ASSERT_TRUE(look(now));
    // The game draws its whole picture in a child of its window: that picture is the one in
    // front, and it is placed like the window's own.
    const auto mask = text_in(child);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->rect, (std::array {100.0f, 50.0f, 1.0f / 640.0f, 1.0f / 480.0f}));
    // Another window of the game is not in front, and neither is what fills it.
    EXPECT_FALSE(text_in(other));
    EXPECT_FALSE(text_in(other_child));
    EXPECT_TRUE(text_in(child));

    // A child that covers only a part of the window has a picture that must not be laid over
    // the whole of it.
    ASSERT_TRUE(SetWindowPos(child, nullptr, 0, 0, 600, 480, SWP_NOZORDER | SWP_NOACTIVATE));
    ASSERT_TRUE(look(now + 300ms));
    EXPECT_FALSE(text_in(child));
    ASSERT_TRUE(SetWindowPos(child, nullptr, 0, 0, 640, 480, SWP_NOZORDER | SWP_NOACTIVATE));
    ASSERT_TRUE(look(now + 600ms));
    EXPECT_TRUE(text_in(child));
  }

  TEST_F(TextGameText, HelperTextIsGivenAsAMaskOnItsOwnRows) {
    const auto process = approve(0x7ffffe04u);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    const auto mask = give(controller);
    ASSERT_TRUE(mask);
    // The mask is the helper's picture of its surface, placed by the game's whole picture in
    // the captured one.
    D3D11_TEXTURE2D_DESC coverage {};
    ASSERT_TRUE(coverage_texel(*mask, 0u, 0u, &coverage));
    EXPECT_EQ(coverage.Width, surface_width);
    EXPECT_EQ(coverage.Height, surface_height);
    EXPECT_EQ(coverage.Format, DXGI_FORMAT_B8G8R8A8_UNORM);
    EXPECT_EQ(mask->rect, (std::array {100.0f, 50.0f, 1.0f / 640.0f, 1.0f / 480.0f}));
    EXPECT_EQ(mask->sdr_white, sdr_white);
    // The helper's rows 400 to 439 are the captured rows 450 to 488 whose sample of the surface
    // lies inside the rows that were read.
    EXPECT_EQ(mask->text_first, 450u);
    EXPECT_EQ(mask->text_end, 489u);
    // The mask covers those rows counted out to 16, and no row more: no margin around the text
    // depends on a plane.
    EXPECT_EQ(rows_of(*mask), (rows_t {448u, 48u}));
    EXPECT_EQ(controller.rows(), rows_of(*mask));

    // A picture shown at twice its size: a captured row samples the two surface rows around its
    // centre, so the first row kept is the second of surface row 400.
    ASSERT_TRUE(observe(controller, now + 300ms, in_front(process, foreground_window::status_e::ok, {0, 0, 1280, 960})));
    const auto doubled = give(controller);
    ASSERT_TRUE(doubled);
    EXPECT_EQ(doubled->rect, (std::array {0.0f, 0.0f, 1.0f / 1280.0f, 1.0f / 960.0f}));
    EXPECT_EQ(doubled->text_first, 801u);
    EXPECT_EQ(doubled->text_end, 879u);
    EXPECT_EQ(rows_of(*doubled), (rows_t {800u, 80u}));
  }

  TEST_F(TextGameText, TheMaskCarriesTheHelpersPictureOfTheTextRows) {
    const auto process = approve(0x7ffffe0au);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    ASSERT_TRUE(observe(controller, std::chrono::steady_clock::now(), in_front(process)));
    auto mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(coverage_texel(*mask, 320u, 400u), 0xffffffffu);
    EXPECT_EQ(coverage_texel(*mask, 0u, 439u), 0xffffffffu);
    // The game draws its text again: the next frame's mask is the new picture.
    helper.paint(400u, 440u, 0x80u);
    helper.publish(400u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(coverage_texel(*mask, 320u, 400u), 0x80808080u);
    EXPECT_EQ(coverage_texel(*mask, 639u, 439u), 0x80808080u);
    // A line more: its rows are read as well.
    helper.paint(360u, 400u, 0x40u);
    helper.publish(360u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(coverage_texel(*mask, 320u, 360u), 0x40404040u);
    EXPECT_EQ(coverage_texel(*mask, 320u, 439u), 0x80808080u);
  }

  TEST_F(TextGameText, AReportAfterThePictureMakesAStillPictureDueOnce) {
    const auto process = approve(0x7ffffe12u);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    controller_t controller;
    // No game is in front, and then a helper that has reported nothing yet.
    EXPECT_FALSE(controller.text_changed());
    ASSERT_TRUE(observe(controller, std::chrono::steady_clock::now(), in_front(process)));
    EXPECT_FALSE(controller.text_changed());
    // The picture with a line is submitted before the helper reports the line.
    EXPECT_FALSE(give(controller));
    controller.note_text_submitted();
    helper.publish(400u, 440u);
    EXPECT_TRUE(controller.text_changed());
    // It stays due while nothing is submitted, as with an estimator that is busy.
    EXPECT_TRUE(controller.text_changed());
    EXPECT_TRUE(give(controller));
    controller.note_text_submitted();
    EXPECT_FALSE(controller.text_changed());
    EXPECT_FALSE(controller.text_changed());

    // A report under way changes nothing until it is complete.
    helper.state->sequence = helper.state->sequence + 1u;
    EXPECT_FALSE(controller.text_changed());
    helper.state->sequence = helper.state->sequence + 1u;
    EXPECT_TRUE(controller.text_changed());
    // One that comes after the question is not missed: it makes the picture due again.
    helper.publish(368u, 440u);
    EXPECT_TRUE(give(controller));
    controller.note_text_submitted();
    EXPECT_TRUE(controller.text_changed());
    controller.note_text_submitted();

    // A report that gives the frame no text is read once as well: no text, a helper that is
    // unsure, and text of another window.
    for (const auto &[bottom, source, window] : {
           std::tuple {400u, shared::source_direct3d11, game_window},
           std::tuple {440u, shared::source_unsure, game_window},
           std::tuple {440u, shared::source_direct3d11, game_window + 1u},
         }) {
      helper.window = window;
      helper.publish(400u, bottom, source);
      EXPECT_TRUE(controller.text_changed());
      EXPECT_FALSE(give(controller));
      controller.note_text_submitted();
      EXPECT_FALSE(controller.text_changed());
    }
  }

  TEST_F(TextGameText, TheRowsGrowAndAreKeptWhileThePictureStays) {
    const auto process = approve(0x7ffffe05u);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    auto mask = give(controller);
    ASSERT_TRUE(mask);
    ASSERT_EQ(rows_of(*mask), (rows_t {448u, 48u}));

    // A second line above the first: the rows grow to hold both.
    helper.publish(368u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->text_first, 418u);
    EXPECT_EQ(mask->text_end, 489u);
    EXPECT_EQ(rows_of(*mask), (rows_t {416u, 80u}));
    // One line again: the rows stay, so that lines coming and going do not make new planes. The
    // rows the coverage is current in are still those of the text alone.
    helper.publish(400u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->text_first, 450u);
    EXPECT_EQ(mask->text_end, 489u);
    EXPECT_EQ(rows_of(*mask), (rows_t {416u, 80u}));
    EXPECT_EQ(controller.rows(), (rows_t {416u, 80u}));
    // No text for a while changes nothing of them.
    helper.publish(0u, 0u);
    EXPECT_FALSE(give(controller));
    EXPECT_EQ(controller.rows(), (rows_t {416u, 80u}));
    helper.publish(408u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->text_first, 458u);
    EXPECT_EQ(rows_of(*mask), (rows_t {416u, 80u}));

    // The game's picture moves: its rows start again from the text.
    ASSERT_TRUE(observe(controller, now + 300ms, in_front(process, foreground_window::status_e::ok, {100, 66, 740, 546})));
    helper.publish(400u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(rows_of(*mask), (rows_t {464u, 48u}));
    helper.publish(368u, 440u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    ASSERT_EQ(rows_of(*mask), (rows_t {432u, 80u}));
    // So does a captured picture of another size.
    helper.publish(400u, 440u);
    mask = give(controller, 1280u, 720u);
    ASSERT_TRUE(mask);
    EXPECT_EQ(rows_of(*mask), (rows_t {464u, 48u}));
    // reset() forgets them, and the helper's text is given again afterwards.
    helper.publish(368u, 440u);
    ASSERT_TRUE(give(controller, 1280u, 720u));
    controller.reset();
    EXPECT_EQ(controller.rows(), rows_t {});
    helper.publish(400u, 440u);
    mask = give(controller, 1280u, 720u);
    ASSERT_TRUE(mask);
    EXPECT_EQ(rows_of(*mask), (rows_t {464u, 48u}));
    EXPECT_EQ(coverage_texel(*mask, 320u, 420u), 0xffffffffu);
  }

  TEST_F(TextGameText, TheSetupCardIsToldWhatProtectsTheText) {
    const auto process = approve(0x7ffffe0bu);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    ASSERT_TRUE(give(controller));
    // The text is given, and no observation has found the picture to show it yet.
    controller.note_submission(1u, true, true, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::not_shown));
    // An observation that did not find it changes nothing.
    controller.note_observation(1u, false, now);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::not_shown));
    // The picture shows the text and it is protected: the game's own text is in use.
    controller.note_submission(2u, true, true, true);
    controller.note_observation(2u, true, now);
    controller.report(now, true);
    EXPECT_EQ(hook::protection(process, created), game_text);

    // The line goes. A pause between two lines keeps the card until observations have not found
    // the text for more than three seconds, counted from the first that did not; past that the
    // helper's own reason is told.
    helper.publish(0u, 0u);
    EXPECT_FALSE(give(controller));
    controller.note_submission(3u, true, false, false);
    controller.note_observation(3u, false, now + 1s);
    controller.report(now + 1s, false);
    EXPECT_EQ(hook::protection(process, created), game_text);
    controller.note_submission(4u, true, false, false);
    controller.note_observation(4u, false, now + 4s);
    controller.report(now + 4s, false);
    EXPECT_EQ(hook::protection(process, created), game_text);
    controller.note_submission(5u, true, false, false);
    controller.note_observation(5u, false, now + 4s + 1ms);
    controller.report(now + 4s + 1ms, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::no_text));

    // An observation that finds the text starts the count again.
    helper.publish(400u, 440u);
    ASSERT_TRUE(give(controller));
    controller.note_submission(6u, true, true, false);
    controller.note_observation(6u, true, now + 10s);
    controller.note_submission(7u, true, true, false);
    controller.note_observation(7u, false, now + 13s);
    controller.note_submission(8u, true, true, false);
    controller.note_observation(8u, false, now + 16s);
    controller.report(now + 16s, false);
    EXPECT_EQ(hook::protection(process, created), game_text);
    controller.note_submission(9u, true, true, false);
    controller.note_observation(9u, false, now + 16s + 1ms);
    controller.report(now + 16s + 1ms, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::not_shown));
    // Text that is not given is told with the helper's reason, not as text the picture hides.
    helper.publish(0u, 0u, shared::source_unsure);
    EXPECT_FALSE(give(controller));
    controller.note_submission(10u, true, false, false);
    controller.report(now + 17s, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unsure));
  }

  TEST_F(TextGameText, AStillPictureSaysNothingAgainstTheText) {
    const auto process = approve(0x7ffffe0cu);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    ASSERT_TRUE(give(controller));
    controller.note_submission(1u, true, true, false);
    controller.note_observation(1u, true, now);
    controller.report(now, false);
    ASSERT_EQ(hook::protection(process, created), game_text);
    // The picture stands still and is not observed again. The card forgets what it is not told
    // again, and ten seconds later it is still told that the game's text is in use.
    hook::report_protection(process, created, {});
    controller.report(now + 10s, false);
    EXPECT_EQ(hook::protection(process, created), game_text);
    // The picture moves again without the text. The still time does not count against it: the
    // first observation that does not find it starts the three seconds.
    controller.note_submission(2u, true, true, false);
    controller.note_observation(2u, false, now + 10s);
    controller.report(now + 10s, false);
    EXPECT_EQ(hook::protection(process, created), game_text);
    // Observations that do not find it, over more than three seconds, tell the card that the
    // picture does not show it.
    std::uint64_t frame = 2u;
    for (const auto later : {12s, 14s}) {
      controller.note_submission(++frame, true, true, false);
      controller.note_observation(frame, false, now + later);
    }
    controller.report(now + 14s, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::not_shown));
  }

  TEST_F(TextGameText, AnAnswerStillOnItsWayBackIsNotAnotherGames) {
    const auto first = approve(0x7ffffe0du);
    const auto second = approve(0x7ffffe0eu);
    fake_helper_t helper(first);
    fake_helper_t other(second);
    ASSERT_TRUE(helper.ready());
    ASSERT_TRUE(other.ready());
    helper.publish(400u, 440u);
    other.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(first)));
    // Three frames of the first game are submitted, and the answer of the first one is back.
    for (std::uint64_t frame = 1u; frame <= 3u; ++frame) {
      ASSERT_TRUE(give(controller));
      controller.note_submission(frame, true, true, false);
    }
    controller.note_observation(1u, true, now);
    controller.report(now, false);
    ASSERT_EQ(hook::protection(first, created), game_text);

    // Another game comes in front. The answer of the first game's second frame arrives before
    // any frame of the new game is submitted: it does not count for the new game.
    ASSERT_TRUE(observe(controller, now + 300ms, in_front(second)));
    EXPECT_EQ(controller.process_id(), second);
    controller.note_observation(2u, true, now + 300ms);
    ASSERT_TRUE(give(controller));
    controller.note_submission(4u, true, true, false);
    controller.report(now + 300ms, false);
    EXPECT_EQ(hook::protection(second, created), unprotected(hook::unprotected_e::not_shown));
    // Nor does the answer of its third frame, which is older than the new game's first.
    controller.note_observation(3u, true, now + 310ms);
    controller.report(now + 310ms, false);
    EXPECT_EQ(hook::protection(second, created), unprotected(hook::unprotected_e::not_shown));
    // The answer of the new game's own frame counts.
    controller.note_observation(4u, true, now + 320ms);
    controller.report(now + 320ms, false);
    EXPECT_EQ(hook::protection(second, created), game_text);
  }

  TEST_F(TextGameText, AnUnsureHelperTakesBackWhatWasSubmittedWhileItWasTrusted) {
    const auto process = approve(0x7ffffe0fu);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    for (std::uint64_t frame = 1u; frame <= 3u; ++frame) {
      ASSERT_TRUE(give(controller));
      controller.note_submission(frame, true, true, false);
    }
    controller.note_observation(1u, true, now);
    controller.report(now, false);
    ASSERT_EQ(hook::protection(process, created), game_text);

    // The helper says it is not sure that what it follows is text: its text is not given, and
    // the answer of a frame submitted before that no longer speaks for the text.
    helper.publish(400u, 440u, shared::source_unsure);
    EXPECT_FALSE(give(controller));
    controller.note_observation(2u, true, now + 10ms);
    controller.note_submission(4u, true, false, false);
    controller.report(now + 10ms, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unsure));
    // Nor does one that arrives after the next frame is submitted.
    controller.note_observation(3u, true, now + 20ms);
    controller.report(now + 20ms, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unsure));
    // Once the helper is sure again, the answers of the frames submitted from then on count.
    helper.publish(400u, 440u);
    ASSERT_TRUE(give(controller));
    controller.note_submission(5u, true, true, false);
    controller.note_observation(5u, true, now + 30ms);
    controller.report(now + 30ms, false);
    EXPECT_EQ(hook::protection(process, created), game_text);
  }

  TEST_F(TextGameText, TextTheHostPathRefusesIsToldAsUnavailable) {
    const auto process = approve(0x7ffffe10u);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    ASSERT_TRUE(give(controller));
    // The helper's text was there and the Host path did not take it: that is the reason told,
    // not that the picture does not show the text.
    controller.note_submission(1u, false, true, false);
    controller.note_observation(1u, false, now);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unavailable));
    controller.note_submission(2u, false, true, false);
    controller.note_observation(2u, false, now + 4s);
    controller.report(now + 4s, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::unavailable));
    // A frame whose text it takes again is told as text the picture does not show, until an
    // observation finds it.
    controller.note_submission(3u, true, true, false);
    controller.report(now + 4s, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::not_shown));
  }

  TEST_F(TextGameText, ATextGameWithoutALoadedHelperNamesNoTextContext) {
    const auto process = approve(0x7ffffe11u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    // Approved and in front, so it is converted; no helper is loaded in it.
    const auto identity = observe(controller, now, in_front(process));
    ASSERT_TRUE(identity);
    EXPECT_EQ(*identity, (controller_t::identity_t {process, created, 0u}));
    EXPECT_EQ(controller.picture_target().window, game_window);
    EXPECT_EQ(controller.picture_target().process_id, process);
    EXPECT_EQ(controller.window(), 0u);
    EXPECT_EQ(controller.process_id(), 0u);
    controller.note_submission(1u, true, false, false);
    controller.report(now, false);
    EXPECT_EQ(hook::protection(process, created), unprotected(hook::unprotected_e::no_helper));
    // Not told again, the program is no longer converted (game3d_setup.h, conversion_rule).
    std::this_thread::sleep_for(3100ms);
    EXPECT_EQ(hook::protection(process, created).protection, hook::protection_e::unknown);

    // What an earlier process with this id left behind is not this game's helper.
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.state->process_created = created + 1u;
    EXPECT_EQ(observe(controller, now + 300ms, in_front(process)), identity);
    EXPECT_EQ(controller.window(), 0u);
    EXPECT_EQ(controller.process_id(), 0u);
    // The helper is loaded while the game stays in front: its window and process name the
    // context its text is given in.
    helper.state->process_created = created;
    EXPECT_EQ(observe(controller, now + 600ms, in_front(process)), identity);
    EXPECT_EQ(controller.window(), game_window);
    EXPECT_EQ(controller.process_id(), process);
  }

  TEST_F(TextGameText, AnotherGameInFrontLearnsAgain) {
    const auto first = approve(0x7ffffe06u);
    const auto second = approve(0x7ffffe07u);
    fake_helper_t helper(first);
    ASSERT_TRUE(helper.ready());
    helper.publish(368u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(first)));
    ASSERT_TRUE(give(controller));
    ASSERT_EQ(controller.rows(), (rows_t {416u, 80u}));
    controller.note_submission(1u, true, true, false);
    controller.note_observation(1u, true, now);
    controller.report(now, false);
    ASSERT_EQ(hook::protection(first, created), game_text);
    // Nothing learned about one game is another's: not its rows, and not that its text was
    // found protected a moment ago. The other game has no helper, so it names no text context.
    const auto other = observe(controller, now + 300ms, in_front(second));
    ASSERT_TRUE(other);
    EXPECT_EQ(other->process_id, second);
    EXPECT_EQ(controller.process_id(), 0u);
    EXPECT_EQ(controller.rows(), rows_t {});
    EXPECT_FALSE(give(controller));
    controller.note_submission(2u, true, false, false);
    controller.report(now + 300ms, false);
    EXPECT_EQ(hook::protection(second, created), unprotected(hook::unprotected_e::no_helper));
    // Nor is it kept for the first game's return.
    ASSERT_TRUE(observe(controller, now + 600ms, in_front(first)));
    EXPECT_EQ(controller.process_id(), first);
    helper.publish(400u, 440u);
    const auto mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(rows_of(*mask), (rows_t {448u, 48u}));
    controller.note_submission(3u, true, true, false);
    controller.report(now + 600ms, false);
    EXPECT_EQ(hook::protection(first, created), unprotected(hook::unprotected_e::not_shown));
    // reset() forgets the helper as well, and an answer that was on its way back when it ran.
    controller.note_submission(4u, true, true, false);
    controller.note_observation(3u, true, now + 600ms);
    controller.report(now + 600ms, false);
    ASSERT_EQ(hook::protection(first, created), game_text);
    controller.reset();
    controller.note_observation(4u, true, now + 600ms);
    controller.note_submission(5u, true, true, false);
    controller.report(now + 600ms, false);
    EXPECT_EQ(hook::protection(first, created), unprotected(hook::unprotected_e::not_shown));
  }

  TEST_F(TextGameText, APictureReachingSlightlyPastTheDisplayStaysInFrontAndItsTextIsGiven) {
    const auto process = approve(0x7ffffe08u);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    const auto ok = foreground_window::status_e::ok;
    // 12 of the picture's 640 columns are past the right edge of the display: the game is still
    // the one in front, and its text is given on the same rows as on the display. The mask is
    // placed by the whole picture, which is never cut to the source.
    ASSERT_TRUE(observe(controller, now, in_front(process, ok, {1292, 50, 1932, 530})));
    auto mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->rect, (std::array {1292.0f, 50.0f, 1.0f / 640.0f, 1.0f / 480.0f}));
    EXPECT_EQ(mask->text_first, 450u);
    EXPECT_EQ(mask->text_end, 489u);
    EXPECT_EQ(rows_of(*mask), (rows_t {448u, 48u}));

    // 9 of its 480 rows are above the display. The helper's rows 400 to 439 are then the
    // source rows 391 to 429, placed by the whole picture.
    ASSERT_TRUE(observe(controller, now + 300ms, in_front(process, ok, {100, -9, 740, 471})));
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->rect, (std::array {100.0f, -9.0f, 1.0f / 640.0f, 1.0f / 480.0f}));
    EXPECT_EQ(mask->text_first, 391u);
    EXPECT_EQ(mask->text_end, 430u);
    EXPECT_EQ(rows_of(*mask), (rows_t {384u, 48u}));

    // 9 rows below the display: text on rows that are on the source is given.
    ASSERT_TRUE(observe(controller, now + 600ms, in_front(process, ok, {100, 609, 740, 1089})));
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->text_first, 1009u);
    EXPECT_EQ(mask->text_end, 1048u);
    EXPECT_EQ(rows_of(*mask), (rows_t {1008u, 48u}));
    // The rows counted out to 16 end with the source, whose 1080 rows are not a multiple of it.
    helper.publish(440u, 470u);
    mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(mask->text_first, 1049u);
    EXPECT_EQ(mask->text_end, 1078u);
    EXPECT_EQ(rows_of(*mask), (rows_t {1008u, 72u}));
    // Text that reaches the rows past the source is not given.
    helper.publish(450u, 479u);
    EXPECT_FALSE(give(controller));

    // More than a fiftieth of the picture past the display: not in front on it.
    EXPECT_FALSE(observe(controller, now + 900ms, in_front(process, ok, {1293, 50, 1933, 530})));
  }

  TEST_F(TextGameText, TheGamesOwnDialogKeepsTheTextOnlyWhileTheGameStaysTheRoot) {
    const auto process = approve(0x7ffffe09u);
    fake_helper_t helper(process);
    ASSERT_TRUE(helper.ready());
    helper.publish(400u, 440u);
    controller_t controller;
    const auto now = std::chrono::steady_clock::now();
    ASSERT_TRUE(observe(controller, now, in_front(process)));
    ASSERT_TRUE(give(controller));

    // A dialog of the game lies on its picture: the game's window stays the one in front, with
    // its own picture, and the text is still given.
    auto owner = in_front(process);
    owner.owner_window = game_window;
    ASSERT_TRUE(observe(controller, now + 300ms, owner));
    EXPECT_EQ(controller.window(), game_window);
    EXPECT_TRUE(give(controller));

    // A dialog that reaches past the picture is in front itself. The game is still converted,
    // but the dialog's client is not the picture the text was drawn on.
    auto dialog = in_front(process, foreground_window::status_e::ok, {300, 200, 546, 344});
    dialog.window = game_window + 1u;
    dialog.owner_window = game_window;
    ASSERT_TRUE(observe(controller, now + 600ms, dialog));
    EXPECT_EQ(controller.process_id(), process);
    EXPECT_FALSE(give(controller));

    // The game's window is in front again.
    ASSERT_TRUE(observe(controller, now + 900ms, in_front(process)));
    const auto mask = give(controller);
    ASSERT_TRUE(mask);
    EXPECT_EQ(rows_of(*mask), (rows_t {448u, 48u}));
  }

  TEST_F(TextGameText, TheRouteSwitchesOncePerChange) {
    controller_t controller;
    // The first frame of a session takes a route, which is a switch from none.
    EXPECT_TRUE(controller.switch_route(false));
    EXPECT_FALSE(controller.switch_route(false));
    EXPECT_FALSE(controller.uses_host_depth());
    // A text game comes in front: the Host AI path.
    EXPECT_TRUE(controller.switch_route(true));
    EXPECT_FALSE(controller.switch_route(true));
    EXPECT_TRUE(controller.uses_host_depth());
    // It goes: the export or flat path again.
    EXPECT_TRUE(controller.switch_route(false));
    // A new session starts without a route, whichever one it takes first.
    controller.restart_session();
    EXPECT_TRUE(controller.switch_route(false));
    controller.restart_session();
    EXPECT_TRUE(controller.switch_route(true));
  }
}  // namespace
