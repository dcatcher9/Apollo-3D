/**
 * @file tests/unit/test_primary_display_exclusive.cpp
 * @brief Primary-display transactions of an exclusive (virtual display only) session.
 */
#include "test_primary_display_support.h"

TEST(PrimaryDisplayExclusive, ReactivatesInactivePhysicalOutputsAndRetainsVirtualForReconnect) {
  fake_io_t fake;
  start_exclusive(fake);
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_started);
  EXPECT_EQ(nlohmann::json::parse(serialize(*fake.journal))["version"], 3);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
  EXPECT_FALSE(fake.journal);
  // The retained virtual output stays active; reconnect captures a new complete baseline.
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_EQ(fake.current.paths.size(), 1u);
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
}

TEST(PrimaryDisplayExclusive, PauseDetachesVirtualTargetAndReconnectRestoresItsExactMode) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current.modes[0].sourceMode.width = 2560;
  fake.current.modes[0].sourceMode.height = 1440;
  fake.current.paths[0].targetInfo.refreshRate = {59941, 1000};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;

  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(retained);
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  const auto paused = retained;
  const auto applies = std::ranges::count(fake.events, "apply");
  EXPECT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(retained, paused);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);

  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive && fake.journal->exclusive_started);
  EXPECT_EQ(fake.journal->original_topology->paths.size(), 2u);
  const auto index = named_index(fake.current, L"virtual");
  const auto &mode = fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_EQ(mode.width, 2560u);
  EXPECT_EQ(mode.height, 1440u);
  EXPECT_EQ(fake.current.paths[index].targetInfo.refreshRate.Numerator, 59941u);
  EXPECT_EQ(fake.current.paths[index].targetInfo.refreshRate.Denominator, 1000u);
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  retained.reset();
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
}

TEST(PrimaryDisplayExclusive, GraceRecheckDetachesReappearedTargetAndKeepsCurrentPhysicalLayoutAndBookmark) {
  cursor_probe_t fake;
  start_exclusive(fake.display);
  fake.cursor = POINT {1800, 900};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  ASSERT_FALSE(fake.display.journal);

  // Windows reattaches the still-owned device. Meanwhile the user changes a physical layout,
  // mode and color; a grace check must detach only our source, not replay the launch baseline.
  fake.display.current = make_snapshot({{L"physical-primary", 0, 0}, {L"physical-left", 2560, 100}, {L"virtual", -1920, 0}});
  set_display_mode(fake.display.current, L"physical-primary", 2560, 1440, 120);
  auto &color = *fake.display.current.colors[named_index(fake.display.current, L"physical-primary")];
  color.hdr_user_enabled = color.advanced_color_active = true;
  color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  const auto wanted_color = color;
  fake.cursor = POINT {100, 100};
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(retained, bookmark);
  EXPECT_EQ(fake.cursor_queries, 1u);
  EXPECT_TRUE(fake.cursor_sets.empty());
  expect_positions(fake.display.current, {{L"physical-primary", 0, 0}, {L"physical-left", 2560, 100}});
  const auto primary = named_index(fake.display.current, L"physical-primary");
  const auto &source = fake.display.current.modes[fake.display.current.paths[primary].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_EQ(source.width, 2560u);
  EXPECT_EQ(source.height, 1440u);
  EXPECT_EQ(fake.display.current.paths[primary].targetInfo.refreshRate.Numerator, 120u);
  EXPECT_EQ(fake.display.current.colors[primary]->hdr_user_enabled, wanted_color.hdr_user_enabled);
  EXPECT_EQ(fake.display.current.colors[primary]->active_mode, wanted_color.active_mode);
  EXPECT_FALSE(fake.display.journal);
  const auto applies = std::ranges::count(fake.display.events, "apply");
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.display.events, "apply"), applies);

  // A subsequent monitor wake loses every physical path. Recovery must use the edited desktop,
  // not the launch arrangement, even when Windows puts the VD back at its remembered mode.
  fake.display.current = make_snapshot({{L"virtual", 0, 0}});
  set_display_mode(fake.display.current, L"virtual", 3840, 2160, 72);
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.display.current, {{L"physical-primary", 0, 0}, {L"physical-left", 2560, 100}});
  const auto recovered_primary = named_index(fake.display.current, L"physical-primary");
  const auto &recovered_source = fake.display.current.modes[fake.display.current.paths[recovered_primary].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_EQ(recovered_source.width, 2560u);
  EXPECT_EQ(recovered_source.height, 1440u);
  EXPECT_EQ(fake.display.current.paths[recovered_primary].targetInfo.refreshRate.Numerator, 120u);
  EXPECT_EQ(fake.display.current.colors[recovered_primary]->active_mode, wanted_color.active_mode);

  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets[0].x, 1800);
  EXPECT_EQ(fake.cursor_sets[0].y, 900);
}

TEST(PrimaryDisplayExclusive, GraceRecheckRecoversInactivePrimaryBesideAReattachedVirtualAndSecondary) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"physical-left", -3840, 0}, {L"virtual", 5120, 0}});
  set_display_mode(fake.current, L"physical-primary", 5120, 2160, 165);
  set_display_mode(fake.current, L"physical-left", 3840, 2160, 120);
  auto &hdr = *fake.current.colors[named_index(fake.current, L"physical-primary")];
  hdr.hdr_user_enabled = hdr.advanced_color_active = true;
  hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.catalog = fake.current;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual", true));
  set_display_mode(fake.current, L"virtual", 3840, 2160, 90);
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  ASSERT_EQ(fake.current.device_paths.size(), 2u);

  // The live failure returned to VD+secondary at 60Hz after both physical displays had
  // already verified restored. The primary is still available, but no longer active.
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"physical-left", 3840, 0}});
  set_display_mode(fake.current, L"virtual", 3840, 2160, 90);
  set_display_mode(fake.current, L"physical-left", 3840, 2160, 60);
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"virtual"), 0);
  ASSERT_EQ(fake.current.device_paths.size(), 2u);
  const auto primary = named_index(fake.current, L"physical-primary");
  const auto &mode = fake.current.modes[fake.current.paths[primary].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_EQ(mode.width, 5120u);EXPECT_EQ(mode.height, 2160u);
  EXPECT_EQ(fake.current.paths[primary].targetInfo.refreshRate.Numerator, 165u);
  EXPECT_TRUE(fake.current.colors[primary]->hdr_user_enabled);
  EXPECT_EQ(fake.current.colors[primary]->active_mode, DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR);
  // Recovery preserves the currently usable secondary mode rather than claiming a user edit.
  EXPECT_EQ(fake.current.paths[named_index(fake.current, L"physical-left")].targetInfo.refreshRate.Numerator, 60u);
  EXPECT_EQ(retained, bookmark);EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, GracePartialWakeKeepsVerifiedBookmarkUntilMissingPhysicalBecomesAvailable) {
  fake_io_t fake;
  start_exclusive(fake);
  restore_observation_cache_t observations;
  manager_t manager(fake.io(), &observations);
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"physical-left", 1920, 0}});
  set_display_mode(fake.current, L"physical-left", 2560, 1440, 120);
  const auto primary = named_index(fake.catalog, L"physical-primary");
  fake.catalog.paths[primary].targetInfo.targetAvailable = FALSE;

  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", 0, 0}});
  EXPECT_FALSE(fake.journal);EXPECT_EQ(retained, bookmark);
  const auto applies = std::ranges::count(fake.events, "apply");
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_FALSE(fake.journal);EXPECT_EQ(retained, bookmark);

  // The VD remains detached; availability alone must now restore the remembered output.
  fake.catalog.paths[primary].targetInfo.targetAvailable = TRUE;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"virtual"), 0);
  ASSERT_EQ(fake.current.device_paths.size(), 2u);
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"physical-primary"), 1);
  const auto secondary = named_index(fake.current, L"physical-left");
  const auto &mode = fake.current.modes[fake.current.paths[secondary].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_EQ(mode.width, 2560u);EXPECT_EQ(mode.height, 1440u);
  EXPECT_EQ(fake.current.paths[secondary].targetInfo.refreshRate.Numerator, 120u);
  EXPECT_FALSE(fake.journal);EXPECT_EQ(retained, bookmark);
}

TEST(PrimaryDisplayExclusive, GracePhysicalOnlyUserDisableDoesNotBecomeAMonitorWakeRecovery) {
  fake_io_t fake;
  start_exclusive(fake);
  restore_observation_cache_t observations;
  manager_t manager(fake.io(), &observations);
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  // No VD returned and no all-path loss was observed: the current physical desktop remains
  // user-owned, even if an available physical output was deliberately disabled.
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  const auto applies = std::ranges::count(fake.events, "apply");
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_FALSE(fake.journal);
  // Its accepted baseline is also retained if Windows subsequently reattaches the VD.
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, UnchangedFailedRestoreDoesNotReapplyAcrossNotificationAndRetirementManagers) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  fake.ignore_apply = true; // Windows accepts the call but never activates the available TV.
  restore_observation_cache_t observations;
  auto io = fake.io();
  const auto apply = io.apply;
  std::optional<snapshot_t> requested;
  io.apply = [&](snapshot_t desired) {
    requested = desired;
    return apply(std::move(desired));
  };
  const auto applies_before = std::ranges::count(fake.events, "apply");
  EXPECT_FALSE(manager_t(io, &observations).restore(L"virtual"));
  ASSERT_TRUE(requested);
  const auto tv = named_index(*requested, L"physical-left");
  EXPECT_NE(requested->paths[tv].flags & DISPLAYCONFIG_PATH_ACTIVE, 0u);
  EXPECT_EQ(requested->paths[tv].targetInfo.statusFlags, 0u)
    << "Target status copied from an inactive available route is not desired activation policy";
  ASSERT_TRUE(fake.journal);
  const auto original = serialize(*fake.journal);
  platf::primary_display::retained_display_ptr retained;
  for (unsigned notification = 0; notification < 32; ++notification) {
    // A late self-generated WM can start a new scheduler cycle, and the independent
    // retirement worker creates another manager. Neither supplies new display evidence.
    manager_t worker(io, &observations);
    EXPECT_FALSE(notification % 2u ? worker.pause(L"virtual", retained) : worker.restore(L"virtual"));
    expect_positions(fake.current, {{L"physical-primary", 0, 0}});
    ASSERT_TRUE(fake.journal);
    EXPECT_EQ(serialize(*fake.journal), original);
  }
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies_before + 1);

  // The requested physical topology can settle after the failed immediate query. Its
  // successful verification bypasses the no-progress budget and needs no second apply.
  fake.current = *requested;
  ASSERT_TRUE(manager_t(io, &observations).restore(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies_before + 1);
  EXPECT_FALSE(fake.journal);
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"physical-left", -1920, 120}});
}

TEST(PrimaryDisplayExclusive, FailedRestoreRearmsWhenAvailableTargetsChange) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  fake.ignore_apply = true;
  restore_observation_cache_t observations;
  EXPECT_FALSE(manager_t(fake.io(), &observations).restore(L"virtual"));
  const auto applies = std::ranges::count(fake.events, "apply");
  EXPECT_FALSE(manager_t(fake.io(), &observations).restore(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);

  // An available route is now a different driver target. This is fresh device evidence,
  // unlike notification count, route order, mode indexes or IN_USE status flag churn.
  fake.catalog.paths[named_index(fake.catalog, L"physical-left")].targetInfo.id += 1u;
  fake.ignore_apply = false;
  ASSERT_TRUE(manager_t(fake.io(), &observations).restore(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies + 1);
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"physical-left"), 1);
}

TEST(PrimaryDisplayExclusive, AvailableInactiveTargetOutsideOriginalBaselineStaysDisabled) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  restore_observation_cache_t observations;
  manager_t manager(fake.io(), &observations);
  ASSERT_TRUE(manager.prepare(true));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"physical-left"), 0);
}

TEST(PrimaryDisplayExclusive, GraceRecheckKeepsTheOnlyUsableRetainedDisplay) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  for (size_t i = 0; i < fake.catalog.paths.size(); ++i) {
    if (fake.catalog.device_paths[i] != L"virtual") {
      fake.catalog.paths[i].targetInfo.targetAvailable = FALSE;
    }
  }
  const auto applies = std::ranges::count(fake.events, "apply");
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  EXPECT_EQ(retained, bookmark);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_FALSE(fake.journal);
  ASSERT_TRUE(manager.reactivate(retained, true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
}

TEST(PrimaryDisplayExclusive, GraceRecheckRestoresRememberedPhysicalDesktopAfterRepeatedDisappearances) {
  cursor_probe_t fake;
  fake.display.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 5120, 0}});
  set_display_mode(fake.display.current, L"physical-primary", 5120, 2160, 165);
  auto &color = *fake.display.current.colors[0];
  color.hdr_user_enabled = color.advanced_color_active = true;
  color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.display.catalog = fake.display.current;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.cursor = POINT {123, 456};
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  const auto physical = named_index(fake.display.catalog, L"physical-primary");

  for (int disappearance = 0; disappearance < 2; ++disappearance) {
    fake.display.current = make_snapshot({{L"virtual", 0, 0}});
    set_display_mode(fake.display.current, L"virtual", 3840, 2160, 72);
    fake.display.catalog.paths[physical].targetInfo.targetAvailable = FALSE;
    const auto applies = std::ranges::count(fake.display.events, "apply");
    ASSERT_TRUE(manager.pause(L"virtual", retained));
    expect_positions(fake.display.current, {{L"virtual", 0, 0}});
    EXPECT_EQ(std::ranges::count(fake.display.events, "apply"), applies);
    EXPECT_FALSE(fake.display.journal);

    // QueryDisplayConfig now sees the LG as available but inactive. It needs an explicit apply;
    // a successful earlier restore must not have discarded its mode and HDR recovery intent.
    fake.display.catalog.paths[physical].targetInfo.targetAvailable = TRUE;
    ASSERT_TRUE(manager.pause(L"virtual", retained));
    expect_positions(fake.display.current, {{L"physical-primary", 0, 0}});
    const auto &source = fake.display.current.modes[fake.display.current.paths[0].sourceInfo.sourceModeInfoIdx].sourceMode;
    EXPECT_EQ(source.width, 5120u);
    EXPECT_EQ(source.height, 2160u);
    EXPECT_EQ(fake.display.current.paths[0].targetInfo.refreshRate.Numerator, 165u);
    EXPECT_TRUE(fake.display.current.colors[0]->hdr_user_enabled);
    EXPECT_EQ(fake.display.current.colors[0]->active_mode, DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR);
    EXPECT_EQ(retained, bookmark);
    EXPECT_FALSE(fake.display.journal);
    EXPECT_EQ(fake.cursor_queries, 1u);
    EXPECT_TRUE(fake.cursor_sets.empty());
  }

  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets[0].x, 123);
  EXPECT_EQ(fake.cursor_sets[0].y, 456);
}

TEST(PrimaryDisplayExclusive, GracePhysicalRecoveryRetriesSaveApplyAndColorFailures) {
  fake_io_t fake;
  fake.current.colors[1]->hdr_user_enabled = true;
  fake.current.colors[1]->advanced_color_active = true;
  fake.current.colors[1]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.save_ok = false;
  const auto applies = std::ranges::count(fake.events, "apply");
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  expect_positions(fake.current, {{L"virtual", 0, 0}});

  fake.save_ok = true;
  fake.apply_ok = false;
  fake.ignore_apply = true;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(fake.journal);
  EXPECT_TRUE(deserialize(serialize(*fake.journal)));
  expect_positions(fake.current, {{L"virtual", 0, 0}});

  fake.apply_ok = true;
  fake.ignore_apply = false;
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(fake.journal);
  EXPECT_FALSE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  fake.color_set_ok = true;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_FALSE(fake.journal);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);

  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, GraceRecoveryUsesPhysicalEditsObservedWhileVirtualRemainsDetached) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"physical-left", 2560, 100}});
  set_display_mode(fake.current, L"physical-primary", 2560, 1440, 120);
  auto &color = *fake.current.colors[0];
  color.hdr_user_enabled = color.advanced_color_active = true;
  color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  const auto applies = std::ranges::count(fake.events, "apply");
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_FALSE(fake.journal);

  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"physical-left", 2560, 100}});
  const auto &source = fake.current.modes[fake.current.paths[0].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_EQ(source.width, 2560u);
  EXPECT_EQ(source.height, 1440u);
  EXPECT_EQ(fake.current.paths[0].targetInfo.refreshRate.Numerator, 120u);
  EXPECT_TRUE(fake.current.colors[0]->hdr_user_enabled);
}

TEST(PrimaryDisplayExclusive, GraceRecoveryKeepsItsBookmarkWhenDisplayQueriesAreIncomplete) {
  fake_io_t fake;
  start_exclusive(fake);
  auto io = fake.io();
  const auto query_all = io.query_all;
  bool fail_available_query = false;
  io.query_all = [&]() -> std::optional<snapshot_t> {
    return fail_available_query ? std::nullopt : query_all();
  };
  manager_t manager(std::move(io));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  const auto applies = std::ranges::count(fake.events, "apply");

  fake.failed_queries.insert(fake.query_count + 1);
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fail_available_query = true;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(retained, bookmark);

  fail_available_query = false;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_EQ(retained, bookmark);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, GraceRecoveryRestoresAvailablePhysicalsAfterAllActivePathsDisappear) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto bookmark = retained;
  fake.current = {};
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(retained, bookmark);

  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
}

TEST(PrimaryDisplayExclusive, RemotePauseForcesOnlyChangedPhysicalRestoreTopology) {
  physical_restore_probe_t fake;
  start_exclusive(fake.display);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 1u);
  EXPECT_EQ(fake.ordinary_applies, 0u);
  EXPECT_FALSE(fake.display.journal);

  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 1u) << "A healthy grace check must not force another mode set";
  fake.display.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 2u);
  EXPECT_EQ(fake.ordinary_applies, 0u);
  expect_positions(fake.display.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});

  // The live regression also reactivated the VD alongside the already-active physical desktop.
  fake.display.current = make_snapshot(baseline);
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 3u);
  EXPECT_EQ(fake.ordinary_applies, 0u);
  expect_positions(fake.display.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});

  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_EQ(fake.physical_restore_applies, 3u) << "Resume, promotion and ordinary restore keep their existing apply behavior";
  EXPECT_GT(fake.ordinary_applies, 0u);
}

TEST(PrimaryDisplayExclusive, RemotePauseDoesNotForceAnAlreadyRestoredPhysicalTopology) {
  physical_restore_probe_t fake;
  start_exclusive(fake.display);
  // Windows has already restored the original physical desktop before the first pause query.
  fake.display.current = make_snapshot({{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 0u);
  EXPECT_EQ(fake.ordinary_applies, 0u);
  EXPECT_FALSE(fake.display.journal);
}

TEST(PrimaryDisplayExclusive, ForcedPhysicalRestoreRetainsRecoveryAcrossSaveApplyAndColorFailures) {
  physical_restore_probe_t fake;
  fake.display.current.colors[1]->hdr_user_enabled = true;
  fake.display.current.colors[1]->advanced_color_active = true;
  fake.display.current.colors[1]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  start_exclusive(fake.display);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;

  fake.display.save_ok = false;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 0u);
  ASSERT_TRUE(fake.display.journal);
  expect_positions(fake.display.current, {{L"virtual", 0, 0}});

  fake.display.save_ok = true;
  fake.display.apply_ok = false;
  fake.display.ignore_apply = true;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 1u);
  ASSERT_TRUE(fake.display.journal);
  EXPECT_TRUE(deserialize(serialize(*fake.display.journal)));
  expect_positions(fake.display.current, {{L"virtual", 0, 0}});

  fake.display.apply_ok = true;
  fake.display.ignore_apply = false;
  fake.display.reset_colors_on_apply = true;
  fake.display.color_set_ok = false;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 2u);
  ASSERT_TRUE(fake.display.journal);
  fake.display.color_set_ok = true;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 2u) << "A color-only retry must not restart the driver mode transition";
  EXPECT_EQ(fake.ordinary_applies, 0u);
  EXPECT_TRUE(fake.display.current.colors[named_index(fake.display.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_FALSE(fake.display.journal);
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 2u);
}

TEST(PrimaryDisplayExclusive, ReactivatedVirtualRefreshChangeCanPromoteWithoutRetryingOldTiming) {
  fake_io_t fake;
  start_exclusive(fake);
  set_display_mode(fake.current, L"virtual", 3840, 2160, 72);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);
  const auto saved_index = named_index(*fake.journal->pending_restore, L"virtual");
  EXPECT_EQ(fake.journal->pending_restore->paths[saved_index].targetInfo.refreshRate.Numerator, 72u);

  // Resume applies the newly negotiated timing after reactivation and before promotion.
  set_display_mode(fake.current, L"virtual", 3840, 2160, 90);
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  EXPECT_EQ(fake.current.paths.front().targetInfo.refreshRate.Numerator, 90u);
  EXPECT_EQ(fake.current.modes[fake.current.paths.front().targetInfo.targetModeInfoIdx].targetMode.targetVideoSignalInfo.vSyncFreq.Numerator, 90u);
}

TEST(PrimaryDisplayExclusive, ReactivatedVirtualResolutionAndHdrChangeKeepPhysicalRecoveryBaseline) {
  fake_io_t fake;
  start_exclusive(fake);
  set_display_mode(fake.current, L"virtual", 3840, 2160, 72);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto physical_baseline = fake.current;
  ASSERT_TRUE(manager.reactivate(retained, true));
  set_display_mode(fake.current, L"virtual", 2560, 1440, 90);
  auto &hdr = *fake.current.colors[named_index(fake.current, L"virtual")];
  hdr.hdr_user_enabled = true;
  hdr.advanced_color_active = true;
  hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  EXPECT_EQ(fake.current.modes[fake.current.paths.front().sourceInfo.sourceModeInfoIdx].sourceMode.width, 2560u);
  EXPECT_EQ(fake.current.modes[fake.current.paths.front().sourceInfo.sourceModeInfoIdx].sourceMode.height, 1440u);
  EXPECT_TRUE(fake.current.colors.front()->hdr_user_enabled);
  retained.reset();
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, *inspect(physical_baseline));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, ReactivatedVirtualModeChangeCannotClaimPhysicalEditsOrUnknownIdentity) {
  for (const auto mutation : {0, 1, 2, 3}) {
    SCOPED_TRACE(mutation);
    fake_io_t fake;
    start_exclusive(fake);
    set_display_mode(fake.current, L"virtual", 3840, 2160, 72);
    manager_t manager(fake.io());
    platf::primary_display::retained_display_ptr retained;
    ASSERT_TRUE(manager.pause(L"virtual", retained));
    ASSERT_TRUE(manager.reactivate(retained, true));
    set_display_mode(fake.current, L"virtual", 3840, 2160, 90);
    const auto physical = named_index(fake.current, L"physical-left");
    if (mutation == 0) {
      set_display_mode(fake.current, L"physical-left", 1280, 720, 60);
    } else if (mutation == 1) {
      fake.current.modes[fake.current.paths[physical].sourceInfo.sourceModeInfoIdx].sourceMode.position.y += 100;
    } else if (mutation == 2) {
      fake.current.device_paths[physical] = L"unknown-physical";
    } else {
      const auto index = named_index(fake.current, L"virtual");
      fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.position.y += 100;
    }
    const auto before = fake.current;
    fake.events.clear();
    EXPECT_FALSE(manager.promote(L"virtual", true));
    EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
    expect_positions(fake.current, *inspect(before));
    EXPECT_TRUE(fake.journal);
  }
}

namespace {
  // What Windows does shortly after a reactivation when it applies its own remembered layout:
  // one recorded physical output goes dark and the virtual display is moved and retimed.
  void replace_reactivated_layout(snapshot_t &snapshot, std::wstring_view dropped) {
    const auto index = static_cast<std::ptrdiff_t>(named_index(snapshot, dropped));
    snapshot.paths.erase(snapshot.paths.begin() + index);
    snapshot.device_paths.erase(snapshot.device_paths.begin() + index);
    snapshot.colors.erase(snapshot.colors.begin() + index);
    set_display_mode(snapshot, L"virtual", 3840, 2160, 90);
    const auto &path = snapshot.paths[named_index(snapshot, L"virtual")];
    snapshot.modes[path.sourceInfo.sourceModeInfoIdx].sourceMode.position = {-3840, 0};
  }
}  // namespace

TEST(PrimaryDisplayExclusive, ReactivatedLayoutReplacedByWindowsCanStillPromoteAndRestoreEveryOutput) {
  fake_io_t fake;
  start_exclusive(fake);
  set_display_mode(fake.current, L"virtual", 1920, 1080, 30);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto physical_baseline = fake.current;
  ASSERT_EQ(physical_baseline.paths.size(), 2u);
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_EQ(fake.current.paths.size(), 3u);

  replace_reactivated_layout(fake.current, L"physical-left");
  ASSERT_TRUE(inspect(fake.current));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});

  // The dropped output is still part of the recovery record.
  retained.reset();
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, *inspect(physical_baseline));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, ReplacedReactivatedLayoutCannotClaimPhysicalEditsOrUnknownIdentity) {
  for (const auto mutation : {0, 1}) {
    SCOPED_TRACE(mutation);
    fake_io_t fake;
    start_exclusive(fake);
    set_display_mode(fake.current, L"virtual", 1920, 1080, 30);
    manager_t manager(fake.io());
    platf::primary_display::retained_display_ptr retained;
    ASSERT_TRUE(manager.pause(L"virtual", retained));
    ASSERT_TRUE(manager.reactivate(retained, true));
    replace_reactivated_layout(fake.current, L"physical-left");
    if (mutation == 0) {
      set_display_mode(fake.current, L"physical-primary", 1280, 720, 60);
    } else {
      fake.current.device_paths[named_index(fake.current, L"physical-primary")] = L"unknown-physical";
    }
    const auto before = fake.current;
    fake.events.clear();
    EXPECT_FALSE(manager.promote(L"virtual", true));
    EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
    expect_positions(fake.current, *inspect(before));
    EXPECT_TRUE(fake.journal);
  }
}

TEST(PrimaryDisplayExclusive, PausedReconnectCanSwitchToPrimaryOnlyAndRollback) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, false));
  EXPECT_FALSE(fake.journal);
  ASSERT_TRUE(manager.promote(L"virtual", false));
  ASSERT_TRUE(fake.journal && !fake.journal->exclusive);

  // A failed policy-toggle resume can leave its ordinary primary-only journal pending.
  // Pause first completes that exact recovery before detaching with full color protection.
  retained.reset();
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
}

TEST(PrimaryDisplayExclusive, PausedReconnectPreservesPhysicalEditsMadeWhileDisconnected) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto physical = named_index(fake.current, L"physical-left");
  fake.current.modes[fake.current.paths[physical].sourceInfo.sourceModeInfoIdx].sourceMode.position.y = 240;
  fake.current.colors[physical]->hdr_user_enabled = true;
  fake.current.colors[physical]->advanced_color_active = true;
  fake.current.colors[physical]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  const auto expected = fake.current;
  fake.reset_colors_on_apply = true;

  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  retained.reset();
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, *inspect(expected));
  const auto restored = named_index(fake.current, L"physical-left");
  EXPECT_TRUE(fake.current.colors[restored]->hdr_user_enabled);
  EXPECT_EQ(fake.current.colors[restored]->active_mode, DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR);
}

TEST(PrimaryDisplayExclusive, PausePreservesApprovedArOutputWhileDetachingVirtual) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
}

TEST(PrimaryDisplayExclusive, PauseNeverDetachesTheOnlyAvailableOutput) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.available_override = fake.current;
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_TRUE(retained);
  EXPECT_TRUE(fake.journal);
  expect_positions(fake.current, {{L"virtual", 0, 0}});

  fake.journal.reset();
  EXPECT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_TRUE(manager.reactivate(retained, true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
}

TEST(PrimaryDisplayExclusive, PauseRestoresAvailableSurvivorsWithoutWaitingForMissingOutput) {
  fake_io_t fake;
  start_exclusive(fake);
  auto available = fake.io().query_all();
  ASSERT_TRUE(available);
  available->paths[named_index(*available, L"physical-left")].targetInfo.targetAvailable = FALSE;
  fake.available_override = *available;
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  EXPECT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);

  fake.available_override.reset();
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);

  // Completing a subset recovery excludes the absent original from later grace retries.
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, FailedPauseColorRestoreKeepsSnapshotAndRecoveryUntilRetry) {
  fake_io_t fake;
  fake.current.colors[0]->hdr_user_enabled = true;
  fake.current.colors[0]->advanced_color_active = true;
  fake.current.colors[0]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  start_exclusive(fake);
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(retained);
  const auto saved = retained;
  ASSERT_TRUE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"virtual"), 0);
  fake.color_set_ok = true;
  EXPECT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(retained, saved);
  EXPECT_FALSE(fake.journal);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-left")]->hdr_user_enabled);
}

TEST(PrimaryDisplayExclusive, PauseRecoversWhenVirtualSourceOrColorReadbackDisappears) {
  for (const bool source_still_active : {false, true}) {
    SCOPED_TRACE(source_still_active);
    cursor_probe_t fake;
    set_display_mode(fake.display.current, L"virtual", 3840, 2160, 120);
    auto &color = fake.display.current.colors[named_index(fake.display.current, L"virtual")];
    color->hdr_user_enabled = true;
    color->advanced_color_active = true;
    color->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
    start_exclusive(fake.display);
    if (source_still_active) {
      fake.display.current.colors[0].reset();
    } else {
      fake.display.current = {};
    }
    fake.cursor = POINT {100, 100};
    manager_t manager(fake.io());
    platf::primary_display::retained_display_ptr retained;

    ASSERT_TRUE(manager.pause(L"virtual", retained));
    ASSERT_TRUE(retained);
    expect_positions(fake.display.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
    EXPECT_FALSE(fake.display.journal);
    EXPECT_EQ(fake.cursor_queries, 0u) << "A historical mode cannot authenticate current cursor coordinates";

    // A saved mode is resume intent, not evidence that the actual target is available.
    fake.display.available_override = fake.display.current;
    const auto applies = std::ranges::count(fake.display.events, "apply");
    EXPECT_FALSE(manager.reactivate(retained, true));
    EXPECT_EQ(std::ranges::count(fake.display.events, "apply"), applies);
    EXPECT_FALSE(fake.display.journal);

    fake.display.available_override.reset();
    ASSERT_TRUE(manager.reactivate(retained, true));
    ASSERT_TRUE(manager.promote(L"virtual", true));
    const auto virtual_index = named_index(fake.display.current, L"virtual");
    const auto &path = fake.display.current.paths[virtual_index];
    const auto &mode = fake.display.current.modes[path.sourceInfo.sourceModeInfoIdx].sourceMode;
    EXPECT_EQ(mode.width, 3840u);
    EXPECT_EQ(mode.height, 2160u);
    EXPECT_EQ(path.targetInfo.refreshRate.Numerator, 120u);
    EXPECT_TRUE(fake.display.current.colors[virtual_index]->hdr_user_enabled);
    manager.restore_retained_cursor(retained);
    EXPECT_TRUE(fake.cursor_sets.empty());
  }
}

TEST(PrimaryDisplayExclusive, ReactivationRefusesMissingAmbiguousOrUnjournaledTarget) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto applies = std::ranges::count(fake.events, "apply");
  fake.available_override = fake.current;
  EXPECT_FALSE(manager.reactivate(retained, true));
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);

  fake.available_override.reset();
  auto available = fake.io().query_all();
  ASSERT_TRUE(available);
  const auto index = named_index(*available, L"virtual");
  auto duplicate = available->paths[index];
  ++duplicate.targetInfo.id;
  available->paths.push_back(duplicate);
  available->device_paths.push_back(L"virtual");
  fake.available_override = *available;
  EXPECT_FALSE(manager.reactivate(retained, true));
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);

  fake.available_override.reset();
  fake.save_ok = false;
  EXPECT_FALSE(manager.reactivate(retained, true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
}

TEST(PrimaryDisplayExclusive, FailedReactivationRetainsColorRecoveryAndCanPauseAgain) {
  fake_io_t fake;
  fake.current.colors[1]->hdr_user_enabled = true;
  fake.current.colors[1]->advanced_color_active = true;
  fake.current.colors[1]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  EXPECT_FALSE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_started);
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"virtual"), 1);
  fake.color_set_ok = true;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"virtual"), 0);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, ReactivationRetriesColorVerificationAfterAnAcceptedApply) {
  fake_io_t fake;
  fake.current.colors[1]->hdr_user_enabled = true;
  fake.current.colors[1]->advanced_color_active = true;
  fake.current.colors[1]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  EXPECT_FALSE(manager.reactivate(retained, true));
  const auto applies = std::ranges::count(fake.events, "apply");
  fake.color_set_ok = true;
  EXPECT_TRUE(manager.reactivate(retained, true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_TRUE(manager.promote(L"virtual", true));
}

TEST(PrimaryDisplayExclusive, PauseRefusesDifferentRetainedIdentity) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  const auto applies = std::ranges::count(fake.events, "apply");
  EXPECT_FALSE(manager.pause(L"physical-primary", retained));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
}

TEST(PrimaryDisplayExclusive, PausedTargetCanResumeAfterAllPhysicalOutputsDisappear) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.current = {};
  for (auto &path : fake.catalog.paths) {
    path.targetInfo.targetAvailable = FALSE;
  }
  fake.catalog.paths[named_index(fake.catalog, L"virtual")].targetInfo.targetAvailable = TRUE;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  ASSERT_TRUE(fake.journal);
  EXPECT_TRUE(fake.journal->original_topology->paths.empty());
  EXPECT_TRUE(fake.journal->before_exclusive->paths.empty());
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal) << "An empty physical baseline must survive crash recovery serialization";
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, HeadlessResumeJournalRestoresPhysicalOutputThatReturns) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.current = {};
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"physical-primary", 1920, 0}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"virtual", -1920, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, FailedReactivationModeReadbackCanStillDetachItsExactTarget) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  fake.applied_mutation = [](snapshot_t &snapshot) {
    const auto index = named_index(snapshot, L"virtual");
    snapshot.modes[snapshot.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.width = 1280;
  };
  EXPECT_FALSE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal);
  fake.applied_mutation = {};
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  ASSERT_TRUE(manager.reactivate(retained, true));
  const auto index = named_index(fake.current, L"virtual");
  EXPECT_EQ(fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.width, 1920u);
}

TEST(PrimaryDisplayExclusive, KeepsApprovedArOutputActiveAndDisablesOrdinaryMonitors) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_EQ(fake.current.paths.size(), 2u);
  expect_positions(fake.current, {
                                   {L"virtual", 0, 0},
                                   {L"physical-left", -1920, 0},
                                 });
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  expect_positions(*fake.journal->exclusive_topology, {
                                                        {L"virtual", 0, 0},
                                                        {L"physical-left", -1920, 0},
                                                      });

  const auto virtual_index = named_index(fake.current, L"virtual");
  fake.current.modes[fake.current.paths[virtual_index].sourceInfo.sourceModeInfoIdx].sourceMode.width = 3840;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_EQ(fake.current.paths.size(), 2u);

  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
  EXPECT_FALSE(fake.journal);

  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
}

TEST(PrimaryDisplayExclusive, PacksOnlyAvailablePreservedArOutputsBesideVirtualDisplay) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  fake.preserved_exclusive.insert(L"physical-primary");
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.available_override = fake.current;
  fake.available_override->paths[named_index(*fake.available_override, L"physical-primary")].targetInfo.targetAvailable = FALSE;

  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {
                                   {L"virtual", 0, 0},
                                   {L"physical-left", -1920, 0},
                                 });
}

TEST(PrimaryDisplayExclusive, RememberedVirtualOnlyTopologyReactivatesApprovedArOutput) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.prepare(true));
  // Windows may restore an old virtual-only arrangement as part of adding the virtual target.
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_started);
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"physical-primary"), 0);

  // Ownership is the durable launch-time allowlist, not a later mutable classification.
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);
  fake.preserved_exclusive.clear();
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"virtual", 1920, 0},
                                 });
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, RetriesPreservedArColorWithoutReapplyingTopology) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  auto &ar_color = *fake.current.colors[named_index(fake.current, L"physical-left")];
  ar_color.hdr_user_enabled = true;
  ar_color.advanced_color_active = true;
  ar_color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  EXPECT_FALSE(manager.promote(L"virtual", true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  EXPECT_FALSE(fake.current.colors[named_index(fake.current, L"physical-left")]->hdr_user_enabled);

  const auto applies = std::ranges::count(fake.events, "apply");
  fake.color_set_ok = true;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), applies);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-left")]->hdr_user_enabled);
  ASSERT_TRUE(manager.restore(L"virtual"));
}

TEST(PrimaryDisplayExclusive, KeepsApprovedArOutputThatConnectsDuringStreamActiveOnRestore) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"hotplugged-ar", 1920, 0},
                                   {L"virtual", 3840, 0},
                                 });
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, HotpluggedArRestoreIntentSurvivesColdRetry) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  for (size_t i = 0; i < fake.catalog.paths.size(); ++i) {
    if (fake.catalog.device_paths[i] != L"virtual") {
      fake.catalog.paths[i].targetInfo.targetAvailable = FALSE;
    }
  }
  manager_t manager(fake.io());
  fake.events.clear();
  fake.ignore_apply = true;

  EXPECT_FALSE(manager.restore(L"virtual"));
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);
  EXPECT_NE(
    std::ranges::find(fake.journal->pending_restore->device_paths, L"hotplugged-ar"),
    fake.journal->pending_restore->device_paths.end()
  );
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 1);
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);

  fake.preserved_exclusive.clear();
  fake.ignore_apply = false;
  for (auto &path : fake.catalog.paths) {
    path.targetInfo.targetAvailable = TRUE;
  }
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"hotplugged-ar", 1920, 0},
                                   {L"virtual", 3840, 0},
                                 });
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, KeepsApprovedHotpluggedArWhenVirtualDisappearedBeforeRestore) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"hotplugged-ar", 0, 0}});
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"hotplugged-ar", 1920, 0},
                                 });
  EXPECT_EQ(std::ranges::count(fake.current.device_paths, L"virtual"), 0);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, WarmResumeKeepsDurablyAdoptedHotpluggedArActive) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  for (size_t i = 0; i < fake.catalog.paths.size(); ++i) {
    if (fake.catalog.device_paths[i] != L"virtual") {
      fake.catalog.paths[i].targetInfo.targetAvailable = FALSE;
    }
  }
  manager_t manager(fake.io());

  fake.ignore_apply = true;
  ASSERT_FALSE(manager.restore(L"virtual"));
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);

  // Resume owns the journaled hotplug even if the live policy cannot be consulted anymore.
  fake.preserved_exclusive.clear();
  fake.ignore_apply = false;
  fake.events.clear();
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 1);
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  EXPECT_TRUE(deserialize(serialize(*fake.journal)));

  for (auto &path : fake.catalog.paths) {
    path.targetInfo.targetAvailable = TRUE;
  }
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, RepeatedPromotionAndLiveResizeKeepOriginalTopology) {
  fake_io_t fake;
  start_exclusive(fake);
  ASSERT_TRUE(fake.journal && fake.journal->original_topology);
  const auto original_virtual = named_index(*fake.journal->original_topology, L"virtual");
  const auto original_source = fake.journal->original_topology->paths[original_virtual].sourceInfo.sourceModeInfoIdx;
  const auto original_width = fake.journal->original_topology->modes[original_source].sourceMode.width;
  fake.current.modes[0].sourceMode.width = 3840;
  fake.current.paths[0].targetInfo.refreshRate = {90, 1};
  manager_t manager(fake.io());
  EXPECT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  EXPECT_EQ(fake.journal->original_topology->modes[original_source].sourceMode.width, original_width);
  const auto exclusive_virtual = named_index(*fake.journal->exclusive_topology, L"virtual");
  const auto exclusive_source = fake.journal->exclusive_topology->paths[exclusive_virtual].sourceInfo.sourceModeInfoIdx;
  EXPECT_EQ(fake.journal->exclusive_topology->modes[exclusive_source].sourceMode.width, 3840u);
  EXPECT_EQ(fake.journal->exclusive_topology->paths[exclusive_virtual].targetInfo.refreshRate.Numerator, 90u);
  EXPECT_TRUE(manager.restore());
  const auto index = named_index(fake.current, L"virtual");
  const auto source = fake.current.paths[index].sourceInfo.sourceModeInfoIdx;
  EXPECT_EQ(fake.current.modes[source].sourceMode.width, 3840u);
  EXPECT_EQ(fake.current.paths[index].targetInfo.refreshRate.Numerator, 90u);
}

TEST(PrimaryDisplayExclusive, ResizedLeftVirtualMovesBesideRestoredPhysicalInsteadOfOverlapping) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", -1920, 0}});
  start_exclusive(fake);
  fake.current.modes[0].sourceMode.width = 3840;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.restore());
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
}

TEST(PrimaryDisplayExclusive, CrashWithNoActiveOutputsRestoresAvailablePhysicalDisplays) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = {};
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore());
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, UnavailablePrimaryStillLightsOtherPhysicalAndCompletesRecovery) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.catalog.paths[1].targetInfo.targetAvailable = FALSE;
  manager_t manager(fake.io());
  EXPECT_TRUE(manager.restore());
  EXPECT_FALSE(fake.journal);
  ASSERT_EQ(fake.current.paths.size(), 2u);
  expect_positions(fake.current, {{L"physical-left", 0, 0}, {L"virtual", 1920, 0}});
  fake.catalog.paths[1].targetInfo.targetAvailable = TRUE;
  // Windows may reactivate the returned original primary before the next recovery attempt.
  fake.current = make_snapshot(baseline);
  fake.current.modes[4].sourceMode.width = 3840;
  ASSERT_TRUE(manager.restore());
  expect_positions(fake.current, baseline);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, MissingMiddleOutputPacksSurvivorsAndCompletesRecovery) {
  const layout_t saved {
    {L"physical-left", -1920, 0},
    {L"physical-middle", 0, 0},
    {L"physical-right", 1920, 0},
    {L"virtual", 3840, 0},
  };
  fake_io_t fake;
  fake.current = make_snapshot(saved);
  fake.catalog = fake.current;
  start_exclusive(fake);
  fake.catalog.paths[named_index(fake.catalog, L"physical-middle")].targetInfo.targetAvailable = FALSE;
  manager_t manager(fake.io());

  EXPECT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", 0, 0},
                                   {L"physical-right", 1920, 0},
                                   {L"virtual", 3840, 0},
                                 });
  EXPECT_FALSE(fake.journal);
  const auto settled = *inspect(fake.current);

  fake.catalog.paths[named_index(fake.catalog, L"physical-middle")].targetInfo.targetAvailable = TRUE;
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.recover_inactive_exclusive());
  expect_positions(fake.current, settled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, PreparedRecoveryPacksAroundUnavailableMiddleOutput) {
  const layout_t saved {
    {L"physical-left", -1920, 0},
    {L"physical-middle", 0, 0},
    {L"physical-right", 1920, 0},
  };
  fake_io_t fake;
  fake.current = make_snapshot(saved);
  fake.catalog = fake.current;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  fake.current = {};
  fake.catalog.paths[named_index(fake.catalog, L"physical-middle")].targetInfo.targetAvailable = FALSE;

  EXPECT_TRUE(manager.restore());
  expect_positions(fake.current, {
                                   {L"physical-left", 0, 0},
                                   {L"physical-right", 1920, 0},
                                 });
  EXPECT_FALSE(fake.journal);
  const auto settled = *inspect(fake.current);

  fake.catalog.paths[named_index(fake.catalog, L"physical-middle")].targetInfo.targetAvailable = TRUE;
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore());
  expect_positions(fake.current, settled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, UnavailableAllPhysicalOutputsNeverDisablesRemainingVirtual) {
  fake_io_t fake;
  start_exclusive(fake);
  for (auto &path : fake.catalog.paths) {
    path.targetInfo.targetAvailable = FALSE;
  }
  fake.events.clear();
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore());
  EXPECT_EQ(fake.current.device_paths, (std::vector<std::wstring> {L"virtual"}));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplayExclusive, FailedRestoreApplyOrReadbackRetainsDurableRecovery) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.ignore_apply = true;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore());
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);
  fake.ignore_apply = false;
  fake.apply_ok = false;
  EXPECT_FALSE(manager.restore());
  EXPECT_TRUE(fake.journal);
  fake.apply_ok = true;
  EXPECT_TRUE(manager.restore());
  expect_positions(fake.current, baseline);
}

TEST(PrimaryDisplayExclusive, FailedIntentOrRecoveryJournalWritePreventsTopologyMutation) {
  fake_io_t fake;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.save_ok = false;
  fake.events.clear();
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  fake.save_ok = true;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.save_ok = false;
  fake.events.clear();
  EXPECT_FALSE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplayExclusive, CapturesAndRestoresHdrAfterReactivationAndRetriesColorFailure) {
  fake_io_t fake;
  auto &hdr = *fake.current.colors[1];
  hdr.hdr_user_enabled = true;
  hdr.advanced_color_active = true;
  hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.reset_colors_on_apply = true;
  start_exclusive(fake);
  fake.color_set_ok = false;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore());
  EXPECT_EQ(fake.current.paths.size(), 3u);
  EXPECT_TRUE(fake.journal);
  fake.color_set_ok = true;
  ASSERT_TRUE(manager.restore());
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, RestoreWaitsForAColorChangeWindowsReportsLate) {
  fake_io_t fake;
  auto &hdr = *fake.current.colors[1];
  hdr.hdr_user_enabled = true;
  hdr.advanced_color_active = true;
  hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.reset_colors_on_apply = true;
  start_exclusive(fake);
  fake.color_report_delay = 3;
  std::vector<std::chrono::milliseconds> sleeps;
  auto io = fake.io();
  io.sleep = [&](std::chrono::milliseconds delay) {
    sleeps.push_back(delay);
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.restore());
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
  // Two looks miss the change and the third sees it; each miss waits one poll interval.
  EXPECT_EQ(sleeps, (std::vector<std::chrono::milliseconds>(2, std::chrono::milliseconds(50))));
}

TEST(PrimaryDisplayExclusive, RestoreKeepsRecoveryWhenAColorChangeIsNotReportedWithinTheBound) {
  fake_io_t fake;
  auto &hdr = *fake.current.colors[1];
  hdr.hdr_user_enabled = true;
  hdr.advanced_color_active = true;
  hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.reset_colors_on_apply = true;
  start_exclusive(fake);
  fake.color_report_delay = 1000;
  std::vector<std::chrono::milliseconds> sleeps;
  auto io = fake.io();
  io.sleep = [&](std::chrono::milliseconds delay) {
    sleeps.push_back(delay);
  };
  manager_t manager(io);
  EXPECT_FALSE(manager.restore());
  EXPECT_TRUE(fake.journal);
  // 500 ms of 50 ms polls after the first look.
  EXPECT_EQ(sleeps.size(), 10u);
  EXPECT_FALSE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);

  fake.pending_colors.clear();
  fake.color_report_delay = 0;
  ASSERT_TRUE(manager.restore());
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-primary")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, CrashJournalColorEntriesStayReadableAcrossHostBuilds) {
  // Older host builds, run beside this one, read every saved colour key with .at() and drop the
  // whole recovery record when one is missing or has another type. This build ignores "legacy"
  // and "enabled" but still writes them, as those builds did on Windows 11 24H2: "legacy" false,
  // "enabled" the active state. A "legacy": true entry, from a build with the pre-24H2 query,
  // held its HDR on/off state in "hdr" and "active" with WCG off; the same setters restore it.
  const std::set<std::string> older_build_keys {"legacy", "enabled", "hdr_supported", "hdr", "wcg", "active", "limited", "bits", "mode"};
  struct older_build_color_t {
    bool legacy;
    bool enabled;
    bool active;
  };
  // The colour reads of the older builds' decode_snapshot (147d835a5), key for key and type for type.
  const auto read_as_older_build = [](const nlohmann::json &color) {
    static_cast<void>(color.at("mode").get<int>());
    static_cast<void>(color.at("hdr_supported").get<bool>());
    static_cast<void>(color.at("hdr").get<bool>());
    static_cast<void>(color.at("wcg").get<bool>());
    static_cast<void>(color.at("limited").get<bool>());
    static_cast<void>(color.at("bits").get<UINT32>());
    return older_build_color_t {color.at("legacy").get<bool>(), color.at("enabled").get<bool>(), color.at("active").get<bool>()};
  };
  for (const bool legacy : {false, true}) {
    SCOPED_TRACE(legacy);
    fake_io_t fake;
    auto &hdr = *fake.current.colors[named_index(fake.current, L"physical-primary")];
    hdr.hdr_user_enabled = true;
    hdr.advanced_color_active = true;
    hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
    fake.reset_colors_on_apply = true;
    start_exclusive(fake);
    ASSERT_TRUE(fake.journal);

    auto record = nlohmann::json::parse(serialize(*fake.journal));
    size_t colors = 0;
    size_t active_colors = 0;
    for (const auto *snapshot : {"original_topology", "before_exclusive", "pending_restore", "exclusive_topology"}) {
      if (!record.contains(snapshot) || record[snapshot].is_null()) {
        continue;
      }
      for (auto &color : record[snapshot]["colors"]) {
        if (color.is_null()) {
          continue;
        }
        std::set<std::string> keys;
        for (const auto &[key, value] : color.items()) {
          keys.insert(key);
        }
        EXPECT_EQ(keys, older_build_keys);
        std::optional<older_build_color_t> older_read;
        EXPECT_NO_THROW(older_read = read_as_older_build(color));
        if (older_read) {
          EXPECT_FALSE(older_read->legacy);
          EXPECT_EQ(older_read->enabled, older_read->active);
          active_colors += older_read->active ? 1u : 0u;
        }
        color["legacy"] = legacy;
        ++colors;
      }
    }
    ASSERT_GE(colors, 3u);
    // The HDR primary is recorded at least in the original topology, so "enabled" is seen true.
    EXPECT_GE(active_colors, 1u);
    const auto loaded = deserialize(record.dump());
    ASSERT_TRUE(loaded);
    fake.journal = *loaded;

    manager_t manager(fake.io());
    ASSERT_TRUE(manager.restore());
    expect_positions(fake.current, baseline);
    EXPECT_GE(std::ranges::count(fake.events, "set_color"), 1);
    const auto &restored = *fake.current.colors[named_index(fake.current, L"physical-primary")];
    EXPECT_TRUE(restored.hdr_user_enabled);
    EXPECT_FALSE(restored.wcg_user_enabled);
    EXPECT_TRUE(restored.advanced_color_active);
    EXPECT_EQ(restored.active_mode, DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR);
    EXPECT_FALSE(fake.journal);
  }
}

TEST(PrimaryDisplayExclusive, UnknownOriginalColorStateFailsBeforeDisablingPhysicalDisplays) {
  fake_io_t fake;
  fake.current.colors[0] = std::nullopt;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.prepare(true));
  EXPECT_FALSE(fake.journal);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplayExclusive, TopologyTransitionsPreserveCurrentVirtualHdrState) {
  fake_io_t fake;
  auto &hdr = *fake.current.colors[2];
  hdr.hdr_user_enabled = true;
  hdr.advanced_color_active = true;
  hdr.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.reset_colors_on_apply = true;
  start_exclusive(fake);
  EXPECT_TRUE(fake.current.colors[0]->hdr_user_enabled);
  manager_t manager(fake.io());
  fake.color_set_ok = false;
  EXPECT_FALSE(manager.restore());
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);
  const auto virtual_index = named_index(fake.current, L"virtual");
  EXPECT_FALSE(fake.current.colors[virtual_index]->hdr_user_enabled);
  const auto pending_index = named_index(*fake.journal->pending_restore, L"virtual");
  EXPECT_TRUE(fake.journal->pending_restore->colors[pending_index]->hdr_user_enabled);
  // A concurrent legitimate VD resize is retained while the saved HDR intent is retried.
  fake.current.modes[fake.current.paths[virtual_index].sourceInfo.sourceModeInfoIdx].sourceMode.width = 3840;
  fake.color_set_ok = true;
  ASSERT_TRUE(manager.restore());
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"virtual")]->hdr_user_enabled);
  EXPECT_EQ(fake.current.modes[fake.current.paths[named_index(fake.current, L"virtual")].sourceInfo.sourceModeInfoIdx].sourceMode.width, 3840u);
  EXPECT_FALSE(fake.journal);
}

namespace {
  platf::display_config::advanced_color_state_t hdr_state(bool enabled) {
    return {
      true,
      enabled,
      false,
      enabled,
      false,
      static_cast<UINT32>(enabled ? 10 : 8),
      enabled ? DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR : DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR,
    };
  }
}  // namespace

TEST(PrimaryDisplayExclusive, SessionHdrChangeIsRecordedAndSurvivesPromotionAndReconciliation) {
  for (const bool windows_replaces_layout : {false, true}) {
    SCOPED_TRACE(windows_replaces_layout);
    fake_io_t fake;
    fake.current.colors[2] = hdr_state(true);
    start_exclusive(fake);
    ASSERT_TRUE(fake.current.colors[0]->hdr_user_enabled);

    // The session switches its virtual display to SDR and records the result.
    fake.current.colors[0] = hdr_state(false);
    manager_t manager(fake.io());
    ASSERT_TRUE(manager.adopt_virtual_color(L"virtual"));
    ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
    EXPECT_FALSE(fake.journal->exclusive_topology->colors[named_index(*fake.journal->exclusive_topology, L"virtual")]->hdr_user_enabled);

    if (windows_replaces_layout) {
      // The toggle makes Windows re-apply its remembered layout: the physical outputs return.
      fake.current = make_snapshot(baseline);
      fake.current.colors[2] = hdr_state(false);
    }
    fake.events.clear();
    ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
    ASSERT_TRUE(manager.promote(L"virtual", true));
    expect_positions(fake.current, {{L"virtual", 0, 0}});
    EXPECT_FALSE(fake.current.colors.front()->hdr_user_enabled);
    EXPECT_EQ(std::ranges::count(fake.events, "set_color"), 0);
  }
}

TEST(PrimaryDisplayExclusive, UnrecordedHdrChangeIsStillRestoredToTheRecordedState) {
  // Windows resets color state on some topology changes, so an unexplained difference is
  // restored. Only the session's own recorded change above replaces the recorded state.
  fake_io_t fake;
  fake.current.colors[2] = hdr_state(true);
  start_exclusive(fake);
  fake.current.colors[0] = hdr_state(false);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_TRUE(fake.current.colors.front()->hdr_user_enabled);
}

TEST(PrimaryDisplayExclusive, RecordingVirtualColorNeedsARecordedRemoteExclusiveSession) {
  // No recovery record: nothing to keep in step, and nothing is written.
  fake_io_t idle;
  manager_t idle_manager(idle.io());
  EXPECT_TRUE(idle_manager.adopt_virtual_color(L"virtual"));
  EXPECT_FALSE(idle.journal);

  // Another display's session is not touched.
  fake_io_t fake;
  fake.current.colors[2] = hdr_state(true);
  start_exclusive(fake);
  fake.current.colors[0] = hdr_state(false);
  manager_t manager(fake.io());
  fake.events.clear();
  EXPECT_TRUE(manager.adopt_virtual_color(L"physical-left"));
  EXPECT_EQ(std::ranges::count(fake.events, "save"), 0);

  // A failed save is reported and leaves the recorded state unchanged.
  fake.save_ok = false;
  EXPECT_FALSE(manager.adopt_virtual_color(L"virtual"));
  EXPECT_TRUE(fake.journal->exclusive_topology->colors[named_index(*fake.journal->exclusive_topology, L"virtual")]->hdr_user_enabled);
}

TEST(PrimaryDisplayExclusive, ExactAddBindingRecoversWindowsRememberedVirtualOnlyTopology) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_started);
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
}

TEST(PrimaryDisplayExclusive, PreparedCrashLightsPhysicalWithoutClaimingOrMovingUnknownOutput) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  fake.current = make_snapshot({{L"unknown", 0, 0}});
  manager_t restarted(fake.io());
  EXPECT_FALSE(restarted.restore());
  expect_positions(fake.current, {{L"unknown", 0, 0}, {L"physical-primary", 1920, 0}});
  ASSERT_TRUE(fake.journal && fake.journal->prepared && fake.journal->pending_restore);
  EXPECT_TRUE(fake.journal->promoted_primary.empty());
  EXPECT_TRUE(deserialize(serialize(*fake.journal)));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  EXPECT_TRUE(restarted.restore());
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, PreparedCrashAfterOrphanDisappearsCanReactivateAllInactivePhysicals) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  fake.current = {};
  EXPECT_TRUE(manager.restore());
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
}

TEST(PrimaryDisplayExclusive, ExactLateBindingCompletesPreparedPhysicalRecovery) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  fake.current = make_snapshot({{L"unknown", 0, 0}});
  EXPECT_FALSE(manager.restore());
  ASSERT_TRUE(fake.journal && fake.journal->prepared && fake.journal->pending_restore);
  ASSERT_TRUE(manager.bind_pending(L"unknown"));
  EXPECT_TRUE(fake.journal->exclusive_started);
  EXPECT_FALSE(fake.journal->prepared);
  ASSERT_TRUE(manager.restore(L"unknown"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"unknown", -1920, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, UserTopologyEditsAndUnknownActiveOutputsArePreserved) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 3840, 300}, {L"new-monitor", 1920, 0}});
  fake.events.clear();
  manager_t manager(fake.io());
  EXPECT_TRUE(manager.restore());
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"physical-left", 3840, 0}, {L"new-monitor", 1920, 0}, {L"virtual", 5760, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, PreservedUserLayoutSurvivesFailedApplyAndColdRetry) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"new-monitor", 1920, 100}, {L"virtual", 3840, 0}});
  fake.ignore_apply = true;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore(L"virtual"));
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore && fake.journal->original_topology);
  expect_positions(*fake.journal->original_topology, {{L"physical-primary", 0, 0}, {L"new-monitor", 1920, 100}, {L"physical-left", 3840, 100}});
  const auto expected = *inspect(*fake.journal->pending_restore);
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);
  fake.ignore_apply = false;
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore(L"virtual"));
  expect_positions(fake.current, expected);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, ConcurrentUserEditDoesNotClearRecoveryBeforeReadback) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  fake.mutate_on_query = fake.query_count + 2;
  fake.mutation = [](auto &snapshot) {
    snapshot.modes[0].sourceMode.position.y += 10;
  };
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore(L"virtual"));
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplayExclusive, PreservedLayoutAndModesSurviveMissingOutputAndColdColorRetry) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.catalog.paths[named_index(fake.catalog, L"physical-left")].targetInfo.targetAvailable = FALSE;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"new-monitor", 2560, 100}, {L"virtual", 4480, 0}});
  fake.current.modes[0].sourceMode.width = 2560;
  auto &color = *fake.current.colors[0];
  color.hdr_user_enabled = true;
  color.advanced_color_active = true;
  color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore(L"virtual"));
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);
  const auto expected = *inspect(*fake.journal->pending_restore);
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);
  fake.events.clear();
  fake.color_set_ok = true;
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore(L"virtual"));
  expect_positions(fake.current, expected);
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  const auto index = named_index(fake.current, L"physical-primary");
  EXPECT_EQ(fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.width, 2560u);
  EXPECT_TRUE(fake.current.colors[index]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, NewHotplugDuringColdRetryKeepsRebasedPhysicalIntent) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"new-monitor", 2560, 100}, {L"virtual", 4480, 0}});
  fake.current.modes[0].sourceMode.width = 2560;
  fake.ignore_apply = true;
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore(L"virtual"));
  ASSERT_TRUE(fake.journal);
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"new-monitor", 2560, 100}, {L"virtual", 4480, 0}, {L"second-monitor", 6400, 200}});
  fake.current.modes[0].sourceMode.width = 2560;
  fake.ignore_apply = false;
  manager_t restarted(fake.io());
  ASSERT_TRUE(restarted.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"new-monitor", 2560, 100}, {L"physical-left", 4480, 100}, {L"second-monitor", 6400, 0}, {L"virtual", 8320, 0}});
  const auto index = named_index(fake.current, L"physical-primary");
  EXPECT_EQ(fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.width, 2560u);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, UserLayoutPauseColdRetryDetachesOnlyTheRecordedVirtualOutput) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"new-monitor", 1920, 100}, {L"virtual", 3840, 0}});
  fake.ignore_apply = true;
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(fake.journal && retained);
  const auto expected = *inspect(*fake.journal->pending_restore);
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);
  fake.ignore_apply = false;
  manager_t restarted(fake.io());
  EXPECT_FALSE(restarted.pause(L"other-virtual", retained));
  ASSERT_TRUE(fake.journal);
  ASSERT_TRUE(restarted.pause(L"virtual", retained));
  expect_positions(fake.current, expected);
  EXPECT_EQ(std::ranges::find(fake.current.device_paths, L"virtual"), fake.current.device_paths.end());
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, NewPhysicalDesktopCompletesWhenAllOriginalOutputsAreUnavailable) {
  fake_io_t fake;
  start_exclusive(fake);
  for (auto &path : fake.catalog.paths) {
    path.targetInfo.targetAvailable = FALSE;
  }
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"new-monitor", 1920, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"new-monitor", 0, 0}, {L"virtual", 1920, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, UserLayoutWithoutVirtualBridgeIsPackedAfterPreservation) {
  for (const bool detach : {false, true}) {
    fake_io_t fake;
    start_exclusive(fake);
    // The live desktop is connected through the VD. Its removal or relocation must not
    // leave a physical-monitor gap, which the fake CCD apply would otherwise accept.
    fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}, {L"physical-left", 3840, 0}});
    manager_t manager(fake.io());
    platf::primary_display::retained_display_ptr retained;
    ASSERT_TRUE(detach ? manager.pause(L"virtual", retained) : manager.restore(L"virtual"));
    layout_t expected {{L"physical-primary", 0, 0}, {L"physical-left", 1920, 0}};
    if (!detach) {
      expected.push_back({L"virtual", 3840, 0});
    }
    expect_positions(fake.current, expected);
    EXPECT_FALSE(fake.journal);
  }
}

TEST(PrimaryDisplayExclusive, ConnectedUserLayoutKeepsOffsetsAndChosenPrimaryAfterPreservation) {
  for (const bool detach : {false, true}) {
    fake_io_t fake;
    start_exclusive(fake);
    fake.current = make_snapshot({{L"physical-left", 0, 0}, {L"physical-primary", 1920, 200}, {L"virtual", 3840, 200}});
    manager_t manager(fake.io());
    platf::primary_display::retained_display_ptr retained;
    ASSERT_TRUE(detach ? manager.pause(L"virtual", retained) : manager.restore(L"virtual"));
    layout_t expected {{L"physical-left", 0, 0}, {L"physical-primary", 1920, 200}};
    if (!detach) {
      expected.push_back({L"virtual", 3840, 200});
    }
    expect_positions(fake.current, expected);
    EXPECT_FALSE(fake.journal);
  }
}

TEST(PrimaryDisplayExclusive, InactiveRouteMatchingHandlesSourceConflictsAndRenumberedIds) {
  fake_io_t fake;
  start_exclusive(fake);
  auto routes = make_snapshot(baseline);
  for (size_t i = 0; i < routes.paths.size(); ++i) {
    auto &path = routes.paths[i];
    path.flags &= ~DISPLAYCONFIG_PATH_ACTIVE;
    path.sourceInfo.adapterId = {50, 1};
    path.targetInfo.adapterId = {60, 2};
    path.targetInfo.id += 200;
    path.sourceInfo.id = i == 2 ? 2 : 0;
    path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  }
  auto alternate = routes.paths[1];
  alternate.sourceInfo.id = 1;
  routes.paths.push_back(alternate);
  routes.device_paths.push_back(L"physical-primary");
  fake.available_override = routes;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.restore());
  expect_positions(fake.current, baseline);
  const auto primary = named_index(fake.current, L"physical-primary");
  EXPECT_EQ(fake.current.paths[primary].sourceInfo.id, 1u);
  EXPECT_EQ(fake.current.paths[primary].targetInfo.id, 211u);
  EXPECT_EQ(fake.current.paths[primary].targetInfo.adapterId.LowPart, 60u);
}

TEST(PrimaryDisplayExclusive, DesktopImageModeRestoresUsingCurrentTargetIdentity) {
  fake_io_t fake;
  DISPLAYCONFIG_MODE_INFO desktop {};
  desktop.infoType = static_cast<DISPLAYCONFIG_MODE_INFO_TYPE>(3);
  desktop.id = fake.current.paths[1].targetInfo.id;
  desktop.adapterId = fake.current.paths[1].targetInfo.adapterId;
  std::array<LONG, 10> fields {1920, 1080, 0, 0, 1920, 1080, 0, 0, 1920, 1080};
  std::memcpy(&desktop.targetMode, fields.data(), sizeof(fields));
  fake.current.paths[1].targetInfo.desktopModeInfoIdx = static_cast<UINT32>(fake.current.modes.size());
  fake.current.modes.push_back(desktop);
  start_exclusive(fake);
  const auto encoded = serialize(*fake.journal);
  ASSERT_TRUE(deserialize(encoded));
  EXPECT_EQ(serialize(*deserialize(encoded)), encoded);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.restore());
  const auto index = named_index(fake.current, L"physical-primary");
  const auto &path = fake.current.paths[index];
  const auto &restored = fake.current.modes[path.targetInfo.desktopModeInfoIdx];
  EXPECT_EQ(restored.id, path.targetInfo.id);
  EXPECT_NE(restored.id, path.sourceInfo.id);
  EXPECT_EQ(restored.adapterId.LowPart, path.targetInfo.adapterId.LowPart);
  std::array<LONG, 10> restored_fields {};
  std::memcpy(restored_fields.data(), &restored.targetMode, sizeof(restored_fields));
  EXPECT_EQ(restored_fields, fields);
}

TEST(PrimaryDisplayExclusive, ExactTimingReadbackMismatchRetainsJournal) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.applied_mutation = [](snapshot_t &snapshot) {
    auto &path = snapshot.paths[0];
    snapshot.modes[path.targetInfo.targetModeInfoIdx].targetMode.targetVideoSignalInfo.videoStandard ^= 1;
  };
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.restore());
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplayExclusive, CorruptVersionThreeCcdPayloadIsRejectedAndOlderVersionsStillLoad) {
  fake_io_t fake;
  start_exclusive(fake);
  auto value = nlohmann::json::parse(serialize(*fake.journal));
  value["original_topology"]["modes"][0] = "00";
  EXPECT_FALSE(deserialize(value.dump()));
  value = nlohmann::json::parse(serialize(*fake.journal));
  value["version"] = 2;
  value.erase("exclusive_preserved");
  value.erase("exclusive_topology");
  EXPECT_TRUE(deserialize(value.dump()));
  fake_io_t primary_only;
  manager_t manager(primary_only.io());
  ASSERT_TRUE(manager.promote(L"virtual"));
  const auto legacy = serialize(*primary_only.journal);
  EXPECT_EQ(nlohmann::json::parse(legacy)["version"], 1);
  EXPECT_TRUE(deserialize(legacy));
}

TEST(PrimaryDisplayExclusive, RemoteModeDoesNotAdoptRepositionedPhysicalModeGeneration) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"physical-left", 1920, 0}, {L"virtual", 5760, 0}});
  fake.current.modes[2].sourceMode.width = 3840;
  fake.events.clear();
  EXPECT_FALSE(manager.reconcile_active_exclusive(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplayExclusive, GameExitRecoversTranslatedAndRetimedSingleVirtualSource) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"lg-monitor", 0, 0}, {L"virtual", 5120, 0}});
  fake.current.modes[0].sourceMode.width = 5120;
  fake.current.modes[0].sourceMode.height = 2160;
  fake.current.modes[2].sourceMode.width = 3840;
  fake.current.modes[2].sourceMode.height = 2160;
  fake.current.paths[1].targetInfo.refreshRate = {90000, 1000};
  fake.current.colors[1]->hdr_user_enabled = true;
  fake.current.colors[1]->advanced_color_active = true;
  fake.current.colors[1]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.catalog = fake.current;
  start_exclusive(fake);
  expect_positions(fake.current, {{L"virtual", 0, 0}});

  // Model the observed game-exit layout plus a changed source timing. The live
  // info log established the displaced source, but did not record every CCD field.
  fake.current = fake.catalog;
  fake.current.paths[1].targetInfo.refreshRate = {72000, 1000};
  fake.current.modes[3].targetMode.targetVideoSignalInfo.pixelRate = 600000000;
  fake.current.modes[3].targetMode.targetVideoSignalInfo.vSyncFreq = {72000, 1000};
  fake.events.clear();
  manager_t manager(fake.io());
  // Only the active-session reconciliation entry point may use this repair.
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  ASSERT_EQ(fake.current.paths.size(), 1u);
  EXPECT_EQ(fake.current.paths[0].targetInfo.refreshRate.Numerator, 72000u);
  EXPECT_EQ(fake.current.modes[fake.current.paths[0].sourceInfo.sourceModeInfoIdx].sourceMode.width, 3840u);
  EXPECT_EQ(fake.current.modes[fake.current.paths[0].sourceInfo.sourceModeInfoIdx].sourceMode.height, 2160u);
  EXPECT_TRUE(fake.current.colors[0]->hdr_user_enabled);
  ASSERT_TRUE(fake.journal && fake.journal->original_topology);
  EXPECT_EQ(fake.journal->original_topology->modes[0].sourceMode.width, 5120u);

  fake.events.clear();
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"lg-monitor", 0, 0}, {L"virtual", 5120, 0}});
  EXPECT_EQ(fake.current.paths[named_index(fake.current, L"virtual")].targetInfo.refreshRate.Numerator, 72000u);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, SingleSourceRecoveryDoesNotPromoteAnUnrecordedOutput) {
  fake_io_t fake;
  start_exclusive(fake);
  fake.current = make_snapshot({{L"unrecorded-monitor", 0, 0}, {L"virtual", 5120, 0}});
  fake.current.paths[1].targetInfo.refreshRate = {72000, 1000};
  fake.events.clear();
  const auto journal_before = serialize(*fake.journal);
  manager_t manager(fake.io());
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_EQ(serialize(*fake.journal), journal_before);
}

TEST(PrimaryDisplayExclusive, SingleSourceRecoveryRequiresValidExactSourceIdentity) {
  fake_io_t fake;
  start_exclusive(fake);
  manager_t manager(fake.io());
  const auto journal_before = serialize(*fake.journal);
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"replacement-source", 5120, 0}});
  fake.events.clear();
  EXPECT_FALSE(manager.reconcile_active_exclusive(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_EQ(serialize(*fake.journal), journal_before);

  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 5120, 0}});
  fake.current.modes[2].sourceMode.width = 0;
  fake.events.clear();
  EXPECT_FALSE(manager.reconcile_active_exclusive(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_EQ(serialize(*fake.journal), journal_before);
}

TEST(PrimaryDisplayExclusive, DisplayChangeReDisablesAnOrdinaryBaselineMonitor) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({
    {L"virtual", 0, 0},
    {L"physical-left", -1920, 0},
    {L"physical-primary", 1920, 0},
  });

  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
}

TEST(PrimaryDisplayExclusive, DisconnectRestoresWhenAnOrdinaryMonitorReactivatesFirst) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({
    {L"virtual", 0, 0},
    {L"physical-left", -1920, 0},
    {L"physical-primary", 1920, 0},
  });

  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, DisplayChangeCreatesRecoveryBaselineForAHeadlessSession) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.catalog = make_snapshot({{L"virtual", 0, 0}, {L"new-monitor", 1920, 0}});
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_FALSE(fake.journal);

  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"new-monitor", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  ASSERT_TRUE(fake.journal);

  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"new-monitor", 1920, 0}});
}

TEST(PrimaryDisplayExclusive, DisplayChangeDisablesAndLaterRestoresANewOrdinaryOutput) {
  fake_io_t fake;
  fake.catalog = make_snapshot({
    {L"physical-left", -1920, 120},
    {L"physical-primary", 0, 0},
    {L"virtual", 1920, -200},
    {L"hotplugged-monitor", 3840, 0},
  });
  start_exclusive(fake);
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-monitor", 1920, 0}});
  manager_t manager(fake.io());

  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore);
  EXPECT_NE(
    std::ranges::find(fake.journal->pending_restore->device_paths, L"hotplugged-monitor"),
    fake.journal->pending_restore->device_paths.end()
  );

  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"hotplugged-monitor", 1920, 0},
                                   {L"virtual", 3840, 0},
                                 });
}

TEST(PrimaryDisplayExclusive, DisplayChangeKeepsANewApprovedArOutputAndExcludesItFromCursorBounds) {
  fake_io_t fake;
  fake.catalog = make_snapshot({
    {L"physical-left", -1920, 120},
    {L"physical-primary", 0, 0},
    {L"virtual", 1920, -200},
    {L"hotplugged-ar", 3840, 0},
  });
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  std::vector<std::optional<cursor_bounds_t>> clips;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    clips.push_back(bounds);
    return true;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_FALSE(clips.empty());
  EXPECT_FALSE(clips.back());
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});

  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});
  ASSERT_FALSE(clips.empty());
  EXPECT_EQ(clips.back(), (cursor_bounds_t {0, 0, 1920, 1080}));
  ASSERT_TRUE(fake.journal);
  EXPECT_NE(
    std::ranges::find(fake.journal->exclusive_preserved, L"hotplugged-ar"),
    fake.journal->exclusive_preserved.end()
  );

  // Losing the only preserved output releases ClipCursor, while the exclusive session remains
  // alive so a later display notification can still be reconciled.
  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = FALSE;
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  EXPECT_FALSE(clips.back());

  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = TRUE;
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});
  EXPECT_EQ(clips.back(), (cursor_bounds_t {0, 0, 1920, 1080}));
  ASSERT_TRUE(manager.restore(L"virtual"));
}

TEST(PrimaryDisplayExclusive, DisplayChangeReclassifiesAFormerlyDisconnectedHotplug) {
  fake_io_t fake;
  fake.catalog = make_snapshot({
    {L"physical-left", -1920, 120},
    {L"physical-primary", 0, 0},
    {L"virtual", 1920, -200},
    {L"hotplugged-ar", 3840, 0},
    {L"hotplugged-monitor", 5760, 0},
  });
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));

  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});

  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = FALSE;
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-monitor", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  ASSERT_TRUE(fake.journal && fake.journal->pending_restore && fake.journal->exclusive_topology);
  EXPECT_EQ(std::ranges::count(fake.journal->exclusive_preserved, L"hotplugged-ar"), 0);
  EXPECT_EQ(std::ranges::count(fake.journal->exclusive_topology->device_paths, L"hotplugged-ar"), 0);
  EXPECT_EQ(std::ranges::count(fake.journal->pending_restore->device_paths, L"hotplugged-ar"), 0);
  EXPECT_EQ(std::ranges::count(fake.journal->pending_restore->device_paths, L"hotplugged-monitor"), 1);

  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = TRUE;
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"hotplugged-ar", -1920, 0}});

  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = FALSE;
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"hotplugged-monitor", 1920, 0},
                                   {L"virtual", 3840, 0},
                                 });
}

TEST(PrimaryDisplayExclusive, DisconnectMergesANewOutputAfterApprovedArUnplugs) {
  fake_io_t fake;
  fake.catalog = make_snapshot({
    {L"physical-left", -1920, 120},
    {L"physical-primary", 0, 0},
    {L"virtual", 1920, -200},
    {L"hotplugged-ar", 3840, 0},
    {L"hotplugged-monitor", 5760, 0},
  });
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));

  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = FALSE;
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-monitor", 1920, 0}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {
                                   {L"physical-left", -1920, 120},
                                   {L"physical-primary", 0, 0},
                                   {L"hotplugged-monitor", 1920, 0},
                                   {L"virtual", 3840, 0},
                                 });
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusive, DisconnectRetiresAnUnavailableApprovedHotplugWithoutNotification) {
  fake_io_t fake;
  fake.catalog = make_snapshot({
    {L"physical-left", -1920, 120},
    {L"physical-primary", 0, 0},
    {L"virtual", 1920, -200},
    {L"hotplugged-ar", 3840, 0},
  });
  fake.preserved_exclusive.insert(L"hotplugged-ar");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"hotplugged-ar", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));

  fake.catalog.paths[named_index(fake.catalog, L"hotplugged-ar")].targetInfo.targetAvailable = FALSE;
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
  EXPECT_FALSE(fake.journal);
}
