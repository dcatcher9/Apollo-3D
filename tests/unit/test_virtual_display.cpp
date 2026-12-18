
#include "src/platform/windows/virtual_display.h"
#include "src/platform/windows/virtual_display_test.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace {
  SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT identity(uint32_t lowPart, LONG highPart, UINT targetId) {
    return {{lowPart, highPart}, targetId};
  }

  DISPLAYCONFIG_PATH_INFO activePath(
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &target,
    UINT sourceId,
    UINT sourceModeIndex,
    UINT targetModeIndex,
    UINT32 extraFlags = 0
  ) {
    DISPLAYCONFIG_PATH_INFO path {};
    path.sourceInfo.adapterId = target.AdapterLuid;
    path.sourceInfo.id = sourceId;
    path.sourceInfo.modeInfoIdx = sourceModeIndex;
    path.targetInfo.adapterId = target.AdapterLuid;
    path.targetInfo.id = target.TargetId;
    path.targetInfo.modeInfoIdx = targetModeIndex;
    path.targetInfo.targetAvailable = TRUE;
    path.flags = DISPLAYCONFIG_PATH_ACTIVE | extraFlags;
    return path;
  }

  DISPLAYCONFIG_MODE_INFO sourceMode(
    const LUID &adapter,
    UINT sourceId,
    LONG x,
    LONG y,
    UINT width = 1920,
    UINT height = 1080
  ) {
    DISPLAYCONFIG_MODE_INFO mode {};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.id = sourceId;
    mode.adapterId = adapter;
    mode.sourceMode.width = width;
    mode.sourceMode.height = height;
    mode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    mode.sourceMode.position = {x, y};
    return mode;
  }

  class VirtualDisplayPublication: public testing::Test {
  protected:
    using clock_t = std::chrono::steady_clock;
    using milliseconds = std::chrono::milliseconds;
    const clock_t::time_point started_at {std::chrono::seconds(42)};
    clock_t::time_point current_time = started_at;
    const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT added = identity(42, 7, 3);
    const VDISPLAY::display_identity_query_t published {
      VDISPLAY::display_identity_state_e::present,
      LR"(\\.\DISPLAY12)",
      LR"(\\?\DISPLAY#SMKD1CE#added)",
      L"Virtual Display",
    };
    std::vector<milliseconds> query_times;
    std::vector<milliseconds> wait_targets;

    VDISPLAY::display_identity_query_t poll(
      const std::function<VDISPLAY::display_identity_query_t()> &query
    ) {
      return VDISPLAY::waitForDisplayIdentityForTest(
        added.AdapterLuid,
        added.TargetId,
        [&](const LUID &adapter, uint32_t target) {
          EXPECT_EQ(adapter.LowPart, added.AdapterLuid.LowPart);
          EXPECT_EQ(adapter.HighPart, added.AdapterLuid.HighPart);
          EXPECT_EQ(target, added.TargetId);
          query_times.push_back(std::chrono::duration_cast<milliseconds>(current_time - started_at));
          return query();
        },
        [&]() {
          return current_time;
        },
        [&](clock_t::time_point deadline) {
          EXPECT_GT(deadline, current_time);
          wait_targets.push_back(std::chrono::duration_cast<milliseconds>(deadline - started_at));
          current_time = deadline;
        }
      );
    }
  };
}

TEST_F(VirtualDisplayPublication, ReturnsImmediatePublicationWithoutWaiting) {
  const auto result = poll([&]() {
    return published;
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::present);
  EXPECT_EQ(result.display_name, published.display_name);
  EXPECT_EQ(result.device_path, published.device_path);
  EXPECT_EQ(result.friendly_name, published.friendly_name);
  EXPECT_EQ(query_times, (std::vector<milliseconds> {milliseconds(0)}));
  EXPECT_TRUE(wait_targets.empty());
}

TEST_F(VirtualDisplayPublication, ObservesPublicationDuringTheFinalWait) {
  const auto result = poll([&]() {
    return current_time - started_at >= milliseconds(1000) ?
             published :
             VDISPLAY::display_identity_query_t {VDISPLAY::display_identity_state_e::absent};
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::present);
  EXPECT_EQ(result.display_name, published.display_name);
  ASSERT_EQ(query_times.size(), 7u);
  EXPECT_EQ(query_times.back(), milliseconds(1260));
}

TEST_F(VirtualDisplayPublication, AcceptsPublicationOnTheDeadline) {
  const auto result = poll([&]() {
    return current_time - started_at >= milliseconds(1260) ?
             published :
             VDISPLAY::display_identity_query_t {VDISPLAY::display_identity_state_e::absent};
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::present);
  EXPECT_EQ(current_time - started_at, milliseconds(1260));
}

TEST_F(VirtualDisplayPublication, TimesOutAfterCheckingTheEntireWaitBudget) {
  const auto result = poll([]() {
    return VDISPLAY::display_identity_query_t {VDISPLAY::display_identity_state_e::absent};
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::absent);
  EXPECT_TRUE(result.display_name.empty());
  EXPECT_EQ(query_times, (std::vector<milliseconds> {
                          milliseconds(0), milliseconds(20), milliseconds(60), milliseconds(140),
                          milliseconds(300), milliseconds(620), milliseconds(1260),
                        }));
  ASSERT_EQ(wait_targets.size(), 6u);
  EXPECT_EQ(wait_targets.back(), milliseconds(1260));
  EXPECT_EQ(current_time - started_at, milliseconds(1260));
}

TEST_F(VirtualDisplayPublication, RetriesTransientIdentityQueryFailures) {
  const auto result = poll([&]() {
    switch (query_times.size()) {
      case 1:
        return VDISPLAY::display_identity_query_t {};
      case 2:
        return VDISPLAY::display_identity_query_t {VDISPLAY::display_identity_state_e::absent};
      case 3:
        return VDISPLAY::display_identity_query_t {};
      default:
        return published;
    }
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::present);
  EXPECT_EQ(result.display_name, published.display_name);
  EXPECT_EQ(result.device_path, published.device_path);
  EXPECT_EQ(query_times.size(), 4u);
  EXPECT_EQ(current_time - started_at, milliseconds(140));
}

TEST_F(VirtualDisplayPublication, QueryTimeConsumesTheWaitBudget) {
  const auto result = poll([&]() {
    current_time += milliseconds(400);
    return VDISPLAY::display_identity_query_t {};
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::indeterminate);
  EXPECT_EQ(query_times, (std::vector<milliseconds> {
                          milliseconds(0), milliseconds(420), milliseconds(860),
                        }));
  EXPECT_EQ(wait_targets, (std::vector<milliseconds> {milliseconds(420), milliseconds(860)}));
  EXPECT_EQ(current_time - started_at, milliseconds(1260));
}

TEST_F(VirtualDisplayPublication, CapsTheFinalWaitToTheRemainingBudget) {
  const auto result = poll([&]() {
    current_time += milliseconds(100);
    return VDISPLAY::display_identity_query_t {};
  });

  EXPECT_EQ(result.state, VDISPLAY::display_identity_state_e::indeterminate);
  EXPECT_EQ(wait_targets, (std::vector<milliseconds> {
                           milliseconds(120), milliseconds(260), milliseconds(440),
                           milliseconds(700), milliseconds(1120), milliseconds(1260),
                         }));
  ASSERT_EQ(query_times.size(), 7u);
  EXPECT_EQ(query_times.back(), milliseconds(1260));
  // The final Windows query may itself take time after the wait deadline.
  EXPECT_EQ(current_time - started_at, milliseconds(1360));
}

TEST(VirtualDisplayIdentity, RejectsAnUnrelatedSudoOutput) {
  const auto retiring = identity(42, 7, 3);
  const auto unrelated = identity(42, 7, 4);

  EXPECT_FALSE(VDISPLAY::virtualDisplayIdentityMatchesForTest(
    retiring,
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
    unrelated,
    LR"(\\?\DISPLAY#SMKD1CE#unrelated)"
  ));
}

TEST(VirtualDisplayWatchdog, KeepsFrequentHeartbeatsWithALongerDriverLease) {
  EXPECT_EQ(VDISPLAY::watchdogPingIntervalMsForTest(1), 333u);
  EXPECT_EQ(VDISPLAY::watchdogPingIntervalMsForTest(3), 1000u);
  EXPECT_EQ(VDISPLAY::watchdogPingIntervalMsForTest(30), 1000u);
}

TEST(VirtualDisplayIdentity, MatchesTheExactUnpublishedDriverIdentity) {
  const auto retiring = identity(42, 7, 3);

  EXPECT_TRUE(VDISPLAY::virtualDisplayIdentityMatchesForTest(
    retiring,
    {},
    retiring,
    LR"(\\?\DISPLAY#SMKD1CE#candidate)"
  ));
}

TEST(VirtualDisplayIdentity, DoesNotFollowAnExactIdReusedByAPhysicalOutput) {
  const auto retiring = identity(42, 7, 3);

  EXPECT_FALSE(VDISPLAY::virtualDisplayIdentityMatchesForTest(
    retiring,
    {},
    retiring,
    LR"(\\?\DISPLAY#TCL03D4#physical)"
  ));
}

TEST(VirtualDisplayIdentity, FollowsTheLearnedPathAcrossTargetRenumbering) {
  const auto retiring = identity(42, 7, 3);
  const auto renumbered = identity(43, 8, 9);
  constexpr std::wstring_view learnedPath = LR"(\\?\DISPLAY#SMKD1CE#retiring)";

  EXPECT_TRUE(VDISPLAY::virtualDisplayIdentityMatchesForTest(
    retiring,
    learnedPath,
    renumbered,
    learnedPath
  ));
}

TEST(VirtualDisplayDetach, ClearsOnlyTheExactVirtualTarget) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  constexpr UINT32 preserved_flag =
    DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE | DISPLAYCONFIG_PATH_BOOST_REFRESH_RATE;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical, 0, 0, 1, preserved_flag),
    activePath(retiring, 1, 2, 3, preserved_flag),
  };
  paths[0].sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
  paths[0].sourceInfo.sourceModeInfoIdx = 0;
  paths[0].targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
  paths[0].targetInfo.targetModeInfoIdx = 1;
  paths[1].sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
  paths[1].sourceInfo.sourceModeInfoIdx = 2;
  paths[1].targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
  paths[1].targetInfo.targetModeInfoIdx = 3;
  const auto original_physical = paths[0];
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[1],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ready
  );
  EXPECT_EQ(std::memcmp(&paths[0], &original_physical, sizeof(original_physical)), 0);
  EXPECT_EQ(paths[1].flags, preserved_flag);
  EXPECT_EQ(paths[1].sourceInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
  EXPECT_EQ(paths[1].sourceInfo.cloneGroupId, DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID);
  EXPECT_EQ(paths[1].sourceInfo.sourceModeInfoIdx, DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID);
  EXPECT_EQ(paths[1].targetInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
  EXPECT_EQ(paths[1].targetInfo.desktopModeInfoIdx, DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID);
  EXPECT_EQ(paths[1].targetInfo.targetModeInfoIdx, DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID);
}

TEST(VirtualDisplayDetach, PreservesAPhysicalCloneSharingTheSourceMode) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical, 5, 0, 10, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
    activePath(retiring, 5, 0, 11, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
  };
  // A clone shares the source adapter/id and source mode. Only the retiring target path may change.
  paths[1].sourceInfo.adapterId = paths[0].sourceInfo.adapterId;
  paths[0].sourceInfo.cloneGroupId = 4;
  paths[0].sourceInfo.sourceModeInfoIdx = 0;
  paths[1].sourceInfo.cloneGroupId = 4;
  paths[1].sourceInfo.sourceModeInfoIdx = 0;
  const auto original_physical = paths[0];
  std::vector<DISPLAYCONFIG_MODE_INFO> modes {
    sourceMode(paths[0].sourceInfo.adapterId, paths[0].sourceInfo.id, 0, 0),
  };
  const auto original_modes = modes;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[1],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ready
  );
  EXPECT_EQ(std::memcmp(&paths[0], &original_physical, sizeof(original_physical)), 0);
  EXPECT_NE(paths[0].flags & DISPLAYCONFIG_PATH_ACTIVE, 0u);
  EXPECT_EQ(paths[0].sourceInfo.cloneGroupId, 4u);
  EXPECT_EQ(paths[0].sourceInfo.sourceModeInfoIdx, 0u);
  EXPECT_EQ(paths[1].flags & DISPLAYCONFIG_PATH_ACTIVE, 0u);
  EXPECT_EQ(paths[1].sourceInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
  EXPECT_EQ(paths[1].targetInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
  EXPECT_TRUE(VDISPLAY::rebaseVirtualDisplaySurvivorsForTest(paths, modes));
  EXPECT_EQ(
    std::memcmp(modes.data(), original_modes.data(), sizeof(modes[0]) * modes.size()),
    0
  );
}

TEST(VirtualDisplayDetach, AcceptsIdenticalCrossAdapterCloneGeometry) {
  const auto physical_a = identity(11, 1, 1);
  const auto physical_b = identity(12, 1, 2);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical_a, 0, 0, 0),
    activePath(physical_b, 1, 0, 0, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
    activePath(retiring, 2, 0, 0, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
  };
  paths[1].sourceInfo.cloneGroupId = 8;
  paths[1].sourceInfo.sourceModeInfoIdx = 1;
  paths[2].sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
  paths[2].sourceInfo.sourceModeInfoIdx = 2;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes {
    sourceMode(physical_a.AdapterLuid, 0, 0, 0),
    sourceMode(physical_b.AdapterLuid, 1, 0, 0),
    sourceMode(retiring.AdapterLuid, 2, 1920, 0),
  };
  const auto original_modes = modes;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#clone-a)",
    LR"(\\?\DISPLAY#TCL03D4#clone-b)",
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  ASSERT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[2],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ready
  );
  EXPECT_TRUE(VDISPLAY::rebaseVirtualDisplaySurvivorsForTest(paths, modes));
  EXPECT_EQ(
    std::memcmp(modes.data(), original_modes.data(), sizeof(modes[0]) * modes.size()),
    0
  );
}

TEST(VirtualDisplayDetach, RefusesToDeactivateTheOnlyDesktopOutput) {
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {activePath(retiring, 0, 0, 1)};
  const auto original = paths;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[0],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::skipped_only_active
  );
  EXPECT_EQ(std::memcmp(paths.data(), original.data(), sizeof(paths[0])), 0);
}

TEST(VirtualDisplayDetach, RefusesAnUnavailableStalePathAsTheOnlySurvivor) {
  const auto stale_physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(stale_physical, 0, 0, 1),
    activePath(retiring, 1, 2, 3),
  };
  paths[0].targetInfo.targetAvailable = FALSE;
  const auto original = paths;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#stale)",
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[1],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::skipped_only_active
  );
  EXPECT_EQ(
    std::memcmp(paths.data(), original.data(), sizeof(paths[0]) * paths.size()),
    0
  );
}

TEST(VirtualDisplayDetach, RejectsAGapLeftByARetiringPrimarySource) {
  const auto physical_left = identity(11, 1, 1);
  const auto physical_right = identity(12, 1, 2);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical_left, 0, 0, 0),
    activePath(physical_right, 1, 0, 0, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
    activePath(retiring, 2, 0, 0, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
  };
  paths[1].sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
  paths[1].sourceInfo.sourceModeInfoIdx = 1;
  paths[2].sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
  paths[2].sourceInfo.sourceModeInfoIdx = 2;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes {
    sourceMode(physical_left.AdapterLuid, 0, -1920, 0),
    sourceMode(physical_right.AdapterLuid, 1, 1920, 0, 2560, 1440),
    sourceMode(retiring.AdapterLuid, 2, 0, 0),
  };
  const auto original_modes = modes;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#left)",
    LR"(\\?\DISPLAY#TCL03D4#right)",
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  ASSERT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[2],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ready
  );
  EXPECT_FALSE(VDISPLAY::rebaseVirtualDisplaySurvivorsForTest(paths, modes));
  EXPECT_EQ(
    std::memcmp(modes.data(), original_modes.data(), sizeof(modes[0]) * modes.size()),
    0
  );
}

TEST(VirtualDisplayDetach, RebasesALegacyIndexedSurvivorAfterPrimaryRemoval) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical, 0, 1, 0),
    activePath(retiring, 1, 0, 0, DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE),
  };
  paths[1].sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
  paths[1].sourceInfo.sourceModeInfoIdx = 0;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes {
    sourceMode(retiring.AdapterLuid, 1, 0, 0),
    sourceMode(physical.AdapterLuid, 0, 1920, 0, 2560, 1440),
  };
  const auto retiring_mode = modes[0];
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
  };

  ASSERT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      device_paths[1],
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ready
  );
  ASSERT_TRUE(VDISPLAY::rebaseVirtualDisplaySurvivorsForTest(paths, modes));
  EXPECT_EQ(modes[1].sourceMode.position.x, 0);
  EXPECT_EQ(modes[1].sourceMode.position.y, 0);
  EXPECT_EQ(modes[1].sourceMode.width, 2560u);
  EXPECT_EQ(modes[1].sourceMode.height, 1440u);
  EXPECT_EQ(std::memcmp(&modes[0], &retiring_mode, sizeof(modes[0])), 0);
}

TEST(VirtualDisplayDetach, TreatsAnInactiveTargetAsIdempotentlyDetached) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {activePath(physical, 0, 0, 1)};
  const auto original = paths;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      LR"(\\?\DISPLAY#SMKD1CE#retiring)",
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::already_inactive
  );
  EXPECT_EQ(std::memcmp(paths.data(), original.data(), sizeof(paths[0])), 0);
}

TEST(VirtualDisplayDetach, RejectsAmbiguousLearnedPathMatchesWithoutMutation) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical, 0, 0, 1),
    activePath(retiring, 1, 2, 3),
  };
  const auto original = paths;
  constexpr std::wstring_view learned_path = LR"(\\?\DISPLAY#SMKD1CE#duplicate)";
  const std::vector<std::wstring> device_paths {
    std::wstring(learned_path),
    std::wstring(learned_path),
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      learned_path,
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ambiguous_identity
  );
  EXPECT_EQ(
    std::memcmp(paths.data(), original.data(), sizeof(paths[0]) * paths.size()),
    0
  );
}

TEST(VirtualDisplayDetach, DoesNotDetachAPhysicalPathWithAReusedDriverIdentity) {
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {activePath(retiring, 0, 0, 1)};
  const auto original = paths;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      {},
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::already_inactive
  );
  EXPECT_EQ(std::memcmp(paths.data(), original.data(), sizeof(paths[0])), 0);
}

TEST(VirtualDisplayDetach, DoesNotMatchTheSameTargetIdOnAnotherAdapter) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  const auto other_adapter = identity(43, 8, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical, 0, 0, 1),
    activePath(other_adapter, 1, 2, 3),
  };
  const auto original = paths;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    LR"(\\?\DISPLAY#SMKD1CE#other-adapter)",
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      {},
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::already_inactive
  );
  EXPECT_EQ(
    std::memcmp(paths.data(), original.data(), sizeof(paths[0]) * paths.size()),
    0
  );
}

TEST(VirtualDisplayDetach, RejectsAnEmptyExactDevicePathAsAmbiguous) {
  const auto physical = identity(11, 1, 1);
  const auto retiring = identity(42, 7, 3);
  std::vector<DISPLAYCONFIG_PATH_INFO> paths {
    activePath(physical, 0, 0, 1),
    activePath(retiring, 1, 2, 3),
  };
  const auto original = paths;
  const std::vector<std::wstring> device_paths {
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    {},
  };

  EXPECT_EQ(
    VDISPLAY::prepareVirtualDisplayDetachPathsForTest(
      retiring,
      {},
      device_paths,
      paths
    ),
    VDISPLAY::desktop_detach_plan_e::ambiguous_identity
  );
  EXPECT_EQ(
    std::memcmp(paths.data(), original.data(), sizeof(paths[0]) * paths.size()),
    0
  );
}

TEST(VirtualDisplayRetirement, KeepsAnAvailableExactVirtualTargetPresent) {
  const auto retiring = identity(42, 7, 3);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    retiring,
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
    true,
    true,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, {}, candidates),
    VDISPLAY::display_identity_state_e::present
  );
}

TEST(VirtualDisplayRetirement, FollowsALearnedPathAfterTargetRenumbering) {
  const auto retiring = identity(42, 7, 3);
  const auto renumbered = identity(43, 8, 9);
  constexpr std::wstring_view learned_path = LR"(\\?\DISPLAY#SMKD1CE#retiring)";
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    renumbered,
    std::wstring(learned_path),
    true,
    true,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, learned_path, candidates),
    VDISPLAY::display_identity_state_e::present
  );
}

TEST(VirtualDisplayRetirement, TreatsAnExactTargetNameFailureAsIndeterminate) {
  const auto retiring = identity(42, 7, 3);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    retiring,
    {},
    true,
    false,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, {}, candidates),
    VDISPLAY::display_identity_state_e::indeterminate
  );
}

TEST(VirtualDisplayRetirement, TreatsAnEmptyAvailableDevicePathAsIndeterminate) {
  const auto retiring = identity(42, 7, 3);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    retiring,
    {},
    true,
    true,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, {}, candidates),
    VDISPLAY::display_identity_state_e::indeterminate
  );
}

TEST(VirtualDisplayRetirement, IgnoresAnUnavailableStaleTarget) {
  const auto retiring = identity(42, 7, 3);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    retiring,
    LR"(\\?\DISPLAY#SMKD1CE#retiring)",
    false,
    true,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, {}, candidates),
    VDISPLAY::display_identity_state_e::absent
  );
}

TEST(VirtualDisplayRetirement, IgnoresAnUnrelatedAvailableTarget) {
  const auto retiring = identity(42, 7, 3);
  const auto unrelated = identity(43, 8, 9);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    unrelated,
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    true,
    true,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, {}, candidates),
    VDISPLAY::display_identity_state_e::absent
  );
}

TEST(VirtualDisplayRetirement, IgnoresAnExactIdentityReusedByAPhysicalTarget) {
  const auto retiring = identity(42, 7, 3);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    retiring,
    LR"(\\?\DISPLAY#TCL03D4#physical)",
    true,
    true,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, {}, candidates),
    VDISPLAY::display_identity_state_e::absent
  );
}

TEST(VirtualDisplayRetirement, ANameFailureBlocksLearnedPathAbsenceProof) {
  const auto retiring = identity(42, 7, 3);
  const auto unrelated = identity(43, 8, 9);
  constexpr std::wstring_view learned_path = LR"(\\?\DISPLAY#SMKD1CE#retiring)";
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {{
    unrelated,
    {},
    true,
    false,
  }};

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, learned_path, candidates),
    VDISPLAY::display_identity_state_e::indeterminate
  );
}

TEST(VirtualDisplayRetirement, ADefiniteLearnedMatchOverridesAnEarlierNameFailure) {
  const auto retiring = identity(42, 7, 3);
  const auto failed = identity(43, 8, 9);
  const auto renumbered = identity(44, 8, 10);
  constexpr std::wstring_view learned_path = LR"(\\?\DISPLAY#SMKD1CE#retiring)";
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {
    {
      failed,
      {},
      true,
      false,
    },
    {
      renumbered,
      std::wstring(learned_path),
      true,
      true,
    },
  };

  EXPECT_EQ(
    VDISPLAY::virtualDisplayRetirementStateForTest(retiring, learned_path, candidates),
    VDISPLAY::display_identity_state_e::present
  );
}

TEST(VirtualDisplayDetach, AReappearingActivePathInvalidatesOlderInactiveEvidence) {
  const auto latest_active = VDISPLAY::desktopDetachEvidenceForTest(
    false,
    3,
    std::chrono::milliseconds(500)
  );
  EXPECT_FALSE(latest_active.path_confirmed_inactive);
  EXPECT_FALSE(latest_active.shell_settled);
}

TEST(VirtualDisplayDetach, AnUnknownLatestObservationCannotAuthorizeRemoval) {
  // Both an active result and a failed/null observation map to latestPathInactive=false.
  // Even arbitrarily old counters from prior absence observations must not survive it.
  const auto latest_unknown = VDISPLAY::desktopDetachEvidenceForTest(
    false,
    std::numeric_limits<unsigned int>::max(),
    std::chrono::hours(24)
  );
  EXPECT_FALSE(latest_unknown.path_confirmed_inactive);
  EXPECT_FALSE(latest_unknown.shell_settled);
}

TEST(VirtualDisplayDetach, RequiresRepeatedAbsenceAndShellSettleTime) {
  const auto too_few_observations = VDISPLAY::desktopDetachEvidenceForTest(
    true,
    2,
    std::chrono::seconds(1)
  );
  EXPECT_FALSE(too_few_observations.path_confirmed_inactive);
  EXPECT_FALSE(too_few_observations.shell_settled);

  const auto not_shell_settled = VDISPLAY::desktopDetachEvidenceForTest(
    true,
    3,
    std::chrono::milliseconds(499)
  );
  EXPECT_TRUE(not_shell_settled.path_confirmed_inactive);
  EXPECT_FALSE(not_shell_settled.shell_settled);

  const auto settled = VDISPLAY::desktopDetachEvidenceForTest(
    true,
    3,
    std::chrono::milliseconds(500)
  );
  EXPECT_TRUE(settled.path_confirmed_inactive);
  EXPECT_TRUE(settled.shell_settled);
}

namespace {
  // An in-memory desktop for deactivateVirtualDisplay: one physical survivor beside the virtual
  // display, which an applied SetDisplayConfig removes from the active topology.
  struct fake_detach_desktop_t {
    SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT survivor = identity(1, 0, 10);
    SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT virtual_display = identity(2, 0, 20);
    UINT survivor_width = 1920;
    bool detached = false;
    bool survivor_hdr = false;
    unsigned int ccd_queries = 0;
    unsigned int target_names = 0;
    unsigned int color_queries = 0;
    unsigned int color_requests = 0;
    unsigned int validations = 0;
    unsigned int applies = 0;
    unsigned int sleeps = 0;
    // Runs at the start of this CCD query, as a change Windows completes just before it.
    unsigned int change_on_query = 0;
    std::function<void()> change;

    static DISPLAYCONFIG_MODE_INFO targetMode(const SUDOVDA::VIRTUAL_DISPLAY_ADD_OUT &target) {
      DISPLAYCONFIG_MODE_INFO mode {};
      mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
      mode.id = target.TargetId;
      mode.adapterId = target.AdapterLuid;
      return mode;
    }

    std::vector<DISPLAYCONFIG_PATH_INFO> paths() const {
      std::vector<DISPLAYCONFIG_PATH_INFO> result {activePath(survivor, 0, 0, 1)};
      if (!detached) {
        result.push_back(activePath(virtual_display, 0, 2, 3));
      }
      return result;
    }

    std::vector<DISPLAYCONFIG_MODE_INFO> modes() const {
      std::vector<DISPLAYCONFIG_MODE_INFO> result {sourceMode(survivor.AdapterLuid, 0, 0, 0, survivor_width), targetMode(survivor)};
      if (!detached) {
        result.push_back(sourceMode(virtual_display.AdapterLuid, 0, static_cast<LONG>(survivor_width), 0));
        result.push_back(targetMode(virtual_display));
      }
      return result;
    }
  } fake_desktop;

  constexpr std::wstring_view survivor_device_path = LR"(\\?\DISPLAY#PHYSICAL#4&survivor)";
  constexpr std::wstring_view virtual_device_path = LR"(\\?\DISPLAY#SMKD1CE#4&virtual)";

  LONG WINAPI fake_detach_buffer_sizes(UINT32, UINT32 *path_count, UINT32 *mode_count) {
    if (++fake_desktop.ccd_queries == fake_desktop.change_on_query && fake_desktop.change) {
      fake_desktop.change();
    }
    *path_count = static_cast<UINT32>(fake_desktop.paths().size());
    *mode_count = static_cast<UINT32>(fake_desktop.modes().size());
    return ERROR_SUCCESS;
  }

  LONG WINAPI fake_detach_query(UINT32, UINT32 *path_count, DISPLAYCONFIG_PATH_INFO *paths, UINT32 *mode_count, DISPLAYCONFIG_MODE_INFO *modes, DISPLAYCONFIG_TOPOLOGY_ID *) {
    const auto current_paths = fake_desktop.paths();
    const auto current_modes = fake_desktop.modes();
    if (*path_count < current_paths.size() || *mode_count < current_modes.size()) {
      return ERROR_INSUFFICIENT_BUFFER;
    }
    std::copy(current_paths.begin(), current_paths.end(), paths);
    std::copy(current_modes.begin(), current_modes.end(), modes);
    *path_count = static_cast<UINT32>(current_paths.size());
    *mode_count = static_cast<UINT32>(current_modes.size());
    return ERROR_SUCCESS;
  }

  LONG WINAPI fake_detach_get_info(DISPLAYCONFIG_DEVICE_INFO_HEADER *header) {
    if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME) {
      ++fake_desktop.target_names;
      const auto path = header->id == fake_desktop.survivor.TargetId ? survivor_device_path : virtual_device_path;
      auto *name = reinterpret_cast<DISPLAYCONFIG_TARGET_DEVICE_NAME *>(header);
      std::copy(path.begin(), path.end(), name->monitorDevicePath);
      return ERROR_SUCCESS;
    }
    if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2) {
      ++fake_desktop.color_queries;
      auto *info = reinterpret_cast<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 *>(header);
      info->highDynamicRangeSupported = 1;
      info->highDynamicRangeUserEnabled = fake_desktop.survivor_hdr;
      info->advancedColorActive = fake_desktop.survivor_hdr;
      info->activeColorMode = fake_desktop.survivor_hdr ? DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR : DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR;
      return ERROR_SUCCESS;
    }
    return ERROR_INVALID_PARAMETER;
  }

  LONG WINAPI fake_detach_set_info(DISPLAYCONFIG_DEVICE_INFO_HEADER *header) {
    ++fake_desktop.color_requests;
    if (header->type == DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE) {
      fake_desktop.survivor_hdr = reinterpret_cast<DISPLAYCONFIG_SET_HDR_STATE *>(header)->enableHdr;
    }
    return ERROR_SUCCESS;
  }

  LONG WINAPI fake_detach_set_config(UINT32, DISPLAYCONFIG_PATH_INFO *, UINT32, DISPLAYCONFIG_MODE_INFO *, UINT32 flags) {
    if (flags & SDC_VALIDATE) {
      ++fake_desktop.validations;
    }
    if (flags & SDC_APPLY) {
      ++fake_desktop.applies;
      fake_desktop.detached = true;
    }
    return ERROR_SUCCESS;
  }

  void WINAPI fake_detach_sleep(DWORD milliseconds) {
    ++fake_desktop.sleeps;
    Sleep(milliseconds);
  }

  VDISPLAY::desktop_detach_result_t detach_fake_desktop(std::chrono::milliseconds timeout) {
    std::shared_ptr<VDISPLAY::desktop_detach_context_t> context;
    return VDISPLAY::deactivateVirtualDisplay(
      fake_desktop.virtual_display,
      virtual_device_path,
      timeout,
      context,
      {
        {fake_detach_buffer_sizes, fake_detach_query, fake_detach_sleep},
        {fake_detach_get_info, fake_detach_set_info},
        fake_detach_set_config,
        fake_detach_sleep,
      }
    );
  }
}  // namespace

TEST(VirtualDisplayDetach, ValidatesOnceAndQueriesTheTopologyOncePerSettleObservation) {
  fake_desktop = {};
  const auto result = detach_fake_desktop(std::chrono::seconds(5));
  EXPECT_EQ(result.state, VDISPLAY::desktop_detach_state_e::detached);
  EXPECT_TRUE(result.shell_settled);
  EXPECT_EQ(fake_desktop.validations, 1u);
  EXPECT_EQ(fake_desktop.applies, 1u);
  const auto observations = fake_desktop.sleeps + 1;
  EXPECT_GE(observations, 3u);
  // The snapshot and its re-check just before the apply, then one query per observation.
  EXPECT_EQ(fake_desktop.ccd_queries, 2u + observations);
  // Each query before the apply names both active targets; after it only the survivor is active.
  EXPECT_EQ(fake_desktop.target_names, 2u * 2u + observations);
  // Both snapshots capture the survivor's color, then each observation checks it once.
  EXPECT_EQ(fake_desktop.color_queries, 2u + observations);
  EXPECT_EQ(fake_desktop.color_requests, 0u);
}

TEST(VirtualDisplayDetach, ValidatesAgainWhenTheTopologyChangesBeforeTheApply) {
  fake_desktop = {};
  fake_desktop.change_on_query = 2;
  fake_desktop.change = [] {
    fake_desktop.survivor_width = 2560;
  };
  detach_fake_desktop(std::chrono::milliseconds::zero());
  EXPECT_EQ(fake_desktop.validations, 2u);
  EXPECT_EQ(fake_desktop.applies, 1u);
}

TEST(VirtualDisplayDetach, KeepsAnHdrChangeThatCompletedDuringValidation) {
  fake_desktop = {};
  fake_desktop.change_on_query = 2;
  fake_desktop.change = [] {
    fake_desktop.survivor_hdr = true;
  };
  detach_fake_desktop(std::chrono::milliseconds::zero());
  // The configuration is unchanged, so the first validation stands, and the survivor's newer HDR
  // state is the one the detach restores: it never asks Windows to turn HDR back off.
  EXPECT_EQ(fake_desktop.validations, 1u);
  EXPECT_EQ(fake_desktop.applies, 1u);
  EXPECT_EQ(fake_desktop.color_requests, 0u);
  EXPECT_TRUE(fake_desktop.survivor_hdr);
}

TEST(VirtualDisplayColorRestore, DoesNotReassertMatchingUserStateForActiveModeLag) {
  EXPECT_EQ(
    VDISPLAY::colorReconcileActionForTest(
      true,
      true,
      false,
      false,
      false,
      true,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR
    ),
    VDISPLAY::color_reconcile_action_e::wait_for_active_mode
  );

  EXPECT_EQ(
    VDISPLAY::colorReconcileActionForTest(
      true,
      true,
      false,
      false,
      true,
      true,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR
    ),
    VDISPLAY::color_reconcile_action_e::wait_for_active_mode
  );
}

TEST(VirtualDisplayColorRestore, ActiveModeOnlyLagStopsBlockingAfterBoundedEvidence) {
  EXPECT_FALSE(VDISPLAY::activeColorModeObservationSettledForTest(
    false,
    true,
    3,
    std::chrono::milliseconds(500)
  ));
  EXPECT_FALSE(VDISPLAY::activeColorModeObservationSettledForTest(
    true,
    false,
    3,
    std::chrono::milliseconds(500)
  ));
  EXPECT_FALSE(VDISPLAY::activeColorModeObservationSettledForTest(
    true,
    true,
    2,
    std::chrono::seconds(1)
  ));
  EXPECT_FALSE(VDISPLAY::activeColorModeObservationSettledForTest(
    true,
    true,
    3,
    std::chrono::milliseconds(499)
  ));
  EXPECT_TRUE(VDISPLAY::activeColorModeObservationSettledForTest(
    true,
    true,
    3,
    std::chrono::milliseconds(500)
  ));
}

TEST(VirtualDisplayColorRestore, SelectsOnlyMismatchedUserStateSetters) {
  EXPECT_EQ(
    VDISPLAY::colorReconcileActionForTest(
      false,
      true,
      false,
      false,
      false,
      false,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR
    ),
    VDISPLAY::color_reconcile_action_e::set_hdr_user_state
  );
  EXPECT_EQ(
    VDISPLAY::colorReconcileActionForTest(
      true,
      true,
      false,
      true,
      false,
      false,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR,
      DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR
    ),
    VDISPLAY::color_reconcile_action_e::set_wcg_user_state
  );
}

TEST(VirtualDisplayColorRestore, TriesTheOtherUserBitAfterOneSetterWasAccepted) {
  EXPECT_EQ(
    VDISPLAY::colorReconcileActionAfterAcceptedSettersForTest(
      false,
      true,
      false,
      true,
      true,
      false
    ),
    VDISPLAY::color_reconcile_action_e::set_wcg_user_state
  );
  EXPECT_EQ(
    VDISPLAY::colorReconcileActionAfterAcceptedSettersForTest(
      false,
      true,
      false,
      true,
      true,
      true
    ),
    VDISPLAY::color_reconcile_action_e::wait_for_active_mode
  );
}

TEST(VirtualDisplayColorRestore, AcceptedSetterIsNeverRepeatedDuringOneDetach) {
  EXPECT_EQ(
    VDISPLAY::repeatedColorSetterAttemptCountForTest(
      VDISPLAY::color_reconcile_action_e::set_hdr_user_state,
      20
    ),
    1u
  );
  EXPECT_EQ(
    VDISPLAY::repeatedColorSetterAttemptCountForTest(
      VDISPLAY::color_reconcile_action_e::set_wcg_user_state,
      20
    ),
    1u
  );
  EXPECT_EQ(
    VDISPLAY::repeatedColorSetterAttemptCountForTest(
      VDISPLAY::color_reconcile_action_e::wait_for_active_mode,
      20
    ),
    0u
  );
  EXPECT_EQ(
    VDISPLAY::repeatedColorSetterAttemptCountForTest(
      VDISPLAY::color_reconcile_action_e::settled,
      20
    ),
    0u
  );
}

TEST(VirtualDisplayColorRestore, NoSetterIsConsumedWithoutAPollIteration) {
  EXPECT_EQ(
    VDISPLAY::repeatedColorSetterAttemptCountForTest(
      VDISPLAY::color_reconcile_action_e::set_hdr_user_state,
      0
    ),
    0u
  );
  EXPECT_EQ(
    VDISPLAY::repeatedColorSetterAttemptCountForTest(
      VDISPLAY::color_reconcile_action_e::set_wcg_user_state,
      0
    ),
    0u
  );
}

TEST(VirtualDisplayColorRestore, RejectedSetterRetriesUseAOneSecondBackoff) {
  EXPECT_FALSE(VDISPLAY::rejectedColorSetterRetryAllowedForTest(
    std::chrono::milliseconds(0)
  ));
  EXPECT_FALSE(VDISPLAY::rejectedColorSetterRetryAllowedForTest(
    std::chrono::milliseconds(999)
  ));
  EXPECT_TRUE(VDISPLAY::rejectedColorSetterRetryAllowedForTest(
    std::chrono::milliseconds(1000)
  ));
  EXPECT_TRUE(VDISPLAY::rejectedColorSetterRetryAllowedForTest(
    std::chrono::seconds(10)
  ));
}

TEST(VirtualDisplayColorRestore, BackedOffHdrSetterDoesNotBlockIndependentWcgRestore) {
  EXPECT_TRUE(VDISPLAY::wcgSetterSelectedDuringHdrBackoffForTest());
}

TEST(VirtualDisplayColorRestore, RetiresOnlyAStablyMissingSurvivorAndRearmsOnReturn) {
  EXPECT_FALSE(VDISPLAY::missingColorSurvivorRetiredForTest(
    false,
    30,
    std::chrono::seconds(5)
  ));
  EXPECT_FALSE(VDISPLAY::missingColorSurvivorRetiredForTest(
    true,
    2,
    std::chrono::seconds(1)
  ));
  EXPECT_FALSE(VDISPLAY::missingColorSurvivorRetiredForTest(
    true,
    3,
    std::chrono::milliseconds(499)
  ));
  EXPECT_TRUE(VDISPLAY::missingColorSurvivorRetiredForTest(
    true,
    3,
    std::chrono::milliseconds(500)
  ));
  EXPECT_TRUE(VDISPLAY::retiredColorSurvivorReactivatesForTest());
}

TEST(VirtualDisplayColorRestore, RetryCapturesOnlyWhenADetachNeedsAnUncapturedContract) {
  EXPECT_TRUE(VDISPLAY::detachRetryCapturesColorContractForTest(false, false));
  EXPECT_TRUE(VDISPLAY::detachRetryCapturesColorContractForTest(false, true));
  EXPECT_TRUE(VDISPLAY::detachRetryCapturesColorContractForTest(true, false));
  EXPECT_FALSE(VDISPLAY::detachRetryCapturesColorContractForTest(true, true));
}

TEST(VirtualDisplayColorRestore, RetryAddsNewSurvivorsWithoutOverwritingOriginalContracts) {
  EXPECT_TRUE(VDISPLAY::colorSurvivorContractMergePreservesExistingForTest());
}

TEST(VirtualDisplayColorRestore, NewDetachApplyResetsPerTransitionObservationState) {
  EXPECT_TRUE(VDISPLAY::colorSurvivorTransitionStateResetsForReapplyForTest());
}

TEST(VirtualDisplayRetirement, CoalescesDuplicateAllPathTargetsBeforeIdentityQueries) {
  const auto duplicate = identity(42, 7, 3);
  const auto unrelated = identity(43, 8, 9);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {
    {duplicate, {}, true, true},
    {duplicate, {}, false, true},
    {unrelated, {}, true, true},
  };

  EXPECT_EQ(
    VDISPLAY::coalescedRetirementCandidateCountForTest(candidates),
    2u
  );
}

TEST(VirtualDisplayRetirement, CoalescingKeepsTheAdapterAsPartOfTheTargetIdentity) {
  const auto first_adapter = identity(42, 7, 3);
  const auto second_adapter = identity(43, 8, 3);
  const std::vector<VDISPLAY::retirement_path_candidate_t> candidates {
    {first_adapter, {}, true, true},
    {second_adapter, {}, true, true},
  };

  EXPECT_EQ(
    VDISPLAY::coalescedRetirementCandidateCountForTest(candidates),
    2u
  );
}

TEST(VirtualDisplayRetirement, DriverRemovalRequiresAuthoritativeActivePathAbsence) {
  EXPECT_TRUE(VDISPLAY::isDriverRemovalSafeAfterDesktopDetach(VDISPLAY::display_identity_state_e::absent));
  EXPECT_FALSE(VDISPLAY::isDriverRemovalSafeAfterDesktopDetach(VDISPLAY::display_identity_state_e::present));
  EXPECT_FALSE(VDISPLAY::isDriverRemovalSafeAfterDesktopDetach(VDISPLAY::display_identity_state_e::indeterminate));
}

TEST(VirtualDisplaySessionMode, SavesOnlyResolutionAndRefreshWithoutApplyingAnything) {
  DEVMODEW active {};
  active.dmPelsWidth = 3840;
  active.dmPelsHeight = 2160;
  active.dmDisplayFrequency = 90;
  // Fields Windows reports for a primary display must not become part of the saved record.
  active.dmPosition = {0, 0};
  active.dmBitsPerPel = 32;
  active.dmFields = DM_POSITION | DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;

  const auto record = VDISPLAY::sessionModeRecord(active);
  ASSERT_TRUE(record);
  EXPECT_EQ(record->width, 3840u);
  EXPECT_EQ(record->height, 2160u);
  EXPECT_EQ(record->refresh_hz, 90u);
  EXPECT_EQ(record->fields, static_cast<DWORD>(DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY));
  EXPECT_EQ(record->fields & (DM_POSITION | DM_BITSPERPEL | DM_DISPLAYFLAGS), 0u);
  // Saved for all users, never applied, and never promoted to primary.
  EXPECT_EQ(record->flags, static_cast<DWORD>(CDS_UPDATEREGISTRY | CDS_GLOBAL | CDS_NORESET));
  EXPECT_EQ(record->flags & (CDS_SET_PRIMARY | CDS_RESET | CDS_FULLSCREEN), 0u);
}

TEST(VirtualDisplaySessionMode, RejectsIncompleteOrHardwareDefaultModes) {
  DEVMODEW active {};
  active.dmPelsWidth = 3840;
  active.dmPelsHeight = 2160;
  for (const DWORD hardware_default : {0u, 1u}) {
    active.dmDisplayFrequency = hardware_default;
    EXPECT_FALSE(VDISPLAY::sessionModeRecord(active));
  }
  active.dmDisplayFrequency = 60;
  active.dmPelsWidth = 0;
  EXPECT_FALSE(VDISPLAY::sessionModeRecord(active));
  active.dmPelsWidth = 3840;
  active.dmPelsHeight = 0;
  EXPECT_FALSE(VDISPLAY::sessionModeRecord(active));
}

namespace {
  // One active path with its signal description, as a query without virtual-refresh awareness
  // returns it.
  struct signal_fixture_t {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  };

  signal_fixture_t signalFixture(UINT32 desktopMillihz, UINT64 pixelRate, UINT32 totalWidth, UINT32 totalHeight) {
    signal_fixture_t fixture;
    DISPLAYCONFIG_PATH_INFO path {};
    path.flags = DISPLAYCONFIG_PATH_ACTIVE;
    path.targetInfo.modeInfoIdx = 0;
    path.targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
    path.targetInfo.refreshRate = {desktopMillihz, 1000};
    DISPLAYCONFIG_MODE_INFO mode {};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    auto &signal = mode.targetMode.targetVideoSignalInfo;
    signal.pixelRate = pixelRate;
    signal.totalSize = {totalWidth, totalHeight};
    signal.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    fixture.paths.push_back(path);
    fixture.modes.push_back(mode);
    return fixture;
  }
}  // namespace

TEST(VirtualRefreshRate, RecognisesADesktopRateBelowTheSignalRate) {
  // Measured on a 5120x2160 165 Hz monitor with 120 Hz selected in Windows: the path runs at
  // 120 Hz while the signal description still gives 2037.58 MHz over 5280x2338 lines.
  const auto selected = signalFixture(120000, 2037580000ull, 5280, 2338);
  EXPECT_TRUE(VDISPLAY::displayConfigUsesVirtualRefreshRate(selected.paths, selected.modes));
  // The same monitor at its own 165.058 Hz.
  const auto native = signalFixture(165058, 2037580000ull, 5280, 2338);
  EXPECT_FALSE(VDISPLAY::displayConfigUsesVirtualRefreshRate(native.paths, native.modes));
  // A real 120 Hz signal with long vertical blanking is not a desktop rate either.
  const auto longBlanking = signalFixture(119995, 2037580000ull, 5280, 3216);
  EXPECT_FALSE(VDISPLAY::displayConfigUsesVirtualRefreshRate(longBlanking.paths, longBlanking.modes));
}

TEST(VirtualRefreshRate, IgnoresPathsThatCannotShowOne) {
  auto fixture = signalFixture(120000, 2037580000ull, 5280, 2338);
  // An indirect display's signal description is its driver's own.
  fixture.paths[0].targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED;
  EXPECT_FALSE(VDISPLAY::displayConfigUsesVirtualRefreshRate(fixture.paths, fixture.modes));
  fixture.paths[0].targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
  fixture.paths[0].flags = 0;
  EXPECT_FALSE(VDISPLAY::displayConfigUsesVirtualRefreshRate(fixture.paths, fixture.modes));
  fixture.paths[0].flags = DISPLAYCONFIG_PATH_ACTIVE;
  fixture.paths[0].targetInfo.modeInfoIdx = 7;
  EXPECT_FALSE(VDISPLAY::displayConfigUsesVirtualRefreshRate(fixture.paths, fixture.modes));
  fixture.paths[0].targetInfo.modeInfoIdx = 0;
  fixture.modes[0].targetMode.targetVideoSignalInfo.totalSize = {0, 0};
  EXPECT_FALSE(VDISPLAY::displayConfigUsesVirtualRefreshRate(fixture.paths, fixture.modes));
  // Windows marks a path it boosts between a desktop rate and the signal rate.
  fixture.paths[0].flags = DISPLAYCONFIG_PATH_ACTIVE | DISPLAYCONFIG_PATH_BOOST_REFRESH_RATE;
  EXPECT_TRUE(VDISPLAY::displayConfigUsesVirtualRefreshRate(fixture.paths, fixture.modes));
}
