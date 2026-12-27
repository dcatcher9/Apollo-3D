// SPDX-License-Identifier: GPL-3.0-only
#include "src/platform/windows/game3d_detection.h"

#include <array>
#include <cstring>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>

namespace {
  using platf::game3d::detail::is_game_candidate;
  using platf::game3d::detail::is_text_game_candidate;
  using platf::game3d::detected_game;
  using platf::game3d::detection_confirmation;
  namespace foreground = platf::foreground_window;
  using namespace std::chrono_literals;
  const RECT capture {0, 0, 1920, 1080};
  const auto start = std::chrono::steady_clock::time_point {100s};

  foreground::observation_t game_window() {
    return {
      .status = foreground::status_e::ok,
      .window = 1,
      .process_id = 42,
      .client_screen_rect = {0, 0, 1920, 1080},
    };
  }

  foreground::observation_t windowed_game_window() {
    auto window = game_window();
    window.client_screen_rect = {100, 100, 740, 580};
    return window;
  }

  detected_game generic_game() {
    return {
      .executable = LR"(D:\Games\Example\Example.exe)",
      .process_id = 42,
      .creation_time = 1000,
      .name = "Example",
      .window = 1,
    };
  }

  TEST(Game3dDetection, OneGeneralRuleWithoutStoreLibrariesOrEngineLayouts) {
    const std::array<std::filesystem::path, 1> graphics11 {L"d3d11.dll"};
    const std::array<std::filesystem::path, 1> graphics12 {L"D3D12.DLL"};
    const std::filesystem::path arbitrary = LR"(C:\Applications\Unknown Engine\Arbitrary.exe)";
    EXPECT_TRUE(is_game_candidate(arbitrary, graphics11, game_window(), capture));
    EXPECT_TRUE(is_game_candidate(arbitrary, graphics12, game_window(), capture));
    // Store SDKs, engine runtimes and the Unreal Shipping layout neither admit a window nor
    // replace Direct3D: every executable meets the same coverage and graphics rule.
    for (const auto sdk : {L"steam_api64.dll", L"EOSSDK-Win64-Shipping.dll", L"Galaxy64.dll", L"UnityPlayer.dll", L"GameAssembly.dll", L"uplay_r1_loader64.dll", L"upc_r1_loader64.dll", L"upc_r2_loader64.dll", L"uplay_r2_loader64.dll"}) {
      SCOPED_TRACE(std::filesystem::path {sdk}.string());
      const std::array<std::filesystem::path, 2> with_sdk {L"d3d12.dll", sdk};
      const std::array<std::filesystem::path, 1> sdk_only {sdk};
      EXPECT_FALSE(is_game_candidate(LR"(D:\Games\Example\Example.exe)", with_sdk, windowed_game_window(), capture));
      EXPECT_TRUE(is_game_candidate(LR"(D:\Games\Example\Example.exe)", with_sdk, game_window(), capture));
      EXPECT_FALSE(is_game_candidate(LR"(D:\Games\Example\Example.exe)", sdk_only, game_window(), capture));
    }
    EXPECT_FALSE(is_game_candidate(LR"(D:\Games\Example\Binaries\Win64\Example-Win64-Shipping.exe)", graphics12, windowed_game_window(), capture));
    EXPECT_TRUE(is_game_candidate(LR"(D:\Games\Example\Binaries\Win64\Example-Win64-Shipping.exe)", graphics12, game_window(), capture));
    // An unknown fullscreen Direct3D application qualifies as well; setup only offers it.
    EXPECT_TRUE(is_game_candidate(LR"(C:\Program Files\Media Center\MediaCenter.exe)", graphics11, game_window(), capture));
  }

  TEST(Game3dDetection, RequiresExactClientCoverageOfSelectedDisplay) {
    const std::filesystem::path executable = LR"(D:\Games\Example\Example.exe)";
    const std::array<std::filesystem::path, 1> graphics {L"d3d12.dll"};
    auto window = game_window();
    for (const auto client : {
           foreground::rect_t {100, 100, 740, 580},
           foreground::rect_t {-100, 100, 540, 580},
           foreground::rect_t {0, 0, 200, 100},
           foreground::rect_t {0, 30, 1920, 1040},
           foreground::rect_t {0, 0, 1920, 1079},
           foreground::rect_t {-1, 0, 1920, 1080},
           foreground::rect_t {-640, 0, 1920, 1080},
           foreground::rect_t {1920, 0, 3840, 1080},
         }) {
      window.client_screen_rect = client;
      window.frame_screen_rect = {0, 0, 1920, 1080};
      EXPECT_FALSE(is_game_candidate(executable, graphics, window, capture));
    }
    window.client_screen_rect = {-1920, -1080, 0, 0};
    EXPECT_TRUE(is_game_candidate(executable, graphics, window, RECT {-1920, -1080, 0, 0}));
    EXPECT_FALSE(is_game_candidate(executable, graphics, window, capture));
    EXPECT_FALSE(is_game_candidate(executable, graphics, game_window(), RECT {0, 0, 0, 1080}));
  }

  // A program whose modules cannot be read is not offered, but it is seen where it fills the
  // display: the host can convert its picture.
  TEST(Game3dDetection, AFullScreenProgramIsSeenWithoutALibraryThatMarksAGame) {
    const std::filesystem::path executable = LR"(D:\Games\Example\Example.exe)";
    EXPECT_TRUE(platf::game3d::detail::is_full_screen(executable, game_window(), capture));
    EXPECT_FALSE(is_game_candidate(executable, {}, game_window(), capture));
    EXPECT_FALSE(is_text_game_candidate(executable, {}, game_window(), capture, false, {true, true, true}));
  }

  TEST(Game3dDetection, ExcludesBrowserLauncherPlayerOfficeEditorAndShellWindows) {
    const std::array<std::filesystem::path, 1> graphics {L"d3d11.dll"};
    for (const auto name : {L"CHROME.EXE", L"msedge.exe", L"msedgewebview2.exe", L"steam.exe", L"EpicGamesLauncher.exe", L"explorer.exe", L"Unity.exe", L"UnrealEditor.exe", L"sunshine.exe", L"kodi.exe", L"mpc-hc64.exe", L"PotPlayerMini64.exe", L"POWERPNT.EXE", L"Code.exe", L"vrcompositor.exe"}) {
      SCOPED_TRACE(std::filesystem::path {name}.string());
      EXPECT_FALSE(is_game_candidate(std::filesystem::path {LR"(C:\Applications)"} / name, graphics, game_window(), capture));
    }
  }

  // What its owner may choose for conversion needs no mark of a game at all: only a window that
  // lies wholly on the streamed display and an executable outside the suppression list.
  TEST(Game3dDetection, AnApplicationNoRuleDescribesMayBeChosenWhereItsClientIsOnTheOutput) {
    using platf::game3d::detail::is_choosable;
    const std::filesystem::path executable = LR"(D:\Games\Own Engine\Novel.exe)";
    auto window = game_window();
    EXPECT_TRUE(is_choosable(executable, window, capture));
    // A window is enough, as for every text game.
    window.client_screen_rect = {100, 100, 1380, 820};
    EXPECT_TRUE(is_choosable(executable, window, capture));
    // Partly on another display, or on none of this one.
    window.client_screen_rect = {-100, 100, 1180, 820};
    EXPECT_FALSE(is_choosable(executable, window, capture));
    window.client_screen_rect = {1920, 0, 3840, 1080};
    EXPECT_FALSE(is_choosable(executable, window, capture));
    // The browser that shows the setup card is never listed on it, nor is any other program of
    // the suppression list, a file that is no program, or a window that is not there.
    EXPECT_FALSE(is_choosable(LR"(C:\Program Files\Browser\msedge.exe)", game_window(), capture));
    EXPECT_FALSE(is_choosable(LR"(C:\Tools\explorer.exe)", game_window(), capture));
    EXPECT_FALSE(is_choosable(LR"(D:\Games\Own Engine\Novel.dll)", game_window(), capture));
    EXPECT_FALSE(is_choosable(L"Novel.exe", game_window(), capture));
    window = game_window();
    window.status = foreground::status_e::minimized;
    EXPECT_FALSE(is_choosable(executable, window, capture));
  }

  TEST(Game3dDetection, AChosenApplicationIsATextGameWithTheHelperWhereItCanFollow) {
    platf::game3d::foreground_application application;
    application.game = {LR"(D:\Games\Own Engine\Novel.exe)", 42u, 7u, "Novel", 0x1234u, platf::game3d::game_kind_e::addon, false};
    application.recognised = true;  // as a fullscreen Direct3D application is, wrongly here
    application.choosable = true;
    application.text_helper = true;
    const auto game = platf::game3d::as_chosen(application);
    EXPECT_EQ(game.kind, platf::game3d::game_kind_e::text_hook);
    EXPECT_TRUE(game.text_helper);
    EXPECT_TRUE(game.chosen);
    EXPECT_EQ(game.process_id, 42u);
    EXPECT_EQ(game.creation_time, 7u);
    EXPECT_EQ(game.executable, application.game.executable);
    application.text_helper = false;
    EXPECT_FALSE(platf::game3d::as_chosen(application).text_helper);
  }

  TEST(Game3dDetection, RejectsInvalidForegroundAndExecutableEvidence) {
    const std::array<std::filesystem::path, 1> modules {L"d3d11.dll"};
    const std::filesystem::path executable = LR"(D:\Games\Example\Example.exe)";
    auto window = game_window();
    for (const auto status : {foreground::status_e::no_foreground, foreground::status_e::shell_surface, foreground::status_e::foreground_changed, foreground::status_e::cloaked, foreground::status_e::minimized, foreground::status_e::interactive_move_size}) {
      window.status = status;
      EXPECT_FALSE(is_game_candidate(executable, modules, window, capture));
    }
    window = game_window();
    window.process_id = 0;
    EXPECT_FALSE(is_game_candidate(executable, modules, window, capture));
    window = game_window();
    window.window = 0;
    EXPECT_FALSE(is_game_candidate(executable, modules, window, capture));
    EXPECT_FALSE(is_game_candidate(L"Example.exe", modules, game_window(), capture));
    EXPECT_FALSE(is_game_candidate(LR"(D:\Games\Example\Example.dll)", modules, game_window(), capture));
  }

  TEST(Game3dDetectionConfirmation, EveryCandidateNeedsTwoSecondsOfSustainedEvidence) {
    detection_confirmation confirmation;
    const auto candidate = generic_game();
    EXPECT_FALSE(confirmation.observe(candidate, capture, start));
    EXPECT_FALSE(confirmation.observe(candidate, capture, start + 1999ms));
    const auto confirmed = confirmation.observe(candidate, capture, start + 2s);
    ASSERT_TRUE(confirmed);
    EXPECT_EQ(confirmed->executable, candidate.executable);
    EXPECT_TRUE(confirmation.observe(candidate, capture, start + 4s));
  }

  TEST(Game3dDetectionConfirmation, ProcessWindowExecutableAndCaptureChangesRestartConfirmation) {
    for (int change = 0; change < 5; ++change) {
      SCOPED_TRACE(change);
      detection_confirmation confirmation;
      auto candidate = generic_game();
      auto selected_capture = capture;
      EXPECT_FALSE(confirmation.observe(candidate, capture, start));
      switch (change) {
        case 0:
          ++candidate.process_id;
          break;
        case 1:
          ++candidate.creation_time;
          break;
        case 2:
          candidate.executable = LR"(D:\Games\Example\SP\Example.exe)";
          break;
        case 3:
          ++candidate.window;
          break;
        case 4:
          selected_capture = {-1920, 0, 0, 1080};
          break;
      }
      EXPECT_FALSE(confirmation.observe(candidate, selected_capture, start + 2s));
      EXPECT_TRUE(confirmation.observe(candidate, selected_capture, start + 4s));
    }
  }

  TEST(Game3dDetectionConfirmation, MissingObservationAndExplicitResetBreakContinuity) {
    detection_confirmation confirmation;
    const auto candidate = generic_game();
    EXPECT_FALSE(confirmation.observe(candidate, capture, start));
    EXPECT_FALSE(confirmation.observe(std::nullopt, capture, start + 2s));
    EXPECT_FALSE(confirmation.observe(candidate, capture, start + 4s));
    EXPECT_TRUE(confirmation.observe(candidate, capture, start + 6s));
    confirmation.reset();
    EXPECT_FALSE(confirmation.observe(candidate, capture, start + 8s));
    EXPECT_TRUE(confirmation.observe(candidate, capture, start + 10s));
  }

  TEST(Game3dDetectionConfirmation, StaleOrReversedPollTimesCannotConfirmPastEvidence) {
    detection_confirmation confirmation;
    const auto candidate = generic_game();
    EXPECT_FALSE(confirmation.observe(candidate, capture, start));
    EXPECT_FALSE(confirmation.observe(candidate, capture, start + 6s));
    EXPECT_TRUE(confirmation.observe(candidate, capture, start + 8s));
    EXPECT_FALSE(confirmation.observe(candidate, capture, start + 7s));
    EXPECT_TRUE(confirmation.observe(candidate, capture, start + 9s));
  }

  TEST(Game3dDetectionConfirmation, EvidenceNeedsProcessAndDisplayIdentity) {
    for (int missing = 0; missing < 4; ++missing) {
      SCOPED_TRACE(missing);
      detection_confirmation confirmation;
      auto candidate = generic_game();
      auto selected_capture = capture;
      switch (missing) {
        case 0:
          candidate.process_id = 0;
          break;
        case 1:
          candidate.creation_time = 0;
          break;
        case 2:
          candidate.window = 0;
          break;
        case 3:
          selected_capture.right = selected_capture.left;
          break;
      }
      EXPECT_FALSE(confirmation.observe(candidate, selected_capture, start));
      EXPECT_FALSE(confirmation.observe(candidate, selected_capture, start + 2s));
    }
  }
  TEST(Game3dDetection, TextGameNeedsDirectWriteTextAndAClientOnTheOutput) {
    const std::array<std::filesystem::path, 3> direct_write {L"d3d11.dll", L"DWrite.dll", L"d2d1.dll"};
    const std::array<std::filesystem::path, 2> without_direct2d {L"d3d11.dll", L"dwrite.dll"};
    const std::array<std::filesystem::path, 1> graphics_only {L"d3d11.dll"};
    const std::filesystem::path game = LR"(D:\Games\Novel\novel.exe)";
    const platf::game3d::detail::executable_imports_t none {};
    EXPECT_TRUE(is_text_game_candidate(game, direct_write, game_window(), capture, false, none));
    // The host converts a text game from the captured picture, so a window qualifies too,
    // which an add-on game never does.
    EXPECT_TRUE(is_text_game_candidate(game, direct_write, windowed_game_window(), capture, false, none));
    EXPECT_FALSE(is_game_candidate(game, direct_write, windowed_game_window(), capture));
    // A window reaching past the captured output is not wholly on it.
    auto off_output = windowed_game_window();
    off_output.client_screen_rect = {1500, 100, 2140, 580};
    EXPECT_FALSE(is_text_game_candidate(game, direct_write, off_output, capture, false, none));
    auto other_output = windowed_game_window();
    other_output.client_screen_rect = {2000, 100, 2640, 580};
    EXPECT_FALSE(is_text_game_candidate(game, direct_write, other_output, capture, false, none));
    // Without both libraries and without a GDI text import there is no text to find.
    EXPECT_FALSE(is_text_game_candidate(game, without_direct2d, game_window(), capture, false, none));
    EXPECT_FALSE(is_text_game_candidate(game, graphics_only, game_window(), capture, false, none));
    // The exclusion list applies to both kinds.
    EXPECT_FALSE(is_text_game_candidate(LR"(C:\Program Files (x86)\Steam\steam.exe)", direct_write, game_window(), capture, false, none));
  }

  TEST(Game3dDetection, AGdiTextGameIsA32BitProgramWithAGameLibrary) {
    const std::filesystem::path game = LR"(D:\Games\Novel\novel.exe)";
    const platf::game3d::detail::executable_imports_t gdi {false, true}, none {};
    const std::array<std::filesystem::path, 3> with_sound {L"kernel32.dll", L"GDI32.dll", L"DSOUND.dll"};
    const std::array<std::filesystem::path, 2> without {L"kernel32.dll", L"gdi32.dll"};
    EXPECT_TRUE(is_text_game_candidate(game, with_sound, windowed_game_window(), capture, false, gdi));
    // A program that draws text with GDI and loads nothing a game loads is any utility.
    EXPECT_FALSE(is_text_game_candidate(game, without, windowed_game_window(), capture, false, gdi));
    // A game library alone does not make a text game.
    EXPECT_FALSE(is_text_game_candidate(game, with_sound, windowed_game_window(), capture, false, none));
    // 64-bit programs that draw text with GDI are ordinary applications.
    EXPECT_FALSE(is_text_game_candidate(game, with_sound, windowed_game_window(), capture, true, gdi));
    for (const auto *library : {L"XAudio2_9.dll", L"xinput1_4.dll", L"d3d9.dll", L"DDRAW.dll", L"dinput8.dll", L"fmodex.dll", L"OpenAL32.dll"}) {
      const std::array<std::filesystem::path, 1> loaded {library};
      EXPECT_TRUE(platf::game3d::detail::game_library_loaded(loaded)) << std::filesystem::path {library}.string();
    }
    for (const auto *library : {L"winmm.dll", L"d3d11.dll", L"xaudio.dll", L"dsound.dll.mui"}) {
      const std::array<std::filesystem::path, 1> loaded {library};
      EXPECT_FALSE(platf::game3d::detail::game_library_loaded(loaded)) << std::filesystem::path {library}.string();
    }
  }

  TEST(Game3dDetection, A64BitTextGameImportsDirect2DItself) {
    const std::filesystem::path game = LR"(D:\Games\Novel\novel64.exe)";
    const platf::game3d::detail::executable_imports_t direct2d {true, false}, none {};
    const std::array<std::filesystem::path, 4> loaded {L"d3d11.dll", L"dwrite.dll", L"d2d1.dll", L"XAudio2_9.dll"};
    const std::array<std::filesystem::path, 3> silent {L"d3d11.dll", L"dwrite.dll", L"d2d1.dll"};
    EXPECT_TRUE(is_text_game_candidate(game, loaded, windowed_game_window(), capture, true, direct2d));
    EXPECT_TRUE(is_text_game_candidate(game, loaded, game_window(), capture, true, direct2d));
    // Many 64-bit programs have both libraries loaded; that alone marks nothing.
    EXPECT_FALSE(is_text_game_candidate(game, loaded, game_window(), capture, true, none));
    // A program that draws with Direct2D and loads nothing a game loads is an application.
    EXPECT_FALSE(is_text_game_candidate(game, silent, game_window(), capture, true, direct2d));
  }

  // An engine that takes glyph bitmaps from GDI and composes its text itself. Where it draws
  // with Direct3D 11 the helper follows the texture its text is loaded into; elsewhere nothing
  // the helper watches ever carries that text.
  TEST(Game3dDetection, AGameThatComposesItsTextFromGdiGlyphsIsATextGameFollowedOnlyThroughDirect3D11) {
    using platf::game3d::detail::text_helper_serves;
    const std::filesystem::path game = LR"(D:\Games\Novel\novel64.exe)";
    const platf::game3d::detail::executable_imports_t glyphs {false, false, true}, gdi {false, true, false}, both {false, true, true}, direct2d {true, false, false}, none {};
    const std::array<std::filesystem::path, 4> loaded {L"d3d9.dll", L"gdi32.dll", L"DSOUND.dll", L"DINPUT.dll"};
    const std::array<std::filesystem::path, 4> direct3d11 {L"D3D11.dll", L"gdi32.dll", L"DSOUND.dll", L"DINPUT.dll"};
    const std::array<std::filesystem::path, 2> silent {L"d3d11.dll", L"gdi32.dll"};
    const std::array<std::filesystem::path, 3> direct_write {L"dwrite.dll", L"d2d1.dll", L"DSOUND.dll"};
    for (const bool native : {true, false}) {
      EXPECT_TRUE(is_text_game_candidate(game, loaded, windowed_game_window(), capture, native, glyphs)) << native;
      EXPECT_TRUE(is_text_game_candidate(game, loaded, game_window(), capture, native, glyphs)) << native;
      // Without a game library it is any program that measures or renders glyphs.
      EXPECT_FALSE(is_text_game_candidate(game, silent, windowed_game_window(), capture, native, glyphs)) << native;
      EXPECT_FALSE(text_helper_serves(loaded, native, glyphs)) << native;
      EXPECT_FALSE(text_helper_serves(loaded, native, none)) << native;
      EXPECT_TRUE(is_text_game_candidate(game, direct3d11, windowed_game_window(), capture, native, glyphs)) << native;
      EXPECT_TRUE(text_helper_serves(direct3d11, native, glyphs)) << native;
      // The Direct3D 11 part needs no glyph call: it serves any text game that draws with it.
      EXPECT_TRUE(text_helper_serves(direct3d11, native, none)) << native;
      // A drawing call the helper watches is worth loading it for.
      EXPECT_TRUE(text_helper_serves(loaded, native, gdi)) << native;
      EXPECT_TRUE(text_helper_serves(loaded, native, both)) << native;
      EXPECT_TRUE(text_helper_serves(loaded, native, direct2d)) << native;
    }
    // Loaded Direct2D marks a 32-bit text game, and there the helper watches it; in a 64-bit
    // process it marks nothing.
    EXPECT_TRUE(text_helper_serves(direct_write, false, glyphs));
    EXPECT_FALSE(text_helper_serves(direct_write, true, glyphs));
  }

  // A 3D game's executable can import the glyph function as well, for a font tool or a message
  // box of its own. Taken for a text game it would never be offered the add-on.
  TEST(Game3dDetection, TheGlyphFunctionMarksNoTextGameInADirect3D12Executable) {
    const std::filesystem::path game = LR"(D:\Games\Example\Example.exe)";
    const platf::game3d::detail::executable_imports_t glyphs {.gdi_glyphs = true}, direct3d12 {.gdi_text = true, .gdi_glyphs = true, .direct3d12 = true}, direct2d {.direct2d_text = true, .direct3d12 = true};
    const std::array<std::filesystem::path, 3> loaded {L"d3d12.dll", L"gdi32.dll", L"xinput1_4.dll"};
    EXPECT_FALSE(is_text_game_candidate(game, loaded, game_window(), capture, true, direct3d12));
    EXPECT_TRUE(is_game_candidate(game, loaded, game_window(), capture));
    // An overlay can load Direct3D 12 into a text game that draws by other means.
    EXPECT_TRUE(is_text_game_candidate(game, loaded, game_window(), capture, true, glyphs));
    // Direct2D text stays a text game's mark, and a 32-bit process can never run the add-on.
    EXPECT_TRUE(is_text_game_candidate(game, loaded, game_window(), capture, true, direct2d));
    EXPECT_TRUE(is_text_game_candidate(game, loaded, game_window(), capture, false, direct3d12));
  }

  TEST(Game3dDetection, AnImportTableNamesDirect3D12OrStreamlineInItsPlace) {
    const auto file = std::filesystem::temp_directory_path() / ("sunshine-game3d-imports-" + std::to_string(GetCurrentProcessId()) + ".exe");
    std::ifstream input(SUNSHINE_TEST_RESHADE_DLL, std::ios::binary);
    const std::string image {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    // One name of the image's import table is replaced; every other byte stays.
    const auto imported = image.find("api-ms-win-crt-");
    ASSERT_NE(imported, std::string::npos);
    for (const auto &[library, expected] : {std::pair {"d3d12.dll", true}, std::pair {"D3D12.dll", true}, std::pair {"sl.interposer.dll", true}, std::pair {"d3d11.dll", false}}) {
      SCOPED_TRACE(library);
      auto changed = image;
      ASSERT_LT(std::strlen(library), std::strlen(changed.c_str() + imported));
      changed.replace(imported, std::strlen(library) + 1, library, std::strlen(library) + 1);
      std::ofstream(file, std::ios::binary | std::ios::trunc) << changed;
      EXPECT_EQ(platf::game3d::detail::inspect_imports(file).direct3d12, expected);
    }
    std::error_code error;
    std::filesystem::remove(file, error);
  }

  TEST(Game3dDetection, AKindChangeRestartsConfirmation) {
    detection_confirmation confirmation;
    auto game = generic_game();
    EXPECT_FALSE(confirmation.observe(game, capture, start));
    game.kind = platf::game3d::game_kind_e::text_hook;
    // The same process reported as another kind is a new candidate and waits again.
    EXPECT_FALSE(confirmation.observe(game, capture, start + 3s));
    const auto confirmed = confirmation.observe(game, capture, start + 5s);
    ASSERT_TRUE(confirmed);
    EXPECT_EQ(confirmed->kind, platf::game3d::game_kind_e::text_hook);
  }
}  // namespace
