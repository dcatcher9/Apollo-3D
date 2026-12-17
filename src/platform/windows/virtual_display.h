/**
 * @file src/platform/windows/virtual_display.h
 * @brief Virtual display creation, modes, HDR, desktop refresh rates, and desktop detach.
 */
#pragma once

#include "display_config.h"
#include "virtual_display_retirement.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN 0x00000022
#endif

#include <ddk/d4iface.h>
#include <ddk/d4drvif.h>
#include <sudovda/sudovda.h>

namespace VDISPLAY {
  struct creation_result_t {
    std::wstring display_name;
    std::wstring device_path;
    std::wstring friendly_name;
    std::optional<SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT> identity;
    std::optional<LUID> render_adapter_luid;

    [[nodiscard]] bool added() const {
      return identity.has_value();
    }
  };

  struct display_identity_query_t {
    display_identity_state_e state {display_identity_state_e::indeterminate};
    std::wstring display_name;
    std::wstring device_path;
    std::wstring friendly_name;
  };

  enum class DRIVER_STATUS {
    UNKNOWN              = 1,
    OK                   = 0,
    FAILED               = -1,
    VERSION_INCOMPATIBLE = -2,
    WATCHDOG_FAILED      = -3
  };

  enum class desktop_detach_state_e {
    detached,
    already_inactive,
    skipped_only_active,
    ambiguous_identity,
    topology_query_failed,
    validation_failed,
    apply_failed,
    color_restore_timeout,
    settle_timeout,
  };

  struct desktop_detach_result_t {
    desktop_detach_state_e state {desktop_detach_state_e::topology_query_failed};
    LONG windows_status {ERROR_SUCCESS};
    bool path_confirmed_inactive = false;
    bool shell_settled = false;
    bool active_mode_grace_expired = false;
  };

  struct desktop_detach_context_t;

  /** The Windows calls a desktop detach makes. Tests supply in-memory ones. */
  struct desktop_detach_api_t {
    platf::display_config::query_api_t ccd {};
    platf::display_config::device_info_api_t device_info {};
    decltype(&::SetDisplayConfig) set_display_config = &::SetDisplayConfig;
    decltype(&::Sleep) sleep = &::Sleep;
  };

  LONG getDeviceSettings(const wchar_t* deviceName, DEVMODEW& devMode);
  LONG testDisplaySettings(const wchar_t* deviceName, int width, int height, int refresh_rate);
  // Remote sessions use temporary modes so a live resize cannot persist their primary display.
  // Every call is recorded with platf::note_display_change() before and after the mode set.
  LONG changeDisplaySettings(const wchar_t *deviceName, int width, int height, int refresh_rate, bool persist_settings = true);

  /**
   * One virtual monitor's verified session mode, saved as that device's registry (default) mode.
   * Applications that request an unspecified fullscreen refresh rate resolve it from saved
   * display settings rather than from the temporary mode a session applies.
   */
  struct session_mode_record_t {
    DWORD width = 0;
    DWORD height = 0;
    DWORD refresh_hz = 0;
    DWORD fields = 0;  ///< DEVMODE fields written: resolution and refresh only.
    DWORD flags = 0;  ///< ChangeDisplaySettingsEx flags: save for all users without applying.
  };

  /**
   * Build the record from the mode Windows reports for the virtual display. It never records
   * position, primary state, or color depth, and it names no other display. Returns nullopt for
   * an incomplete mode or the hardware-default refresh values 0 and 1.
   */
  std::optional<session_mode_record_t> sessionModeRecord(const DEVMODEW &active);

  /**
   * Save the record for this device name. CDS_NORESET stores it without a mode set or a topology
   * apply, and it does not use SetDisplayConfig's SDC_SAVE_TO_DATABASE. Windows does not document
   * whether the registry update also records the active topology in its configuration database,
   * so callers save only while the user's own topology is active (before session promotion).
   */
  LONG saveSessionModeRecord(const wchar_t *deviceName, const session_mode_record_t &record);
  std::optional<bool> queryDisplayHDRByName(const wchar_t* displayName);

  // Stable-target variants avoid resolving a recyclable GDI name during restoration.
  std::optional<bool> queryDisplayHDR(const LUID &adapterLuid, uint32_t targetId);
  bool setDisplayHDR(const LUID &adapterId, const uint32_t &targetId, bool enableAdvancedColor);

  void closeVDisplayDevice();
  DRIVER_STATUS openVDisplayDevice();
  bool startPingThread(std::function<void()> failCb);
  /** Whether a CCD monitor device path names a SudoVDA target: its hardware ID, or the legacy
   * driver-name marker, appears in the path in any case.
   */
  bool isSudoVirtualDisplayPath(std::wstring_view devicePath);
  // Windows 11 gives a variable-refresh monitor its lower refresh rates as a desktop ("virtual")
  // rate on top of the monitor's fastest signal: the path keeps the selected rate while the
  // signal description keeps the fast mode. True when an active physical path, as a query
  // without virtual-refresh awareness reports it, is in that state.
  bool displayConfigUsesVirtualRefreshRate(
    const std::vector<DISPLAYCONFIG_PATH_INFO> &paths,
    const std::vector<DISPLAYCONFIG_MODE_INFO> &modes
  );
  // Whether this active physical target runs at such a desktop refresh rate.
  bool targetUsesDesktopRefreshRate(const LUID &adapterId, uint32_t targetId);
  // Asks Windows for a desktop refresh rate on one active target and leaves its signal as it is.
  // On a variable-refresh monitor a rate below the signal's own is then sent with the signal's
  // line timing and a longer vertical blanking.
  LONG setTargetDesktopRefreshRate(const LUID &adapterId, uint32_t targetId, int refreshMillihz);
  // While one of these exists, the host's own display changes read and write the configuration
  // with virtual-refresh awareness and ask Windows again for any desktop refresh rate a display
  // lost on the way. A local shutter session on a desktop rate holds one for its whole life;
  // without one, display changes are made exactly as they always were.
  class desktop_refresh_rate_keeper_t {
  public:
    desktop_refresh_rate_keeper_t();
    ~desktop_refresh_rate_keeper_t();
    desktop_refresh_rate_keeper_t(const desktop_refresh_rate_keeper_t &) = delete;
    desktop_refresh_rate_keeper_t &operator=(const desktop_refresh_rate_keeper_t &) = delete;
  };
  display_identity_query_t queryVirtualDisplayIdentity(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &identity,
    std::wstring_view devicePath
  );
  display_identity_state_e queryVirtualDisplayRetirementState(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &identity,
    std::wstring_view devicePath
  );
  bool isDriverRemovalSafeAfterDesktopDetach(display_identity_state_e activePathState);
  desktop_detach_result_t deactivateVirtualDisplay(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &identity,
    std::wstring_view devicePath,
    std::chrono::milliseconds timeout,
    std::shared_ptr<desktop_detach_context_t> &context,
    const desktop_detach_api_t &api = {}
  );
#ifdef SUNSHINE_TESTS
  enum class desktop_detach_plan_e {
    ready,
    already_inactive,
    skipped_only_active,
    ambiguous_identity,
  };

  enum class color_reconcile_action_e {
    settled,
    wait_for_active_mode,
    set_hdr_user_state,
    set_wcg_user_state,
  };

  struct desktop_detach_evidence_t {
    bool path_confirmed_inactive = false;
    bool shell_settled = false;
  };

  struct retirement_path_candidate_t {
    SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT identity {};
    std::wstring device_path;
    bool target_available = false;
    bool device_info_available = true;
  };

  display_identity_query_t waitForDisplayIdentityForTest(
    const LUID &adapterLuid,
    uint32_t targetId,
    const std::function<display_identity_query_t(const LUID &, uint32_t)> &query,
    const std::function<std::chrono::steady_clock::time_point()> &now,
    const std::function<void(std::chrono::steady_clock::time_point)> &waitUntil
  );
  uint32_t watchdogPingIntervalMsForTest(uint32_t timeoutSeconds);
  bool virtualDisplayIdentityMatchesForTest(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &expectedIdentity,
    std::wstring_view learnedDevicePath,
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &candidateIdentity,
    std::wstring_view candidateDevicePath
  );
  bool rebaseVirtualDisplaySurvivorsForTest(
    const std::vector<DISPLAYCONFIG_PATH_INFO> &paths,
    std::vector<DISPLAYCONFIG_MODE_INFO> &modes
  );
  desktop_detach_plan_e prepareVirtualDisplayDetachPathsForTest(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &identity,
    std::wstring_view learnedDevicePath,
    const std::vector<std::wstring> &candidateDevicePaths,
    std::vector<DISPLAYCONFIG_PATH_INFO> &paths
  );
  display_identity_state_e virtualDisplayRetirementStateForTest(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &identity,
    std::wstring_view learnedDevicePath,
    const std::vector<retirement_path_candidate_t> &candidates
  );
  desktop_detach_evidence_t desktopDetachEvidenceForTest(
    bool latestPathInactive,
    unsigned int consecutiveInactiveObservations,
    std::chrono::milliseconds continuouslyInactiveFor
  );
  color_reconcile_action_e colorReconcileActionForTest(
    bool currentHdrUserEnabled,
    bool expectedHdrUserEnabled,
    bool currentWcgUserEnabled,
    bool expectedWcgUserEnabled,
    bool currentAdvancedColorActive,
    bool expectedAdvancedColorActive,
    DISPLAYCONFIG_ADVANCED_COLOR_MODE currentActiveMode,
    DISPLAYCONFIG_ADVANCED_COLOR_MODE expectedActiveMode
  );
  color_reconcile_action_e colorReconcileActionAfterAcceptedSettersForTest(
    bool currentHdrUserEnabled,
    bool expectedHdrUserEnabled,
    bool currentWcgUserEnabled,
    bool expectedWcgUserEnabled,
    bool hdrSetterAccepted,
    bool wcgSetterAccepted
  );
  unsigned int repeatedColorSetterAttemptCountForTest(
    color_reconcile_action_e action,
    unsigned int repetitions
  );
  bool missingColorSurvivorRetiredForTest(
    bool latestMissing,
    unsigned int consecutiveMissingObservations,
    std::chrono::milliseconds continuouslyMissingFor
  );
  bool retiredColorSurvivorReactivatesForTest();
  bool detachRetryCapturesColorContractForTest(
    bool hasContext,
    bool contextHasCapturedColorContract
  );
  bool activeColorModeObservationSettledForTest(
    bool userStatesMatch,
    bool latestActiveModeMismatch,
    unsigned int consecutiveMismatchObservations,
    std::chrono::milliseconds continuouslyMismatchedFor
  );
  bool rejectedColorSetterRetryAllowedForTest(
    std::chrono::milliseconds elapsedSinceFailure
  );
  bool colorSurvivorContractMergePreservesExistingForTest();
  bool wcgSetterSelectedDuringHdrBackoffForTest();
  bool colorSurvivorTransitionStateResetsForReapplyForTest();
  std::size_t coalescedRetirementCandidateCountForTest(
    const std::vector<retirement_path_candidate_t> &candidates
  );
#endif
  /**
   * Add one virtual display rendered by the explicit adapter LUID, else by the adapter named
   * adapterName, else by the primary display's adapter. An unknown adapter name adds nothing.
   */
  creation_result_t createVirtualDisplay(
    const char *s_client_uid,
    const char *s_client_name,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    const GUID &guid,
    const std::optional<LUID> &adapterLuid = std::nullopt,
    const std::wstring &adapterName = {}
  );
  bool removeVirtualDisplay(const GUID &guid);

  std::vector<std::wstring> matchDisplay(std::wstring sMatch);
}
