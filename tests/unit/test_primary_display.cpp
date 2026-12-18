/**
 * @file tests/unit/test_primary_display.cpp
 * @brief Primary-display transactions against an in-memory CCD and journal adapter.
 */
#include "test_primary_display_support.h"

namespace {
  void expect_layout(const snapshot_t &snapshot, const layout_t &expected) {
    const auto observed = inspect(snapshot);
    ASSERT_TRUE(observed);
    ASSERT_EQ(observed->size(), expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
      EXPECT_EQ(observed->at(i).device_path, expected[i].device_path);
      EXPECT_EQ(observed->at(i).x, expected[i].x);
      EXPECT_EQ(observed->at(i).y, expected[i].y);
    }
  }
}  // namespace

TEST(PrimaryDisplayExclusiveState, FailedPromotionRemainsPendingUntilExplicitRestore) {
  exclusive_session_state_t state;
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::recover);
  const auto idle_generation = state.generation();

  state.prepared();
  EXPECT_TRUE(state.expected());
  EXPECT_GT(state.generation(), idle_generation);
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::defer);

  ASSERT_TRUE(state.can_use_identity(L"virtual"));
  state.bound(L"virtual");
  ASSERT_TRUE(state.pending_identity());
  EXPECT_EQ(*state.pending_identity(), L"virtual");
  state.bound(L"other");
  EXPECT_EQ(*state.pending_identity(), L"virtual");
  const auto pending_generation = state.generation();

  // begin_promotion() reserves ownership before platform I/O. A failed attempt deliberately has
  // no completion transition, so display notifications cannot interpret its journal as inactive.
  EXPECT_TRUE(state.begin_promotion(L"virtual"));
  EXPECT_EQ(state.generation(), pending_generation);
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::defer);
  EXPECT_FALSE(state.begin_promotion(L"other"));
  EXPECT_EQ(state.restore_action(L"other"), exclusive_restore_action_e::reject);
  EXPECT_EQ(state.generation(), pending_generation);

  ASSERT_TRUE(state.promotion_succeeded(L"virtual"));
  ASSERT_TRUE(state.active_identity());
  EXPECT_FALSE(state.pending_identity());
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::reconcile);
  EXPECT_GT(state.generation(), pending_generation);

  EXPECT_EQ(state.restore_action(L"virtual"), exclusive_restore_action_e::disarm_before);
  const auto active_generation = state.generation();
  state.disarm();
  EXPECT_FALSE(state.expected());
  EXPECT_FALSE(state.active_identity());
  EXPECT_GT(state.generation(), active_generation);
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::recover);
}

TEST(PrimaryDisplayExclusiveState, UnboundSessionDisarmsOnlyAfterAcceptedRestore) {
  exclusive_session_state_t state;
  state.prepared();
  const auto prepared_generation = state.generation();

  EXPECT_EQ(state.restore_action(L"virtual"), exclusive_restore_action_e::disarm_after_success);
  EXPECT_TRUE(state.expected());
  EXPECT_EQ(state.generation(), prepared_generation);

  const auto action = state.restore_action(L"virtual");
  state.restore_finished(action, false);
  EXPECT_TRUE(state.expected());
  EXPECT_EQ(state.generation(), prepared_generation);

  state.restore_finished(action, true);
  EXPECT_FALSE(state.expected());
  EXPECT_GT(state.generation(), prepared_generation);
}

TEST(PrimaryDisplayExclusiveState, FailedPostApplyReadbackCannotTriggerInactiveRecoveryBetweenRetries) {
  fake_io_t fake;
  manager_t manager(fake.io());
  exclusive_session_state_t state;

  ASSERT_TRUE(manager.prepare(true));
  state.prepared();
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  state.bound(L"virtual");
  ASSERT_TRUE(state.begin_promotion(L"virtual"));

  // prepare and bind consume queries 1-2; promotion queries the baseline and latest state at 3-4,
  // applies the exclusive topology, then receives a transient failure for readback 5.
  fake.failed_queries.insert(5);
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(fake.current.paths.size(), 1u);
  EXPECT_EQ(fake.current.device_paths.front(), L"virtual");
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::defer);

  int inactive_recoveries = 0;
  if (state.reconcile_action() == exclusive_reconcile_action_e::recover) {
    ++inactive_recoveries;
    manager.recover_inactive_exclusive();
  }
  EXPECT_EQ(inactive_recoveries, 0);
  EXPECT_EQ(fake.current.paths.size(), 1u);

  EXPECT_TRUE(state.begin_promotion(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(state.promotion_succeeded(L"virtual"));
  EXPECT_EQ(state.reconcile_action(), exclusive_reconcile_action_e::reconcile);
}

TEST(PrimaryDisplay, PromotionTranslatesAllPositionsAndJournalsBeforeApply) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"VIRTUAL"));
  expect_layout(fake.current, {{L"physical-left", -3840, 320}, {L"physical-primary", -1920, 200}, {L"virtual", 0, 0}});
  ASSERT_TRUE(fake.journal);
  EXPECT_EQ(fake.journal->original_primary, L"physical-primary");
  EXPECT_EQ(fake.events, (std::vector<std::string> {"load", "query", "save", "query", "apply", "query"}));
  EXPECT_EQ(fake.current.modes[0].sourceMode.width, 1920u);
  EXPECT_EQ(fake.current.paths[0].targetInfo.refreshRate.Numerator, 60000u);
}

TEST(PrimaryDisplay, RestorePreservesCurrentResolutionAndRefresh) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.current.modes[4].sourceMode.width = 3840;
  fake.current.paths[2].targetInfo.refreshRate = {90, 1};
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_layout(fake.current, baseline);
  EXPECT_EQ(fake.current.modes[4].sourceMode.width, 3840u);
  EXPECT_EQ(fake.current.paths[2].targetInfo.refreshRate.Numerator, 90u);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, RecoveryUsesStablePathsAfterSourceAndTargetRenumbering) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  // Rebuilding in another path order also changes every path's source/target IDs and
  // mode indices, as a driver restart can do. Persisted device paths remain the key.
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"physical-primary", -1920, 200}, {L"physical-left", -3840, 320}});
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore());
  expect_layout(fake.current, {{L"virtual", 1920, -200}, {L"physical-primary", 0, 0}, {L"physical-left", -1920, 120}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, RepeatedPromotionKeepsFirstBaselineAcrossResize) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  const auto first_record = serialize(*fake.journal);
  fake.current.modes[4].sourceMode.width = 3840;
  fake.events.clear();
  ASSERT_TRUE(manager.promote(L"virtual"));
  EXPECT_EQ(serialize(*fake.journal), first_record);
  EXPECT_EQ(fake.events, (std::vector<std::string> {"load", "query"}));
}

TEST(PrimaryDisplay, FailedJournalWriteNeverAppliesDisplayChange) {
  fake_io_t fake;
  fake.save_ok = false;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  expect_layout(fake.current, baseline);
}

TEST(PrimaryDisplay, RaceAfterSavingJournalDoesNotOverwriteUserLayout) {
  fake_io_t fake;
  fake.mutate_on_query = 2;
  fake.mutation = [](snapshot_t &snapshot) {
    snapshot.modes[0].sourceMode.position.y += 50;
  };
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual"));
  EXPECT_TRUE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplay, AcceptedButUnappliedChangeFailsReadback) {
  fake_io_t fake;
  fake.ignore_apply = true;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual"));
  ASSERT_TRUE(fake.journal);
  EXPECT_TRUE(manager.restore());
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, FailedApiWithPartialChangeCanBeRecoveredByNewManager) {
  fake_io_t fake;
  fake.apply_ok = false;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual"));
  ASSERT_TRUE(fake.journal);
  fake.apply_ok = true;
  manager_t restarted(fake.io());
  EXPECT_TRUE(restarted.restore());
  expect_layout(fake.current, baseline);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, FailedRestoreReadbackKeepsRecoveryRecord) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.ignore_apply = true;
  EXPECT_FALSE(manager.restore());
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplay, RestoredStateCanRetryJournalCleanupWithoutAnotherMutation) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.clear_ok = false;
  EXPECT_FALSE(manager.restore());
  expect_layout(fake.current, baseline);
  ASSERT_TRUE(fake.journal);
  fake.clear_ok = true;
  fake.events.clear();
  EXPECT_TRUE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplay, RestoreRefusesDifferentSessionIdentity) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.events.clear();
  EXPECT_FALSE(manager.restore(L"different-virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplay, UserPositionEditIsPreservedWithoutBlockingNextSession) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.current.modes[0].sourceMode.position.y += 200;
  fake.events.clear();
  EXPECT_TRUE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_FALSE(fake.journal);
  EXPECT_TRUE(manager.prepare());
}

TEST(PrimaryDisplay, MissingPhysicalMonitorDefersRecovery) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.events.clear();
  EXPECT_FALSE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplay, MissingVirtualMonitorClearsOnlyVerifiedOriginalLayout) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.current = make_snapshot({{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  fake.events.clear();
  EXPECT_TRUE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, MissingVirtualMonitorRestoresKnownPhysicalPrimaryAfterAutomaticRebase) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  fake.current = make_snapshot({{L"physical-left", 0, 0}, {L"physical-primary", 1920, -120}});
  EXPECT_TRUE(manager.restore());
  expect_layout(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, NewlyAttachedMonitorIsNotOverwrittenByOldTransaction) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  auto layout = *inspect(fake.current);
  layout.push_back({L"new-monitor", 3840, 0});
  fake.current = make_snapshot(layout);
  EXPECT_TRUE(manager.restore());
  expect_layout(fake.current, layout);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, MalformedJournalBlocksMutation) {
  fake_io_t fake;
  fake.load_ok = false;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual"));
  EXPECT_FALSE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplay, OriginalPrimaryAlreadyRequestedDoesNotCreateTransaction) {
  fake_io_t fake;
  manager_t manager(fake.io());
  EXPECT_TRUE(manager.promote(L"physical-primary"));
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplay, MissingTargetDoesNotChangeDisplays) {
  fake_io_t fake;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"missing"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, LegacyAndVirtualAwareModeIndicesAreBothHandled) {
  for (const bool aware : {false, true}) {
    fake_io_t fake;
    fake.current = make_snapshot(baseline, aware);
    manager_t manager(fake.io());
    EXPECT_TRUE(manager.promote(L"virtual"));
    EXPECT_TRUE(manager.restore());
    expect_layout(fake.current, baseline);
  }
}

TEST(PrimaryDisplay, ClonedSourcesAndDuplicateDevicePathsAreRejected) {
  auto snapshot = make_snapshot(baseline);
  snapshot.paths[1].sourceInfo = snapshot.paths[0].sourceInfo;
  EXPECT_FALSE(inspect(snapshot));
  snapshot = make_snapshot(baseline);
  snapshot.device_paths[1] = L"PHYSICAL-LEFT";
  EXPECT_FALSE(inspect(snapshot));
}

TEST(PrimaryDisplay, InvalidModeIndicesTypesAndAdaptersAreRejected) {
  auto snapshot = make_snapshot(baseline);
  snapshot.paths[1].sourceInfo.sourceModeInfoIdx = DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
  EXPECT_FALSE(inspect(snapshot));
  snapshot = make_snapshot(baseline);
  snapshot.modes[0].infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
  EXPECT_FALSE(inspect(snapshot));
  snapshot = make_snapshot(baseline);
  snapshot.modes[0].adapterId.LowPart = 9;
  EXPECT_FALSE(inspect(snapshot));
  snapshot = make_snapshot(baseline);
  snapshot.paths[1].targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
  EXPECT_FALSE(inspect(snapshot));
}

TEST(PrimaryDisplay, CoordinateTranslationOverflowDoesNotApply) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"far-left", std::numeric_limits<LONG>::min(), 0}, {L"virtual", 100, 1080}});
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplay, JournalRoundTripAndCorruptCoordinates) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  const auto encoded = serialize(*fake.journal);
  ASSERT_TRUE(deserialize(encoded));
  EXPECT_EQ(serialize(*deserialize(encoded)), encoded);
  auto value = nlohmann::json::parse(encoded);
  value["promoted"][0]["x"] = 999;
  EXPECT_FALSE(deserialize(value.dump()));
  value = nlohmann::json::parse(encoded);
  value["original"][0]["x"] = std::numeric_limits<uint64_t>::max();
  EXPECT_FALSE(deserialize(value.dump()));
  value = nlohmann::json::parse(encoded);
  value["version"] = 2;
  EXPECT_FALSE(deserialize(value.dump()));
  EXPECT_FALSE(deserialize("{"));
}

TEST(PrimaryDisplay, PrepareCapturesPhysicalPrimaryBeforeRememberedVirtualPromotion) {
  fake_io_t fake;
  const layout_t physical {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}};
  fake.current = make_snapshot(physical);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  ASSERT_TRUE(fake.journal);
  ASSERT_TRUE(fake.journal->prepared);
  ASSERT_TRUE(deserialize(serialize(*fake.journal)));
  // AddVirtualDisplay itself can restore this old primary arrangement before bind.
  fake.current = make_snapshot({{L"physical-left", -3840, 320}, {L"physical-primary", -1920, 200}, {L"virtual", 0, 0}});
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(fake.journal);
  EXPECT_FALSE(fake.journal->prepared);
  EXPECT_EQ(fake.journal->original_primary, L"physical-primary");
  ASSERT_TRUE(manager.promote(L"virtual"));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_layout(fake.current, baseline);
}

TEST(PrimaryDisplay, BoundBaselineSurvivesModeChangeBeforePromotion) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  const auto first_record = serialize(*fake.journal);
  fake.current.modes[2].sourceMode.width = 3840;
  ASSERT_TRUE(manager.promote(L"virtual"));
  EXPECT_EQ(serialize(*fake.journal), first_record);
  ASSERT_TRUE(manager.restore());
  EXPECT_EQ(fake.current.modes[2].sourceMode.width, 3840u);
  expect_layout(fake.current, {{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
}

TEST(PrimaryDisplay, PreparedRecoveryWaitsForUnknownTargetToDisappear) {
  fake_io_t fake;
  const layout_t physical {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}};
  fake.current = make_snapshot(physical);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  fake.current = make_snapshot({{L"physical-left", -3840, 320}, {L"physical-primary", -1920, 200}, {L"unknown", 0, 0}});
  manager_t restarted(fake.io());
  fake.events.clear();
  EXPECT_FALSE(restarted.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  ASSERT_TRUE(fake.journal);
  // Driver cleanup removed the orphan; Windows chose another known physical primary.
  fake.current = make_snapshot({{L"physical-left", 0, 0}, {L"physical-primary", 1920, -120}});
  EXPECT_TRUE(restarted.restore());
  expect_layout(fake.current, physical);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, PreparedRecoveryWithExactIdentityCanRestoreImmediately) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  fake.current = make_snapshot({{L"physical-primary", -1920, 0}, {L"virtual", 0, 0}});
  EXPECT_TRUE(manager.restore(L"virtual"));
  expect_layout(fake.current, {{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, PreparedRetirementCanRecoverAfterExactTargetAlreadyDisappeared) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  EXPECT_TRUE(manager.restore(L"virtual-already-gone"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplay, BindDoesNotAdoptUnrelatedPhysicalArrangement) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  fake.current = make_snapshot({{L"physical-left", -1920, 400}, {L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  EXPECT_FALSE(manager.bind_pending(L"virtual"));
  EXPECT_TRUE(fake.journal->prepared);
}

TEST(PrimaryDisplay, BindIsIdempotentForRetainedTargetAndCompletedJournal) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  const auto record = serialize(*fake.journal);
  EXPECT_TRUE(manager.bind_pending(L"virtual"));
  EXPECT_EQ(serialize(*fake.journal), record);
  EXPECT_FALSE(manager.bind_pending(L"unrelated"));
  EXPECT_TRUE(manager.restore(L"virtual"));
  EXPECT_TRUE(manager.bind_pending(L"virtual"));
}

TEST(PrimaryDisplay, BaselineTopologyGateAcceptsOnlyTheUsersOwnDesktop) {
  const layout_t physical {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}};
  for (const bool exclusive : {false, true}) {
    SCOPED_TRACE(exclusive);
    fake_io_t fake;
    fake.current = make_snapshot(physical);
    manager_t manager(fake.io());
    ASSERT_TRUE(manager.prepare(exclusive));
    fake.current = make_snapshot(baseline);
    EXPECT_FALSE(manager.baseline_topology_active(L"virtual")) << "An unbound record proves no identity";
    ASSERT_TRUE(manager.bind_pending(L"virtual"));
    // Bound and extended beside the untouched physical desktop.
    EXPECT_TRUE(manager.baseline_topology_active(L"virtual"));
    EXPECT_FALSE(manager.baseline_topology_active(L"unrelated"));

    // Windows applies its own remembered layout for the monitor set and switches a recorded
    // output off. The original primary is still primary, so this is not a host topology.
    const auto extended = fake.current;
    fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, -200}});
    EXPECT_TRUE(manager.baseline_topology_active(L"virtual"));
    // An output the record does not know is not the user's recorded desktop.
    fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, -200}, {L"unknown", 3840, 0}});
    EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));
    // Nor is a layout where the original primary lost the origin or went dark.
    fake.current = make_snapshot({{L"physical-left", 0, 0}, {L"virtual", 1920, -200}});
    EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));
    fake.current = extended;

    // Promotion makes the virtual display primary and, when exclusive, disables physical outputs.
    ASSERT_TRUE(manager.promote(L"virtual", exclusive));
    EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));

    // Unreadable state fails safe.
    ASSERT_TRUE(manager.restore(L"virtual"));
    fake.load_ok = false;
    EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));
    fake.load_ok = true;
    fake.failed_queries.insert(fake.query_count + 1);
    EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));
  }
}

TEST(PrimaryDisplay, BaselineTopologyGateRejectsTopologiesWindowsRememberedDuringAdd) {
  // Windows restored an earlier virtual-primary arrangement inside Add.
  fake_io_t primary_only;
  primary_only.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t primary_manager(primary_only.io());
  ASSERT_TRUE(primary_manager.prepare());
  primary_only.current = make_snapshot({{L"physical-primary", -1920, 0}, {L"virtual", 0, 0}});
  ASSERT_TRUE(primary_manager.bind_pending(L"virtual"));
  EXPECT_FALSE(primary_manager.baseline_topology_active(L"virtual"));

  // Windows restored an earlier virtual-only arrangement inside Add.
  fake_io_t exclusive;
  exclusive.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t exclusive_manager(exclusive.io());
  ASSERT_TRUE(exclusive_manager.prepare(true));
  exclusive.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(exclusive_manager.bind_pending(L"virtual"));
  EXPECT_FALSE(exclusive_manager.baseline_topology_active(L"virtual"));
}

TEST(PrimaryDisplay, BaselineTopologyGateWithoutRecoveryRecord) {
  fake_io_t fake;
  manager_t manager(fake.io());
  // No host topology is applied: an extended display is the user's own desktop.
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  EXPECT_TRUE(manager.baseline_topology_active(L"virtual"));
  // A headless host's sole virtual output.
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  EXPECT_TRUE(manager.baseline_topology_active(L"virtual"));
  // A primary virtual display beside other outputs is never the user's baseline.
  fake.current = make_snapshot({{L"physical-primary", -1920, 0}, {L"virtual", 0, 0}});
  EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));
  // An inactive display has no topology to save.
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  EXPECT_FALSE(manager.baseline_topology_active(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_EQ(std::ranges::count(fake.events, "save"), 0);
}

TEST(PrimaryDisplay, HeadlessPreparationNeedsNoOriginalPrimaryRecord) {
  fake_io_t fake;
  fake.current = {};
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare());
  EXPECT_FALSE(fake.journal);
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  EXPECT_TRUE(manager.bind_pending(L"virtual"));
  EXPECT_TRUE(manager.promote(L"virtual"));
  EXPECT_TRUE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplay, IndependentOwnersCannotRecoverTheSameLiveJournal) {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() / ("apollo-primary-owner-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(nonce) + ".lock");
  {
    auto first = std::make_unique<ownership_t>();
    ownership_t second;
    ASSERT_TRUE(first->acquire(path));
    EXPECT_TRUE(first->acquire(path));
    EXPECT_FALSE(first->acquire(path.wstring() + L".other-config"));
    EXPECT_FALSE(second.acquire(path));
    first.reset();
    EXPECT_TRUE(second.acquire(path));
  }
  EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(PrimaryDisplayRestoreObservation, ComparesMaterialRoutesAndIgnoresOwnApplyMetadataChurn) {
  const auto current = make_snapshot({{L"physical-primary", 0, 0}});
  const auto desired = make_snapshot({{L"physical-primary", 0, 0}, {L"physical-left", -1920, 0}});
  auto available = desired;
  restore_observation_cache_t observations;
  observations.remember_failure(current, desired, available);
  available.paths[1].targetInfo.statusFlags ^= DISPLAYCONFIG_TARGET_IN_USE;
  available.paths[1].sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  std::swap(available.paths[0], available.paths[1]);
  std::swap(available.device_paths[0], available.device_paths[1]);
  EXPECT_TRUE(observations.unchanged_failure(current, desired, available));
  available.paths[0].targetInfo.targetAvailable = FALSE;
  EXPECT_FALSE(observations.unchanged_failure(current, desired, available));
  available.paths[0].targetInfo.targetAvailable = TRUE;
  auto changed = current;
  set_display_mode(changed, L"physical-primary", 2560, 1440, 120);
  EXPECT_FALSE(observations.unchanged_failure(changed, desired, available));
  changed = desired;
  set_display_mode(changed, L"physical-left", 2560, 1440, 120);
  EXPECT_FALSE(observations.unchanged_failure(current, changed, available));
  observations.clear();
  EXPECT_FALSE(observations.unchanged_failure(current, desired, available));
}

TEST(PrimaryDisplayCaptureRecovery, ReconcilesBeforeProbeAndStopsOnCancellation) {
  using result_e = platf::primary_display::exclusive_reconcile_result_e;
  auto now = std::chrono::steady_clock::time_point {};
  bool running = true;
  unsigned attempts = 0, probes = 0, sleeps = 0;
  const auto result = reconcile_before_capture(
    [&]() {
      return ++attempts < 3 ? result_e::retry_active : result_e::settled;
    },
    [&]() {
      return running;
    },
    [&]() {
      return now;
    },
    [&](auto delay) {
      EXPECT_EQ(probes, 0u);
      EXPECT_EQ(delay, exclusive_reconcile_retry_delay);
      ++sleeps;
      now += delay;
    }
  );
  if (result == capture_reconcile_result_e::ready) {
    ++probes;
  }
  EXPECT_EQ(result, capture_reconcile_result_e::ready);
  EXPECT_EQ(attempts, 3u);
  EXPECT_EQ(sleeps, 2u);
  EXPECT_EQ(probes, 1u);

  attempts = 0;
  const auto cancelled = reconcile_before_capture(
    [&]() {
      ++attempts;
      running = false;
      return result_e::retry_active;
    },
    [&]() {
      return running;
    },
    [&]() {
      return now;
    },
    [&](auto) {
      ADD_FAILURE();
    }
  );
  EXPECT_EQ(cancelled, capture_reconcile_result_e::cancelled);
  EXPECT_EQ(attempts, 1u);
  EXPECT_EQ(reconcile_before_capture([&]() {
              ADD_FAILURE();
              return result_e::settled;
            },
                                     [&]() {
                                       return running;
                                     },
                                     [&]() {
                                       return now;
                                     },
                                     [&](auto) {
                                       ADD_FAILURE();
                                     }),
            capture_reconcile_result_e::cancelled);
}

TEST(PrimaryDisplayCaptureRecovery, RetryBudgetIsBoundedAndDoesNotWaitForInactiveRecovery) {
  using result_e = platf::primary_display::exclusive_reconcile_result_e;
  for (bool advance_clock : {false, true}) {
    auto now = std::chrono::steady_clock::time_point {};
    unsigned attempts = 0, sleeps = 0;
    EXPECT_EQ(reconcile_before_capture([&]() {
                ++attempts;
                return result_e::retry_active;
              },
                                       []() {
                                         return true;
                                       },
                                       [&]() {
                                         return now;
                                       },
                                       [&](auto delay) {
                                         ++sleeps;
                                         if (advance_clock) {
                                           now += delay;
                                         }
                                       }),
              capture_reconcile_result_e::exhausted);
    EXPECT_EQ(attempts, exclusive_reconcile_max_attempts);
    EXPECT_EQ(sleeps, exclusive_reconcile_max_attempts - 1);
    if (advance_clock) {
      EXPECT_EQ(now.time_since_epoch(), exclusive_reconcile_retry_window);
    }
  }
  auto now = std::chrono::steady_clock::time_point {};
  EXPECT_EQ(reconcile_before_capture([]() {
              return result_e::pending_recovery;
            },
                                     []() {
                                       return true;
                                     },
                                     [&]() {
                                       return now;
                                     },
                                     [&](auto) {
                                       ADD_FAILURE();
                                     }),
            capture_reconcile_result_e::ready);
}

TEST(PrimaryDisplayCaptureRecovery, StaleCaptureGenerationCannotAdoptSuccessor) {
  using result_e = platf::primary_display::exclusive_reconcile_result_e;
  auto now = std::chrono::steady_clock::time_point {};
  std::uint64_t generation = 7;
  const auto expected_generation = generation;
  unsigned attempts = 0;
  EXPECT_EQ(reconcile_before_capture([&]() {
              ++attempts;
              ++generation;
              // The serialized manager returns settled without mutation for a stale
              // expected generation. That does not authorize the old capture to reopen.
              return result_e::settled;
            },
                                     [&]() {
                                       return generation == expected_generation;
                                     },
                                     [&]() {
                                       return now;
                                     },
                                     [&](auto) {
                                       ADD_FAILURE();
                                     }),
            capture_reconcile_result_e::cancelled);
  EXPECT_EQ(attempts, 1u);
}
