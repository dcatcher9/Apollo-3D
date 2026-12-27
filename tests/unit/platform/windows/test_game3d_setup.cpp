// SPDX-License-Identifier: GPL-3.0-only
#include "src/platform/windows/game3d_anti_cheat.h"
#include "src/platform/windows/game3d_setup.h"
#include "src/platform/windows/game3d_win32_util.h"
#include "tests/fixtures/game3d_reshade_version.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <Windows.h>

namespace {
  namespace fs = std::filesystem;
  namespace game3d = platf::game3d;
  using decision = game3d::detail::setup_decision_e;
  using state = game3d::installation_state_e;
  using published = game3d::detail::published_state_e;
  using game3d::detail::conversion_of;
  using word = game3d::detail::own_stereo_e;
  using namespace std::chrono_literals;

  void write(const fs::path &path, const std::string &value) {
    std::ofstream(path, std::ios::binary) << value;
  }

  std::string read(const fs::path &path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
  }

  class Game3DSetup: public testing::Test {
  protected:
    fs::path root;
    fs::path game;
    fs::path bundle;
    fs::path choices;
    std::vector<std::string> progress;

    void SetUp() override {
      static std::atomic<unsigned> serial {};
      root = fs::temp_directory_path() / ("sunshine-game3d-setup-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(serial++));
      // Four parents inside the fixture: the anti-cheat walk never reaches the real temp folder.
      game = root / "drive" / "library" / "common" / "Media Center" / "MediaCenter.exe";
      bundle = root / "host package";
      choices = root / "config" / "game3d_setup.json";
      fs::create_directories(game.parent_path());
      fs::create_directories(bundle);
      fs::create_directories(choices.parent_path());
      write(game, "unknown fullscreen Direct3D application");
      write(bundle / "SunshineSBS.addon64", "matching bundled addon");
      write(bundle / "SunshineSBS-LICENSES.txt", "matching bundled licenses");
      // Stand-ins for the bundled installers, so a test can prove whether setup ran them.
      write(bundle / "install-runtime.ps1", "param([string] $GameExecutable)\n$directory = Split-Path -Parent $GameExecutable\nCopy-Item -LiteralPath '" + fs::path(SUNSHINE_TEST_RESHADE_DLL).string() + "' -Destination (Join-Path $directory 'dxgi.dll')\n[IO.File]::WriteAllText((Join-Path $directory 'ReShade.ini'), \"[ADDON]`r`nAddonPath=.`r`n\")\n");
      addon_installer("Copy-Item -LiteralPath (Join-Path $AddonDirectory 'SunshineSBS.addon64') -Destination (Join-Path $directory 'SunshineSBS.addon64')");
    }

    void TearDown() override {
      std::error_code error;
      fs::remove_all(root, error);
    }

    void addon_installer(const std::string &body) {
      write(bundle / "install.ps1", "param([string] $GameExecutable, [string] $AddonDirectory, [switch] $AllowRunningGame)\n$directory = Split-Path -Parent $GameExecutable\n" + body + "\n");
    }

    std::vector<fs::path> game_files() const {
      std::vector<fs::path> result;
      for (const auto &entry : fs::recursive_directory_iterator(root / "drive")) {
        result.push_back(entry.path());
      }
      std::sort(result.begin(), result.end());
      return result;
    }

    game3d::detail::setup_outcome apply(game3d::detail::setup_decisions &decisions) {
      const auto record = [this](const std::string &detail) {
        progress.push_back(detail);
      };
      return game3d::detail::apply_setup(game, decisions, record, bundle);
    }

    void installed_addon(const std::string &content) {
      fs::copy_file(SUNSHINE_TEST_RESHADE_DLL, game.parent_path() / "dxgi.dll");
      write(game.parent_path() / "ReShade.ini", "[GENERAL]\n");
      write(game.parent_path() / "SunshineSBS.addon64", content);
    }
  };

  TEST_F(Game3DSetup, OversizeChoicePreservesTheSavedDocument) {
    game3d::detail::setup_decisions decisions {choices};
    ASSERT_TRUE(decisions.record(game, "original", decision::install));
    std::string error;
    EXPECT_FALSE(decisions.record(game, std::string(1024 * 1024, 'x'), decision::install, false, &error));
    EXPECT_NE(error.find("1 MiB"), std::string::npos);
    EXPECT_EQ(decisions.lookup(game, "original"), decision::install);
    game3d::detail::setup_decisions restarted {choices};
    EXPECT_EQ(restarted.lookup(game, "original"), decision::install);
  }

  TEST_F(Game3DSetup, UnconfirmedFullscreenApplicationIsOfferedAndNeverWritten) {
    game3d::detail::setup_decisions decisions {choices};
    const auto before = game_files();
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::ready_to_install);
    EXPECT_EQ(outcome.installation.state, state::missing_reshade);
    EXPECT_EQ(outcome.identity, game3d::detail::installation_identity(game));
    EXPECT_TRUE(progress.empty());
    EXPECT_EQ(game_files(), before);
    // Offering records nothing either; only the user's choice is persisted.
    EXPECT_FALSE(fs::exists(choices));
  }

  TEST_F(Game3DSetup, ForeignProxyIsNeitherOfferedNorRetriedAfterAnEarlierConfirmation) {
    game3d::detail::setup_decisions decisions {choices};
    // Confirmed while the folder was fresh; another injector's proxy arrived afterwards.
    ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::install));
    write(game.parent_path() / "dxgi.dll", "an upscaler mod's proxy");
    const auto before = game_files();
    for (int launch = 0; launch < 2; ++launch) {
      const auto outcome = apply(decisions);
      EXPECT_EQ(outcome.installation.state, state::unavailable);
      EXPECT_EQ(outcome.state, published::installation);
      EXPECT_NE(outcome.installation.detail.find("dxgi.dll"), std::string::npos) << outcome.installation.detail;
    }
    // No installer ran and nothing was written or replaced.
    EXPECT_TRUE(progress.empty());
    EXPECT_EQ(game_files(), before);
  }

  TEST_F(Game3DSetup, TheOfferNamesAModLoaderThatStaysInTheFolder) {
    game3d::detail::setup_decisions decisions {choices};
    EXPECT_EQ(apply(decisions).installation.detail.find("Other software"), std::string::npos);
    write(game.parent_path() / "winmm.dll", "a mod loader");
    const auto before = game_files();
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::ready_to_install);
    EXPECT_NE(outcome.installation.detail.find("(winmm.dll) stays as it is"), std::string::npos) << outcome.installation.detail;
    EXPECT_NE(outcome.installation.detail.find("delete dxgi.dll and ReShade.ini"), std::string::npos) << outcome.installation.detail;
    EXPECT_EQ(game_files(), before);
  }

  TEST_F(Game3DSetup, DeclinedExecutableIsNeverWrittenEvenWhereReShadeExists) {
    game3d::detail::setup_decisions decisions {choices};
    ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::never));
    auto before = game_files();
    auto outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::declined);
    EXPECT_NE(outcome.installation.detail.find("or convert its picture"), std::string::npos);
    EXPECT_EQ(game_files(), before);
    // A user-installed runtime does not override the choice: the add-on is not installed.
    fs::copy_file(SUNSHINE_TEST_RESHADE_DLL, game.parent_path() / "dxgi.dll");
    write(game.parent_path() / "ReShade.ini", "[GENERAL]\n");
    before = game_files();
    outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::declined);
    EXPECT_EQ(outcome.installation.state, state::missing_addon);
    EXPECT_EQ(game_files(), before);
    // An add-on that is there can run in the game, and then the answer does not keep it 2D.
    write(game.parent_path() / "SunshineSBS.addon64", "an older add-on");
    outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::declined);
    EXPECT_EQ(outcome.installation.detail.find("convert"), std::string::npos);
  }

  // A folder that cannot be set up is reported with a notification. Whoever declined the game
  // asked not to hear of it, and hears the reason after choosing to set it up.
  TEST_F(Game3DSetup, ADeclinedGameStaysDeclinedWhereItsFolderCannotBeSetUp) {
    game3d::detail::setup_decisions decisions {choices};
    const auto proxy = game.parent_path() / "dxgi.dll";
    const auto configuration = game.parent_path() / "ReShade.ini";
    for (const std::string reason : {"ReShade 6.7.1", "dxgi.dll"}) {
      SCOPED_TRACE(reason);
      if (reason == "dxgi.dll") {
        write(proxy, "an upscaler mod's proxy");
        fs::remove(configuration);
      } else {
        game3d_fixture::write_reshade(proxy, 6, 7, 1);
        write(configuration, "[GENERAL]\n");
      }
      const auto before = game_files();
      ASSERT_TRUE(decisions.record(game, {}, decision::never));
      auto outcome = apply(decisions);
      EXPECT_EQ(outcome.state, published::declined);
      EXPECT_EQ(outcome.identity, game3d::detail::installation_identity(game));
      ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::install));
      outcome = apply(decisions);
      EXPECT_EQ(outcome.state, published::installation);
      EXPECT_EQ(outcome.installation.state, state::unavailable);
      EXPECT_NE(outcome.installation.detail.find(reason), std::string::npos) << outcome.installation.detail;
      EXPECT_TRUE(progress.empty());
      EXPECT_EQ(game_files(), before);
    }
  }

  TEST_F(Game3DSetup, ConfirmedExecutableInstallsOnceAndConsumesTheConfirmation) {
    game3d::detail::setup_decisions decisions {choices};
    ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::install));
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.installation.state, state::installed) << outcome.installation.detail;
    EXPECT_EQ(outcome.state, published::installation);
    EXPECT_EQ(progress.size(), 1U);
    EXPECT_TRUE(fs::exists(game.parent_path() / "dxgi.dll"));
    EXPECT_EQ(read(game.parent_path() / "SunshineSBS.addon64"), "matching bundled addon");
    EXPECT_EQ(decisions.lookup(game, game3d::detail::installation_identity(game)), decision::none);
    // A later removal of ReShade is offered again rather than silently reinstalled.
    fs::remove(game.parent_path() / "dxgi.dll");
    fs::remove(game.parent_path() / "ReShade.ini");
    EXPECT_EQ(apply(decisions).state, published::ready_to_install);
    EXPECT_FALSE(fs::exists(game.parent_path() / "dxgi.dll"));
  }

  TEST_F(Game3DSetup, ConfirmationAppliesOnlyToTheConfirmedExecutableFile) {
    game3d::detail::setup_decisions decisions {choices};
    ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::install));
    write(game, "an updated or replaced executable");
    const auto before = game_files();
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::ready_to_install);
    EXPECT_EQ(outcome.identity, game3d::detail::installation_identity(game));
    EXPECT_EQ(game_files(), before);
  }

  TEST_F(Game3DSetup, FailedConfirmedSetupRollsBackAndKeepsTheConfirmationForRetry) {
    game3d::detail::setup_decisions decisions {choices};
    const auto identity = game3d::detail::installation_identity(game);
    ASSERT_TRUE(decisions.record(game, identity, decision::install));
    addon_installer("Write-Error 'addon-step-failure'\nexit 1");
    const auto before = game_files();
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.installation.state, state::unavailable);
    EXPECT_EQ(game_files(), before);
    EXPECT_EQ(decisions.lookup(game, identity), decision::install);
  }

  TEST_F(Game3DSetup, AntiCheatRefusesEvenAConfirmedExecutable) {
    game3d::detail::setup_decisions decisions {choices};
    ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::install));
    fs::create_directory(game.parent_path() / "EasyAntiCheat");
    const auto before = game_files();
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.installation.state, state::anti_cheat);
    EXPECT_EQ(outcome.state, published::installation);
    EXPECT_TRUE(outcome.identity.empty());
    EXPECT_EQ(game_files(), before);
  }

  TEST_F(Game3DSetup, AntiCheatDoesNotStopUpdatesWhereTheUserInstalledReShade) {
    game3d::detail::setup_decisions decisions {choices};
    fs::create_directory(game.parent_path().parent_path() / "EasyAntiCheat");
    fs::copy_file(SUNSHINE_TEST_RESHADE_DLL, game.parent_path() / "dxgi.dll");
    write(game.parent_path() / "ReShade.ini", "[GENERAL]\n");
    write(game.parent_path() / "SunshineSBS.addon64", "old addon");
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.installation.state, state::updated) << outcome.installation.detail;
    EXPECT_EQ(read(game.parent_path() / "SunshineSBS.addon64"), "matching bundled addon");
  }

  TEST_F(Game3DSetup, ExistingReShadeFolderReceivesTheAddonOnlyAfterConfirmation) {
    game3d::detail::setup_decisions decisions {choices};
    // The user's own ReShade, for example for depth effects that use Generic Depth.
    fs::copy_file(SUNSHINE_TEST_RESHADE_DLL, game.parent_path() / "dxgi.dll");
    write(game.parent_path() / "ReShade.ini", "[GENERAL]\n");
    const auto before = game_files();
    auto outcome = apply(decisions);
    EXPECT_EQ(outcome.state, published::ready_to_install);
    EXPECT_EQ(outcome.installation.state, state::missing_addon);
    EXPECT_TRUE(outcome.installation.reshade_present);
    EXPECT_EQ(outcome.identity, game3d::detail::installation_identity(game));
    EXPECT_TRUE(progress.empty());
    EXPECT_EQ(game_files(), before);
    EXPECT_FALSE(fs::exists(choices));
    ASSERT_TRUE(decisions.record(game, outcome.identity, decision::install));
    outcome = apply(decisions);
    EXPECT_EQ(outcome.installation.state, state::installed) << outcome.installation.detail;
    EXPECT_EQ(progress.size(), 1U);
    EXPECT_EQ(read(game.parent_path() / "SunshineSBS.addon64"), "matching bundled addon");
    EXPECT_EQ(decisions.lookup(game, game3d::detail::installation_identity(game)), decision::none);
  }

  TEST_F(Game3DSetup, InstalledAddonUpdatesWithoutAConfirmation) {
    game3d::detail::setup_decisions decisions {choices};
    installed_addon("old addon");
    const auto outcome = apply(decisions);
    EXPECT_EQ(outcome.installation.state, state::updated) << outcome.installation.detail;
    EXPECT_EQ(read(game.parent_path() / "SunshineSBS.addon64"), "matching bundled addon");
    // The installation is remembered for the host's next start; it is no choice of the owner's.
    EXPECT_EQ(decisions.installations(), std::vector {game});
    EXPECT_EQ(decisions.lookup(game, game3d::detail::installation_identity(game)), decision::none);
  }

  TEST_F(Game3DSetup, TheHostsStartBringsARememberedInstallationToItsVersion) {
    const auto addon = game.parent_path() / "SunshineSBS.addon64";
    {
      game3d::detail::setup_decisions decisions {choices};
      ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::install));
      ASSERT_EQ(apply(decisions).installation.state, state::installed);
      // Seen again, it is remembered once.
      ASSERT_EQ(apply(decisions).installation.state, state::current);
    }
    write(bundle / "SunshineSBS.addon64", "addon of the next host");
    game3d::detail::setup_decisions restarted {choices};
    ASSERT_EQ(restarted.installations(), std::vector {game});
    const auto status = game3d::detail::update_remembered_installation(game, restarted, bundle);
    EXPECT_EQ(status.state, state::updated) << status.detail;
    EXPECT_EQ(read(addon), "addon of the next host");
    EXPECT_EQ(read(fs::path(addon) += ".previous"), "matching bundled addon");
    EXPECT_EQ(game3d::detail::update_remembered_installation(game, restarted, bundle).state, state::current);
    // Choices saved later keep the list.
    ASSERT_TRUE(restarted.record(game, {}, decision::never));
    game3d::detail::setup_decisions again {choices};
    EXPECT_EQ(again.installations(), std::vector {game});
    EXPECT_EQ(again.lookup(game, {}), decision::never);
  }

  TEST_F(Game3DSetup, TheHostsStartLeavesEveryOtherGameAlone) {
    const auto addon = game.parent_path() / "SunshineSBS.addon64";
    installed_addon("old addon");
    game3d::detail::setup_decisions decisions {choices};
    const auto update = [&](const fs::path &executable) {
      return game3d::detail::update_remembered_installation(executable, decisions, bundle).state;
    };
    const auto before = game_files();

    ASSERT_TRUE(decisions.record(game, game3d::detail::installation_identity(game), decision::never));
    EXPECT_EQ(update(game), state::update_available) << "declined";
    ASSERT_TRUE(decisions.record(game, {}, decision::none));

    // Where the owner installed ReShade beside anti-cheat software, the add-on is updated only
    // around a session of the game.
    const auto marker = game.parent_path().parent_path() / "EasyAntiCheat";
    fs::create_directory(marker);
    EXPECT_EQ(update(game), state::update_available) << "anti-cheat";
    fs::remove(marker);

    const auto locked = CreateFileW(addon.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(locked, INVALID_HANDLE_VALUE);
    EXPECT_EQ(update(game), state::update_pending) << "locked";
    CloseHandle(locked);

    // Any program can stand in for the running game; this one is stopped before it does a thing.
    std::array<wchar_t, MAX_PATH> system {};
    ASSERT_NE(GetSystemDirectoryW(system.data(), system.size()), 0u);
    fs::copy_file(fs::path(system.data()) / "cmd.exe", game, fs::copy_options::overwrite_existing);
    STARTUPINFOW startup {.cb = sizeof(startup)};
    PROCESS_INFORMATION running {};
    ASSERT_TRUE(CreateProcessW(game.c_str(), nullptr, nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &running));
    EXPECT_EQ(update(game), state::update_pending) << "running";
    TerminateProcess(running.hProcess, 0);
    WaitForSingleObject(running.hProcess, 10000);
    CloseHandle(running.hThread);
    CloseHandle(running.hProcess);

    EXPECT_EQ(read(addon), "old addon");
    EXPECT_EQ(game_files(), before);

    // An add-on its owner removed does not come back, and a game that is gone is no failure.
    fs::remove(addon);
    EXPECT_EQ(update(game), state::missing_addon);
    EXPECT_FALSE(fs::exists(addon));
    EXPECT_EQ(update(root / "drive" / "uninstalled" / "game.exe"), state::unavailable);
    EXPECT_FALSE(fs::exists(root / "drive" / "uninstalled"));
  }

  // The folder alone cannot show that ReShade leaves the add-on out or is not loaded at all.
  TEST_F(Game3DSetup, AnAddonMissingFromTheRunningGameIsReportedAfterASecondLook) {
    using namespace std::chrono_literals;
    const auto addon = game.parent_path() / "SunshineSBS.addon64";
    installed_addon("old addon");
    WIN32_FILE_ATTRIBUTE_DATA file {};
    ASSERT_TRUE(GetFileAttributesExW(addon.c_str(), GetFileExInfoStandard, &file));
    const auto installed = (std::uint64_t {file.ftCreationTime.dwHighDateTime} << 32) | file.ftCreationTime.dwLowDateTime;
    // An update since then is no new installation: the game could load an add-on when it started.
    ASSERT_EQ(game3d::update_existing_addon(game, bundle).state, state::updated);
    const auto current = game3d::inspect_installation(game, bundle);
    ASSERT_EQ(current.state, state::current);

    game3d::detected_game running;
    running.creation_time = installed + 1;
    auto loaded = running;
    loaded.addon_loaded = true;
    const auto start = std::chrono::steady_clock::time_point {100s};
    game3d::detail::addon_load_check check;
    check.begin(running, current, start);
    // A game can show its window well before the Direct3D device with which ReShade loads add-ons.
    EXPECT_FALSE(check.look(running, start + 2s));
    EXPECT_FALSE(check.look(running, start + 29s));
    EXPECT_EQ(check.look(running, start + 30s), std::optional(true));
    // Said once, and taken back when the add-on comes after all.
    EXPECT_FALSE(check.look(running, start + 60s));
    EXPECT_EQ(check.look(loaded, start + 62s), std::optional(false));
    EXPECT_FALSE(check.look(loaded, start + 64s));

    // In time: there is nothing to say.
    check.begin(running, current, start);
    EXPECT_FALSE(check.look(loaded, start + 10s));
    EXPECT_FALSE(check.look(loaded, start + 60s));
    check.begin(loaded, current, start);
    EXPECT_FALSE(check.look(loaded, start + 60s));
    // A game that ran before the add-on was installed loads it when it is started again.
    auto earlier = running;
    earlier.creation_time = installed - 1;
    check.begin(earlier, current, start);
    EXPECT_FALSE(check.look(earlier, start + 60s));
    // One whose add-on is still to be updated or is not there says so already.
    write(addon, "another addon");
    check.begin(running, game3d::inspect_installation(game, bundle), start);
    EXPECT_FALSE(check.look(running, start + 60s));
    fs::remove(addon);
    check.begin(running, game3d::inspect_installation(game, bundle), start);
    EXPECT_FALSE(check.look(running, start + 60s));
  }

  TEST_F(Game3DSetup, ChoicesPersistAcrossRestartsByPathAndIdentity) {
    const auto identity = game3d::file_identity(game);
    const auto other = game.parent_path() / "Other.exe";
    {
      game3d::detail::setup_decisions decisions {choices};
      EXPECT_EQ(decisions.lookup(game, identity), decision::none);
      ASSERT_TRUE(decisions.record(game, identity, decision::install));
      ASSERT_TRUE(decisions.record(other, "other identity", decision::never));
      EXPECT_FALSE(decisions.record(game.filename(), identity, decision::never));
      EXPECT_FALSE(decisions.record(other, {}, decision::install));
    }
    {
      game3d::detail::setup_decisions restarted {choices};
      EXPECT_EQ(restarted.lookup(game, identity), decision::install);
      std::wstring upper = game.wstring();
      std::transform(upper.begin(), upper.end(), upper.begin(), towupper);
      EXPECT_EQ(restarted.lookup(upper, identity), decision::install);
      EXPECT_EQ(restarted.lookup(game, "changed identity"), decision::none);
      // "Never" follows the executable path, including across game updates.
      EXPECT_EQ(restarted.lookup(other, "updated identity"), decision::never);
      ASSERT_TRUE(restarted.record(game, {}, decision::none));
    }
    game3d::detail::setup_decisions again {choices};
    EXPECT_EQ(again.lookup(game, identity), decision::none);
    EXPECT_EQ(again.lookup(other, {}), decision::never);
  }

  // An application its owner chose where no rule offered it is found again by its path alone,
  // since nothing else makes the host look at it; its file is still confirmed like any other.
  TEST_F(Game3DSetup, AChosenApplicationStaysChosenByItsPathUntilItIsStopped) {
    const auto identity = game3d::file_identity(game);
    const auto other = game.parent_path() / "Other.exe";
    {
      game3d::detail::setup_decisions decisions {choices};
      EXPECT_FALSE(decisions.chosen(game));
      ASSERT_TRUE(decisions.record(game, identity, decision::install, true));
      // An offer a rule made and the owner confirmed is no choice of this kind.
      ASSERT_TRUE(decisions.record(other, "other identity", decision::install));
      EXPECT_TRUE(decisions.chosen(game));
      EXPECT_FALSE(decisions.chosen(other));
    }
    {
      game3d::detail::setup_decisions restarted {choices};
      EXPECT_TRUE(restarted.chosen(game));
      EXPECT_FALSE(restarted.chosen(other));
      std::wstring upper = game.wstring();
      std::transform(upper.begin(), upper.end(), upper.begin(), towupper);
      EXPECT_TRUE(restarted.chosen(upper));
      // After a game update it is still found, and the new file is not yet confirmed.
      EXPECT_EQ(restarted.lookup(game, "changed identity"), decision::none);
      EXPECT_EQ(restarted.lookup(game, identity), decision::install);
      // Confirming the new file keeps it chosen.
      ASSERT_TRUE(restarted.record(game, "changed identity", decision::install, true));
      EXPECT_TRUE(restarted.chosen(game));
      // Stopped: it is no game to the host any more, and the refusal carries no mark.
      ASSERT_TRUE(restarted.record(game, {}, decision::never, true));
      EXPECT_FALSE(restarted.chosen(game));
    }
    game3d::detail::setup_decisions again {choices};
    EXPECT_FALSE(again.chosen(game));
    EXPECT_EQ(again.lookup(game, identity), decision::never);
    // A file written before this mark existed holds none.
    write(choices, R"({"version": 1, "executables": [{"path": ")" + game.generic_string() + R"(", "identity": "x", "decision": "install"}]})");
    game3d::detail::setup_decisions older {choices};
    EXPECT_EQ(older.lookup(game, "x"), decision::install);
    EXPECT_FALSE(older.chosen(game));
  }

  TEST_F(Game3DSetup, TheApplicationsToChooseFromAreTheLatestInFrontOnePerExecutable) {
    using list_t = game3d::detail::choosable_applications;
    list_t list;
    const auto application = [&](const wchar_t *name, const std::uint32_t process) {
      game3d::detected_game result;
      result.executable = game.parent_path() / name;
      result.process_id = process;
      result.creation_time = process * 10u;
      result.name = fs::path {name}.stem().string();
      result.kind = game3d::game_kind_e::text_hook;
      result.chosen = true;
      return result;
    };
    const auto observe = [&](const game3d::detected_game &seen, const std::string &identity) {
      list.observe(seen, seen.executable.string(), identity);
    };
    observe(application(L"One.exe", 1u), "identity one");
    observe(application(L"Two.exe", 2u), "identity two");
    // A file that cannot be identified cannot be confirmed either: it is not listed.
    observe(application(L"Unknown.exe", 3u), {});
    ASSERT_EQ(list.entries().size(), 2u);
    EXPECT_EQ(list.entries()[0].game.name, "Two");
    // In front again, as a new process: one entry, the latest, first.
    observe(application(L"ONE.exe", 4u), "identity one, updated");
    ASSERT_EQ(list.entries().size(), 2u);
    EXPECT_EQ(list.entries()[0].game.process_id, 4u);
    EXPECT_EQ(list.entries()[1].game.name, "Two");
    // Only the path and identity the list shows name an entry.
    const auto one = (game.parent_path() / L"ONE.exe").string();
    EXPECT_TRUE(list.find(one, "identity one, updated"));
    EXPECT_FALSE(list.find(one, "identity one"));
    EXPECT_FALSE(list.find((game.parent_path() / "One.exe").string(), "identity one, updated"));
    EXPECT_FALSE(list.find((game.parent_path() / "Three.exe").string(), "identity one, updated"));
    // A list to pick from, not a history.
    for (std::uint32_t process = 10u; process < 10u + list_t::most; ++process) {
      observe(application((L"More" + std::to_wstring(process) + L".exe").c_str(), process), "identity");
    }
    ASSERT_EQ(list.entries().size(), list_t::most);
    EXPECT_EQ(list.entries()[0].game.process_id, 10u + list_t::most - 1u);
    EXPECT_FALSE(list.find(one, "identity one, updated"));
    // Closed applications go, and so does one that has been chosen.
    list.keep_if([](const game3d::detected_game &seen) {
      return seen.process_id != 10u;
    });
    EXPECT_EQ(list.entries().size(), list_t::most - 1u);
    list.forget(game.parent_path() / L"more11.EXE");
    EXPECT_EQ(list.entries().size(), list_t::most - 2u);
  }

  TEST_F(Game3DSetup, UnreadableChoicesCauseAnOfferNotAWrite) {
    write(choices, "{\"version\": 1, \"executables\": [{\"path\": \"relative.exe\", \"decision\": \"install\", \"identity\": \"x\"}]}");
    game3d::detail::setup_decisions decisions {choices};
    EXPECT_EQ(decisions.lookup(L"relative.exe", "x"), decision::none);
    const auto before = game_files();
    EXPECT_EQ(apply(decisions).state, published::ready_to_install);
    EXPECT_EQ(game_files(), before);
    write(choices, "not json");
    game3d::detail::setup_decisions corrupt {choices};
    EXPECT_EQ(apply(corrupt).state, published::ready_to_install);
    EXPECT_EQ(game_files(), before);
  }

  TEST_F(Game3DSetup, UnreadableChoicesAreReadAgainAndNeverOverwritten) {
    const auto identity = game3d::file_identity(game);
    const auto other = game.parent_path() / "Other.exe";
    {
      game3d::detail::setup_decisions decisions {choices};
      ASSERT_TRUE(decisions.record(other, "other identity", decision::never));
    }
    const auto saved = read(choices);
    {
      // Another program holds the file open without sharing it, for example a backup tool.
      game3d::detail::setup_decisions decisions {choices};
      const auto locked = CreateFileW(choices.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      ASSERT_NE(locked, INVALID_HANDLE_VALUE);
      EXPECT_EQ(decisions.lookup(other, {}), decision::none);
      // A new choice cannot replace the file it could not read.
      EXPECT_FALSE(decisions.record(game, identity, decision::install));
      CloseHandle(locked);
      EXPECT_EQ(read(choices), saved);
      // Read again once it is available: the earlier choice is still there.
      EXPECT_EQ(decisions.lookup(other, {}), decision::never);
      ASSERT_TRUE(decisions.record(game, identity, decision::install));
      EXPECT_EQ(decisions.lookup(other, {}), decision::never);
    }
    // A torn or damaged file is kept aside for recovery before the next choice is saved.
    const std::string torn = "{\"version\": 1, \"executables\": [{\"path\": ";
    write(choices, torn);
    {
      game3d::detail::setup_decisions decisions {choices};
      EXPECT_EQ(decisions.lookup(other, {}), decision::none);
      // A remembered installation is no reason to start a new file.
      decisions.remember_installation(game);
      EXPECT_EQ(read(choices), torn);
      ASSERT_TRUE(decisions.record(game, identity, decision::never));
    }
    std::vector<fs::path> aside;
    for (const auto &entry : fs::directory_iterator(choices.parent_path())) {
      if (entry.path().filename().string().starts_with("game3d_setup.json.bad-")) {
        aside.push_back(entry.path());
      }
    }
    ASSERT_EQ(aside.size(), 1U);
    EXPECT_EQ(read(aside.front()), torn);
    game3d::detail::setup_decisions restarted {choices};
    EXPECT_EQ(restarted.lookup(game, identity), decision::never);
    EXPECT_EQ(restarted.lookup(other, {}), decision::none);
    EXPECT_FALSE(fs::exists(choices.parent_path() / "game3d_setup.json.tmp"));
  }
  // A text game: nothing is written, the helper is loaded only after a confirmation, and the
  // confirmation stands for later starts until the user withdraws it.
  TEST_F(Game3DSetup, TextGameLoadsItsHelperOnlyAfterAStandingConfirmation) {
    game3d::detail::setup_decisions decisions(choices);
    int loads = 0;
    const auto no_anti_cheat = [](const fs::path &) {
      return std::string {};
    };
    const auto load = [&] {
      ++loads;
      return game3d::text_hook::load_result {game3d::text_hook::load_state_e::loaded, "running"};
    };
    const auto before = read(game);

    auto offered = game3d::detail::apply_text_hook_setup(game, decisions, no_anti_cheat, load);
    EXPECT_EQ(offered.state, published::ready_to_install);
    EXPECT_FALSE(offered.identity.empty());
    EXPECT_FALSE(offered.convert);
    EXPECT_EQ(conversion_of(offered), std::nullopt);
    EXPECT_EQ(loads, 0);

    ASSERT_TRUE(decisions.record(game, offered.identity, decision::install));
    for (int start = 1; start <= 2; ++start) {
      // Every start of the game loads the helper again without asking again.
      const auto active = game3d::detail::apply_text_hook_setup(game, decisions, no_anti_cheat, load);
      EXPECT_EQ(active.state, published::converting);
      EXPECT_TRUE(active.convert);
      EXPECT_EQ(conversion_of(active), true);
      EXPECT_TRUE(active.installation.addon_present);
      EXPECT_FALSE(active.retry_load);
      EXPECT_EQ(loads, start);
      EXPECT_EQ(decisions.lookup(game, offered.identity), decision::install);
    }

    ASSERT_TRUE(decisions.record(game, offered.identity, decision::never));
    const auto declined = game3d::detail::apply_text_hook_setup(game, decisions, no_anti_cheat, load);
    EXPECT_EQ(declined.state, published::declined);
    EXPECT_FALSE(declined.convert);
    EXPECT_EQ(conversion_of(declined), false);
    EXPECT_EQ(loads, 2);
    // Nothing was written beside the game at any point.
    EXPECT_EQ(read(game), before);
    EXPECT_EQ(std::distance(fs::directory_iterator(game.parent_path()), fs::directory_iterator {}), 1);
  }

  TEST_F(Game3DSetup, TextGameIsRefusedWithAntiCheatAndConvertedWithoutAHelperThatFails) {
    using load_state = game3d::text_hook::load_state_e;
    game3d::detail::setup_decisions decisions(choices);
    int loads = 0;
    auto outcome_of_load = load_state::failed;
    const auto load = [&] {
      ++loads;
      return game3d::text_hook::load_result {outcome_of_load, "refused."};
    };
    const auto clear = [](const fs::path &) {
      return std::string {};
    };
    const auto identity = game3d::file_identity(game);
    ASSERT_TRUE(decisions.record(game, identity, decision::install));
    // A confirmation never overrides the refusal, and the reason given is the one shown.
    const auto refused = game3d::detail::apply_text_hook_setup(game, decisions, [](const fs::path &) {
      return std::string {"anti-cheat here"};
    }, load);
    EXPECT_EQ(refused.state, published::installation);
    EXPECT_EQ(refused.installation.state, state::anti_cheat);
    EXPECT_EQ(refused.installation.detail, "anti-cheat here");
    EXPECT_FALSE(refused.convert);
    // Nobody answered: a program converted for want of 3D of its own stays converted.
    EXPECT_EQ(conversion_of(refused), std::nullopt);
    EXPECT_EQ(loads, 0);
    // The approval is for converting the game: a helper that does not come up is tried again,
    // and the game is converted meanwhile without protection for its text.
    const auto failed = game3d::detail::apply_text_hook_setup(game, decisions, clear, load);
    EXPECT_EQ(failed.state, published::converting);
    EXPECT_TRUE(failed.convert);
    EXPECT_TRUE(failed.retry_load);
    EXPECT_FALSE(failed.installation.addon_present);
    EXPECT_EQ(failed.installation.detail.rfind("refused.", 0), 0u);
    EXPECT_EQ(loads, 1);
    // A build without a helper for this kind of game converts it too, with nothing to retry.
    outcome_of_load = load_state::unavailable;
    const auto without = game3d::detail::apply_text_hook_setup(game, decisions, clear, load);
    EXPECT_EQ(without.state, published::converting);
    EXPECT_TRUE(without.convert);
    EXPECT_FALSE(without.retry_load);
    // A game that was closed before its approval is converted from its next start.
    outcome_of_load = load_state::not_running;
    const auto closed = game3d::detail::apply_text_hook_setup(game, decisions, clear, load);
    EXPECT_EQ(closed.state, published::approved);
    EXPECT_FALSE(closed.convert);
    EXPECT_EQ(conversion_of(closed), std::nullopt);
    EXPECT_FALSE(closed.retry_load);
    EXPECT_EQ(loads, 3);
    // A changed executable is a different file: its confirmation no longer applies.
    write(game, "a different build of the game, with a different size");
    const auto changed = game3d::detail::apply_text_hook_setup(game, decisions, clear, load);
    EXPECT_EQ(changed.state, published::ready_to_install);
    EXPECT_FALSE(changed.convert);
    EXPECT_EQ(conversion_of(changed), std::nullopt);
    EXPECT_EQ(loads, 3);
  }

  // A game that composes its text itself has nothing the helper could watch: approving it
  // converts it, and nothing is loaded into it, so the anti-cheat refusal has nothing to refuse.
  TEST_F(Game3DSetup, TextGameWithoutAHelperIsConvertedWithNothingLoadedOrRefused) {
    using load_state = game3d::text_hook::load_state_e;
    game3d::detail::setup_decisions decisions(choices);
    int refusals = 0;
    auto running = load_state::unavailable;
    const auto refusal = [&](const fs::path &) {
      ++refusals;
      return std::string {"anti-cheat here"};
    };
    const auto state_of = [&] {
      return game3d::text_hook::load_result {running, "composes its text itself."};
    };
    const auto offered = game3d::detail::apply_text_hook_setup(game, decisions, refusal, state_of, false);
    EXPECT_EQ(offered.state, published::ready_to_install);
    EXPECT_FALSE(offered.convert);
    // The offer says what will happen to this game: no helper is mentioned as being loaded.
    EXPECT_NE(offered.installation.detail.find("Nothing is loaded into the game"), std::string::npos);

    ASSERT_TRUE(decisions.record(game, offered.identity, decision::install));
    const auto active = game3d::detail::apply_text_hook_setup(game, decisions, refusal, state_of, false);
    EXPECT_EQ(active.state, published::converting);
    EXPECT_TRUE(active.convert);
    EXPECT_FALSE(active.retry_load);
    EXPECT_FALSE(active.installation.addon_present);
    EXPECT_EQ(active.installation.detail, "composes its text itself. Its text is not protected.");
    // Once the game has closed it is no longer converted, and the approval stands.
    running = load_state::not_running;
    const auto closed = game3d::detail::apply_text_hook_setup(game, decisions, refusal, state_of, false);
    EXPECT_EQ(closed.state, published::approved);
    EXPECT_FALSE(closed.convert);
    EXPECT_EQ(decisions.lookup(game, offered.identity), decision::install);
    EXPECT_EQ(refusals, 0);
  }

  // The rules can take one executable for a text game at one time and for an add-on game at
  // another. Leave to convert its picture is none to write into its folder, nor the reverse.
  TEST_F(Game3DSetup, AnApprovedConversionIsNoConsentToAnInstallation) {
    game3d::detail::setup_decisions decisions {choices};
    int loads = 0;
    const auto text_game = [&] {
      return game3d::detail::apply_text_hook_setup(game, decisions, game3d::injection_refusal, [&] {
        ++loads;
        return game3d::text_hook::load_result {game3d::text_hook::load_state_e::loaded, "running"};
      });
    };
    ASSERT_TRUE(decisions.record(game, text_game().identity, decision::install));
    ASSERT_EQ(text_game().state, published::converting);
    const auto before = game_files();
    const auto offered = apply(decisions);
    EXPECT_EQ(offered.state, published::ready_to_install);
    EXPECT_TRUE(progress.empty());
    EXPECT_EQ(game_files(), before);

    ASSERT_TRUE(decisions.record(game, offered.identity, decision::install));
    EXPECT_EQ(text_game().state, published::ready_to_install);
    EXPECT_EQ(loads, 1);
    // "Never" answers for the game, whatever it is taken for.
    ASSERT_TRUE(decisions.record(game, offered.identity, decision::never));
    EXPECT_EQ(text_game().state, published::declined);
    EXPECT_EQ(apply(decisions).state, published::declined);
  }

  TEST_F(Game3DSetup, NothingIsLoadedIntoAGameWithAntiCheatWhateverElseIsInItsFolder) {
    EXPECT_TRUE(game3d::injection_refusal(game).empty());
    // An existing ReShade installation lifts the refusal for an add-on installation, which only
    // adds a file beside it. It lifts nothing for loading a helper into the running game.
    write(game.parent_path() / "ReShade.ini", "[ADDON]\n");
    write(game.parent_path() / "EasyAntiCheat_EOS_Setup.exe", "marker");
    EXPECT_FALSE(game3d::injection_refusal(game).empty());
  }

  TEST(Game3DSetupState, PublishedNamesAreTheOnesTheSetupCardReads) {
    // Game3dSetup.vue compares the published state against these exact names.
    const auto name = [](const published state_kind, const state installation_state) {
      game3d::detail::setup_outcome outcome;
      outcome.state = state_kind;
      outcome.installation.state = installation_state;
      return std::string {game3d::detail::published_state_name(outcome)};
    };
    EXPECT_EQ(name(published::ready_to_install, state::missing_addon), "ready_to_install");
    EXPECT_EQ(name(published::declined, state::missing_reshade), "declined");
    EXPECT_EQ(name(published::installing, state::current), "installing");
    EXPECT_EQ(name(published::not_loaded, state::current), "not_loaded");
    // A text game's own states, whatever its installation status holds.
    EXPECT_EQ(name(published::converting, state::unavailable), "converting");
    EXPECT_EQ(name(published::approved, state::unavailable), "approved");
    const std::vector<std::pair<state, std::string>> installation_names {
      {state::missing_reshade, "missing_reshade"},
      {state::missing_addon, "missing_addon"},
      {state::current, "current"},
      {state::update_available, "update_available"},
      {state::update_pending, "update_pending"},
      {state::updated, "updated"},
      {state::installed, "installed"},
      {state::anti_cheat, "anti_cheat"},
      {state::unavailable, "unavailable"},
    };
    for (const auto &[installation_state, expected] : installation_names) {
      EXPECT_EQ(name(published::installation, installation_state), expected);
    }
  }

  TEST(Game3DSetupState, AGameThatTurnsOutToBeOfTheOtherKindIsDealtWithAgain) {
    using game3d::detail::already_applied;
    game3d::detected_game addon;
    addon.executable = L"C:\\Games\\Example\\game.exe";
    addon.process_id = 7u;
    addon.creation_time = 70u;
    auto loaded = addon;
    loaded.addon_loaded = true;
    auto text = addon;
    text.kind = game3d::game_kind_e::text_hook;
    EXPECT_TRUE(already_applied(addon, addon));
    EXPECT_TRUE(already_applied(text, text));
    // The library that marks a text game came after the game's window, or the add-on did.
    EXPECT_FALSE(already_applied(addon, text));
    EXPECT_FALSE(already_applied(text, loaded));
    // Without the add-on, a text game that unloads that library is still one.
    EXPECT_TRUE(already_applied(text, addon));
    // Whether an add-on game loads its add-on is the load check's to follow.
    EXPECT_TRUE(already_applied(addon, loaded));
    // Another start of the game, also under a process id used before.
    auto next = text;
    next.creation_time = 71u;
    EXPECT_FALSE(already_applied(text, next));
  }

  // A program in front as the setup worker looks at it every two seconds, with the list the rule
  // fills and the capture path that follows it.
  struct conversion_replay_t {
    using rule_t = game3d::detail::conversion_rule;
    using time_point = std::chrono::steady_clock::time_point;
    std::optional<game3d::detected_game> program {{.executable = L"D:\\Games\\Example\\game.exe", .process_id = 7u, .creation_time = 70u, .name = "game", .window = 1u}};
    rule_t rule;
    time_point now {100s}, reported;
    bool listed {};
    bool reaches {true};  ///< The program's own 3D reaches the stream once it is shown.
    int conversions {}, ends {};

    rule_t::change_e look(const std::optional<word> said, const bool never = false) {
      if (listed && (said != word::shown || !reaches)) {
        reported = now;
      }
      const auto change = rule.observe(program, {0, 0, 1920, 1080}, said, never, now - reported <= 3s, now);
      const bool before = std::exchange(listed, change == rule_t::change_e::none ? listed : change == rule_t::change_e::convert);
      conversions += listed && !before;
      ends += before && !listed;
      now += 2s;
      return change;
    }

    void play(const std::optional<word> said, const std::chrono::milliseconds length) {
      for (const auto end = now + length; now < end;) {
        look(said);
      }
    }
  };

  TEST(Game3DConversionRule, EachWordWaitsOrEndsTheConversionOrLeavesItAlone) {
    using change = conversion_replay_t::rule_t::change_e;
    const struct {
      std::optional<word> said;
      bool never;
      change at_once, after_the_wait;
    } cases[] {
      {std::nullopt, false, change::none, change::convert},
      {word::no_picture, false, change::none, change::convert},
      {word::no_3d, false, change::none, change::convert},
      {word::too_large, false, change::none, change::convert},
      {word::unsaid, false, change::none, change::none},
      {word::shown, false, change::stop, change::stop},
      {word::off, false, change::stop, change::stop},
      {std::nullopt, true, change::stop, change::stop},
    };
    for (const auto &[said, never, at_once, after_the_wait] : cases) {
      SCOPED_TRACE(said ? static_cast<int>(*said) : -1);
      conversion_replay_t replay;
      for (const auto end = replay.now + 45s; replay.now < end;) {
        ASSERT_EQ(replay.look(said, never), at_once);
      }
      EXPECT_EQ(replay.look(said, never), after_the_wait);
    }
  }

  // The lengths are those of recorded sessions, from the first look at the full-screen program.
  TEST(Game3DConversionRule, WorkingGamesAreLeftAloneAndALongGapIsConvertedOnce) {
    const struct {
      const char *name;
      std::vector<std::pair<word, std::chrono::milliseconds>> parts;
      int conversions;
    } sessions[] {
      {"depth 30 s after the first picture", {{word::no_picture, 10s}, {word::no_3d, 30s}, {word::shown, 600s}}, 0},
      {"the slowest start, its first picture late", {{word::no_picture, 20s}, {word::no_3d, 33300ms}, {word::shown, 600s}}, 0},
      {"the longest gap in play", {{word::shown, 60s}, {word::no_3d, 8700ms}, {word::shown, 60s}}, 0},
      {"a title of ten minutes", {{word::no_3d, 600s}, {word::shown, 60s}}, 1},
      {"a menu during play, and a gap after it", {{word::shown, 60s}, {word::no_3d, 107600ms}, {word::shown, 60s}, {word::no_3d, 10s}, {word::shown, 60s}}, 1},
    };
    for (const auto &[name, parts, conversions] : sessions) {
      SCOPED_TRACE(name);
      conversion_replay_t replay;
      for (const auto &[said, length] : parts) {
        replay.play(said, length);
      }
      EXPECT_EQ(replay.conversions, conversions);
      EXPECT_EQ(replay.ends, conversions);
    }
  }

  TEST(Game3DConversionRule, ItEndsWithTheProgramsOwn3dOnTheStreamAndAtOnceWhenNobodyWantsIt) {
    conversion_replay_t replay;
    replay.play(word::no_3d, 60s);
    ASSERT_TRUE(replay.listed);
    // The add-on shows 3D, but no frame of it arrives: the player keeps the converted picture.
    replay.reaches = false;
    replay.play(word::shown, 300s);
    EXPECT_TRUE(replay.listed);
    replay.reaches = true;
    replay.play(word::shown, 6s);
    EXPECT_FALSE(replay.listed);

    for (const bool never : {false, true}) {
      replay.play(std::nullopt, 60s);
      ASSERT_TRUE(replay.listed);
      replay.look(never ? std::nullopt : std::optional(word::off), never);
      EXPECT_FALSE(replay.listed);
    }
  }

  TEST(Game3DConversionRule, AnotherProgramInFrontOrAPauseOfTheLooksStartsTheWaitAgain) {
    for (int between = 0; between < 4; ++between) {
      SCOPED_TRACE(between);
      conversion_replay_t replay;
      const auto program = replay.program;
      replay.play(std::nullopt, 30s);
      switch (between) {
        case 1:  // One look at no program that could be converted.
          replay.program.reset();
          replay.look(std::nullopt);
          break;
        case 2:
          ++replay.program->process_id;
          replay.look(std::nullopt);
          break;
        case 3:  // Six seconds between two looks.
          replay.now += 4s;
          break;
      }
      replay.program = program;
      replay.play(std::nullopt, 30s);
      EXPECT_EQ(replay.conversions, between == 0 ? 1 : 0);
    }
  }

  TEST(Game3DConversionRule, AppliesToAFullScreenProgramThatIsNoRecognisedTextGame) {
    using game3d::detail::conversion_candidate;
    EXPECT_FALSE(conversion_candidate(std::nullopt));
    // An application its owner chose for conversion is seen like this too.
    game3d::foreground_application application {.game = *conversion_replay_t {}.program, .choosable = true};
    EXPECT_FALSE(conversion_candidate(application));
    application.full_screen = true;
    EXPECT_TRUE(conversion_candidate(application));
    application.game.kind = game3d::game_kind_e::text_hook;
    EXPECT_FALSE(conversion_candidate(application));
  }

  TEST(Game3DConversionRule, TheCardSaysWhyTheHostConvertsAndKeepsItsOwnQuestion) {
    using game3d::detail::own_stereo_text;
    using game3d::detail::tell_conversion;
    for (const std::optional<word> said : {std::optional<word> {}, std::optional(word::no_picture), std::optional(word::no_3d), std::optional(word::too_large)}) {
      EXPECT_NE(own_stereo_text(said).find("so Sunshine 3D converts its picture with Host AI 3D."), std::string::npos);
    }
    for (const auto said : {word::unsaid, word::shown, word::off}) {
      EXPECT_TRUE(own_stereo_text(said).empty());
    }

    const auto program = *conversion_replay_t {}.program;
    game3d::setup_status_t status;
    status.card = {.executable = "D:\\Games\\Example\\game.exe", .state = "anti_cheat", .detail = "Refused.", .identity = "0011"};
    tell_conversion(status, program, "Why.");
    EXPECT_EQ(status.card->state, "anti_cheat");
    EXPECT_EQ(status.card->detail, "Refused. Why.");
    EXPECT_EQ(status.card->identity, "0011");
    // A text game's own card says already that it is converted.
    status.card->state = "converting";
    status.text_protection.emplace();
    tell_conversion(status, program, "Why.");
    EXPECT_EQ(status.card->detail, "Refused. Why.");
    EXPECT_TRUE(status.text_protection);
    // Another program's card gives way, with what it says of that program's text.
    status.card->executable = "D:\\Games\\Other\\other.exe";
    for (auto shown : {status, game3d::setup_status_t {}}) {
      tell_conversion(shown, program, "Why.");
      ASSERT_TRUE(shown.card);
      EXPECT_EQ(shown.card->executable, "D:\\Games\\Example\\game.exe");
      EXPECT_EQ(shown.card->kind, game3d::game_kind_e::text_hook);
      EXPECT_EQ(shown.card->state, "converting");
      EXPECT_EQ(shown.card->detail, "Why.");
      EXPECT_FALSE(shown.card->identity);
      EXPECT_FALSE(shown.text_protection);
    }
  }

  TEST(Game3DWin32Util, Utf8NeverThrowsAndOnlyExactTextNamesThePathAgain) {
    namespace win32 = game3d::win32;
    const fs::path valid {L"C:\\Games\\Caf\u00e9 \u30b2\u30fc\u30e0\\game.exe"};
    const auto exact = win32::exact_utf8(valid);
    ASSERT_TRUE(exact);
    EXPECT_EQ(*exact, win32::utf8(valid));
    EXPECT_EQ(win32::path_from_utf8(*exact), valid);

    // Windows file names may hold an unpaired surrogate, which UTF-8 cannot carry.
    const fs::path unpaired {std::wstring {L"C:\\Games\\a"} + static_cast<wchar_t>(0xD800) + L"b.exe"};
    EXPECT_FALSE(win32::exact_utf8(unpaired));
    std::string shown;
    EXPECT_NO_THROW(shown = win32::utf8(unpaired));
    EXPECT_EQ(shown, "C:\\Games\\a\xEF\xBF\xBD"
                     "b.exe");

    ASSERT_TRUE(win32::exact_utf8(fs::path {}));
    EXPECT_TRUE(win32::exact_utf8(fs::path {})->empty());
    EXPECT_TRUE(win32::utf8(fs::path {}).empty());
  }
}  // namespace
