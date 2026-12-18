/**
 * @file src/platform/windows/virtual_display_test.h
 * @brief Test-only access to the virtual display planning that production code keeps private.
 */
#pragma once

#ifdef SUNSHINE_TESTS
  #include "virtual_display.h"

namespace VDISPLAY {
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
}  // namespace VDISPLAY
#endif
