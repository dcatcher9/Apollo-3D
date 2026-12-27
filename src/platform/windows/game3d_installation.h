// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace platf::game3d {
  // DLL names that a game loads from its own folder. A fresh setup adds ReShade as dxgi.dll.
  // Beside a graphics DLL it is refused: another injector owns the game's picture. The other
  // names belong to mod and script loaders, which stay as they are. The two lists are the same in
  // tools/reshade/install-runtime.ps1.
  inline constexpr std::array<std::wstring_view, 8> graphics_proxy_names {L"dxgi.dll", L"d3d9.dll", L"d3d10.dll", L"d3d10_1.dll", L"d3d11.dll", L"d3d12.dll", L"opengl32.dll", L"d3d8.dll"};
  inline constexpr std::array<std::wstring_view, 4> loader_names {L"dinput8.dll", L"version.dll", L"winmm.dll", L"dsound.dll"};

  // The ReShade a fresh setup installs and the add-on is tested with, and the oldest one that
  // loads the add-on. Major, minor and patch.
  using reshade_version_t = std::array<std::uint16_t, 3>;
  inline constexpr reshade_version_t supported_reshade {6, 9, 1};
  inline constexpr reshade_version_t oldest_reshade {6, 8, 0};

  enum class installation_state_e {
    missing_reshade,
    missing_addon,
    current,
    update_available,
    update_pending,
    updated,
    installed,
    anti_cheat,
    unavailable,
  };

  struct installation_status {
    installation_state_e state {installation_state_e::unavailable};
    std::filesystem::path executable;
    std::filesystem::path addon;
    std::string detail;
    bool reshade_present {};
    bool addon_present {};
    // missing_reshade only: the loader DLLs in the folder ("version.dll, winmm.dll").
    std::string other_loaders;
    // The installed ReShade ("6.8.0"), the newest of several; empty where its file names no version.
    std::string reshade_version;
    bool reshade_outdated {};  ///< Older than supported_reshade. It loads the add-on all the same.
  };

  // Always resolves beside the host executable, independent of its working directory.
  std::filesystem::path bundled_addon_directory();

  // Host shutdown only. Cancels a running installer and prevents further work.
  void cancel_installation_work();

  // Opaque identity of one executable file: volume, file ID, size and last write time. A
  // confirmation applies only while the file it confirmed is unchanged. Empty on failure.
  [[nodiscard]] std::string file_identity(const std::filesystem::path &path);

  // Disk evidence only: the proxy's ReShade product identity plus ReShade.ini do
  // not prove that the full-add-on runtime loaded into the running game.
  // Without ReShade, kernel anti-cheat markers in the executable's folder or its parents up to
  // the library (EasyAntiCheat, BattlEye, EA AntiCheat, ...) return anti_cheat, and a folder that
  // cannot be checked returns unavailable, so Sunshine never creates a proxy DLL there. A folder
  // where ReShade is already installed is the user's own setup: its add-on is not refused, unless
  // that ReShade is older than oldest_reshade and could not load it (unavailable).
  // A folder that holds ReShade.ini or a graphics proxy DLL without being a recognized ReShade
  // installation (another injector, or a partial ReShade) also returns unavailable: the runtime
  // installer never replaces those files, so a fresh setup is not offered there. A mod or script
  // loader under another name does not stand in the way; it is named in other_loaders. The
  // anti-cheat search is find_anti_cheat (game3d_anti_cheat.h), which also refuses text games.
  installation_status inspect_installation(
    const std::filesystem::path &game_executable,
    const std::filesystem::path &bundle_directory = bundled_addon_directory()
  );

  // Replaces only an already installed add-on, never ReShade, presets or preferences.
  // Defers while the game is running, process state cannot be verified, or files are locked.
  // A successful atomic replacement retains the old DLL at SunshineSBS.addon64.previous.
  installation_status update_existing_addon(
    const std::filesystem::path &game_executable,
    const std::filesystem::path &bundle_directory = bundled_addon_directory()
  );

  // Installs only a missing Sunshine add-on through the bundled installer. An
  // already running game keeps its current modules until its next launch.
  // ReShade's runtime/configuration must already exist; existing DLLs are never
  // replaced through this path.
  installation_status install_addon_for_next_launch(
    const std::filesystem::path &game_executable,
    const std::filesystem::path &bundle_directory = bundled_addon_directory()
  );

  // Runs the pinned, bundled ReShade runtime installer. It refuses foreign proxy
  // DLLs and prepares a fresh runtime for the game's next launch.
  installation_status install_reshade_for_next_launch(
    const std::filesystem::path &game_executable,
    const std::filesystem::path &bundle_directory = bundled_addon_directory()
  );

  // Confirmed fresh setup: the ReShade runtime, then the Sunshine add-on. A folder that still
  // holds a Sunshine add-on without ReShade is refused before anything is written. When the
  // add-on step fails, also when its timeout or host shutdown stops it, the files this call
  // created are removed again unless changed since: dxgi.dll and ReShade.ini as the runtime step
  // wrote them, and the add-on, its license, a new preset and a new log, which only the add-on
  // step writes. The step's backup folder goes too, and the folder is fresh for a retry. A
  // changed file is kept, together with the backups, and named in the result.
  installation_status install_reshade_and_addon_for_next_launch(
    const std::filesystem::path &game_executable,
    const std::filesystem::path &bundle_directory = bundled_addon_directory()
  );
}  // namespace platf::game3d
