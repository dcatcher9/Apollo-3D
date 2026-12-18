/**
 * @file tests/unit/test_primary_display_local_and_cursor.cpp
 * @brief Primary-display transactions of a local exclusive session, and the cursor an exclusive session keeps.
 */
#include "test_primary_display_support.h"

TEST(PrimaryDisplayLocalExclusive, PauseDoesNotUseRemotePhysicalDriverReapply) {
  physical_restore_probe_t fake;
  fake.display.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto initial_applies = fake.ordinary_applies;
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_EQ(fake.physical_restore_applies, 0u);
  EXPECT_GT(fake.ordinary_applies, initial_applies);
  expect_positions(fake.display.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.display.journal);
}

TEST(PrimaryDisplayLocalExclusive, PauseRetainsSelectedSinkAndItsCurrentHardwareMode) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto sink = named_index(fake.current, L"physical-left");
  fake.current.modes[fake.current.paths[sink].sourceInfo.sourceModeInfoIdx].sourceMode.width = 2560;
  fake.current.colors[sink]->hdr_user_enabled = true;
  fake.current.colors[sink]->advanced_color_active = true;
  fake.current.colors[sink]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-left", -2560, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.is_local_exclusive(L"virtual"));
  ASSERT_TRUE(fake.journal);
  EXPECT_EQ(fake.journal->local_sink, L"physical-left");
  EXPECT_EQ(fake.journal->exclusive_preserved, (std::vector<std::wstring> {L"physical-left"}));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -2560, 0}});
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-left")]->hdr_user_enabled);
}

TEST(PrimaryDisplayLocalExclusive, ResumeRetryAcceptsTheRecordedSinkSpelledInAnotherCase) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal);
  // Windows does not keep a monitor path's case stable between its APIs.
  fake.journal->local_sink = L"PHYSICAL-LEFT";
  EXPECT_TRUE(manager.reactivate(retained, true));
}

TEST(PrimaryDisplayLocalExclusive, PauseRestoresOrdinaryMonitorWhenOnlyGlassesRemainActive) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"physical-left", 0, 0}});
  set_display_mode(fake.current, L"physical-left", 2560, 1080, 120);
  platf::primary_display::retained_display_ptr retained;

  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(retained);
  expect_positions(fake.current, {{L"physical-left", -2560, 120}, {L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -2560, 0}});
}

TEST(PrimaryDisplayLocalExclusive, ExtendedLocalPauseUsesCurrentPhysicalLayoutAndExplicitSink) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained, L"physical-left"));
  EXPECT_FALSE(fake.journal);
  expect_positions(fake.current, {{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}});
  // The separate extended-local rectangle owner can finish its restoration after detach.
  const auto sink = named_index(fake.current, L"physical-left");
  fake.current.modes[fake.current.paths[sink].sourceInfo.sourceModeInfoIdx].sourceMode.position.y = 300;
  ASSERT_TRUE(manager.reactivate(retained, false));
  EXPECT_FALSE(fake.journal);
  expect_positions(fake.current, {{L"physical-left", -1920, 300}, {L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  EXPECT_FALSE(manager.pause(L"virtual", retained, L"physical-primary"));
}

TEST(PrimaryDisplayLocalExclusive, MissingSinkPauseRestoresOrdinaryOutputsAndDefersLocalResume) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.catalog.paths[named_index(fake.catalog, L"physical-left")].targetInfo.targetAvailable = FALSE;
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  EXPECT_FALSE(manager.reactivate(retained, true));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
}

TEST(PrimaryDisplayLocalExclusive, ExtendedPauseDetachesSourceAfterItsPhysicalSinkDisappears) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  fake.catalog.paths[named_index(fake.catalog, L"physical-left")].targetInfo.targetAvailable = FALSE;
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained, L"physical-left"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
  EXPECT_FALSE(manager.reactivate(retained, false));
}

TEST(PrimaryDisplayLocalExclusive, SoleVirtualOutputDoesNotResumeWithoutItsRetainedSink) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  fake.current = make_snapshot({{L"physical-left", 0, 0}, {L"virtual", 1920, 0}});
  fake.catalog = fake.current;
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.catalog.paths[0].targetInfo.targetAvailable = FALSE;
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  EXPECT_FALSE(fake.journal);
  EXPECT_FALSE(manager.reactivate(retained, true));
  expect_positions(fake.current, {{L"virtual", 0, 0}});
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"physical-left", 1920, 0}});
  fake.catalog.paths[0].targetInfo.targetAvailable = TRUE;
  ASSERT_TRUE(manager.reactivate(retained, true));
  EXPECT_TRUE(manager.is_local_exclusive(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
}

TEST(PrimaryDisplayRetainedCursor, CapturesBeforeClipReleaseAndRestoresAfterFinalPromotion) {
  cursor_probe_t fake;
  start_exclusive(fake.display);
  fake.cursor = POINT {227, 641};
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    if (!bounds) {
      // Model Windows moving the pointer as the previous restriction is released.
      fake.cursor = POINT {960, 540};
    }
    return true;
  };
  manager_t manager(std::move(io));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_TRUE(fake.cursor_sets.empty());
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets.front().x, 227);
  EXPECT_EQ(fake.cursor_sets.front().y, 641);
  EXPECT_EQ(fake.cursor_queries, 1u);
}

TEST(PrimaryDisplayRetainedCursor, KeepsDisplayRelativePixelsAcrossChangedDesktopOrigins) {
  cursor_probe_t fake;
  // The baseline VD starts at (1920, -200), away from the physical primary.
  fake.cursor = POINT {2057, 84};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, false));
  const auto index = named_index(fake.display.current, L"virtual");
  const auto &source = fake.display.current.modes[fake.display.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode;
  EXPECT_NE(source.position.x, 0);
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets.front().x, source.position.x + 137);
  EXPECT_EQ(fake.cursor_sets.front().y, source.position.y + 284);
}

TEST(PrimaryDisplayRetainedCursor, ClampsSavedPixelsWhenResumeSelectsASmallerSource) {
  cursor_probe_t fake;
  start_exclusive(fake.display);
  set_display_mode(fake.display.current, L"virtual", 3840, 2160, 72);
  fake.cursor = POINT {3300, 1900};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  set_display_mode(fake.display.current, L"virtual", 1280, 720, 90);
  ASSERT_TRUE(manager.promote(L"virtual", true));
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets.front().x, 1279);
  EXPECT_EQ(fake.cursor_sets.front().y, 719);
}

TEST(PrimaryDisplayRetainedCursor, DoesNotBookmarkAPointerOutsideTheExactVirtualDisplay) {
  cursor_probe_t fake;
  fake.cursor = POINT {500, 600};  // Physical primary, not the VD at (1920, -200).
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  manager.restore_retained_cursor(retained);
  EXPECT_TRUE(fake.cursor_sets.empty());
  EXPECT_EQ(fake.cursor_queries, 1u);
}

TEST(PrimaryDisplayRetainedCursor, FailedQueryAndFailedSetAreBestEffort) {
  cursor_probe_t unavailable;
  start_exclusive(unavailable.display);
  manager_t no_cursor(unavailable.io());
  platf::primary_display::retained_display_ptr without_bookmark;
  ASSERT_TRUE(no_cursor.pause(L"virtual", without_bookmark));
  ASSERT_TRUE(no_cursor.reactivate(without_bookmark, true));
  ASSERT_TRUE(no_cursor.promote(L"virtual", true));
  no_cursor.restore_retained_cursor(without_bookmark);
  EXPECT_TRUE(unavailable.cursor_sets.empty());

  cursor_probe_t fake;
  start_exclusive(fake.display);
  fake.cursor = POINT {44, 55};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.display.failed_queries.insert(fake.display.query_count + 1);
  EXPECT_NO_THROW(manager.restore_retained_cursor(retained));
  EXPECT_TRUE(fake.cursor_sets.empty());
  fake.cursor_set_ok = false;
  EXPECT_NO_THROW(manager.restore_retained_cursor(retained));
  EXPECT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.display.current.device_paths.front(), L"virtual");
}

TEST(PrimaryDisplayRetainedCursor, FailedPauseAndResumeRollbackKeepTheOriginalBookmark) {
  cursor_probe_t fake;
  start_exclusive(fake.display);
  fake.cursor = POINT {444, 555};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  fake.display.apply_ok = false;
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(retained);
  fake.cursor = POINT {15, 25};
  fake.display.apply_ok = true;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  // A failed resume rolls back through pause with the same retained metadata.
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets.front().x, 444);
  EXPECT_EQ(fake.cursor_sets.front().y, 555);
  EXPECT_EQ(fake.cursor_queries, 1u);
}

TEST(PrimaryDisplayRetainedCursor, InitialTopologyQueryFailureCannotReleaseClipBeforeBookmark) {
  cursor_probe_t fake;
  start_exclusive(fake.display);
  fake.cursor = POINT {444, 555};
  unsigned releases = 0;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    if (!bounds) {
      ++releases;
      fake.cursor = POINT {960, 540};
    }
    return true;
  };
  manager_t manager(std::move(io));
  platf::primary_display::retained_display_ptr retained;
  fake.display.failed_queries.insert(fake.display.query_count + 1);
  EXPECT_FALSE(manager.pause(L"virtual", retained));
  EXPECT_FALSE(retained);
  EXPECT_EQ(releases, 0u);
  EXPECT_EQ(fake.cursor_queries, 0u);
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  manager.restore_retained_cursor(retained);
  ASSERT_EQ(fake.cursor_sets.size(), 1u);
  EXPECT_EQ(fake.cursor_sets.front().x, 444);
  EXPECT_EQ(fake.cursor_sets.front().y, 555);
  EXPECT_EQ(fake.cursor_queries, 1u);
}

TEST(PrimaryDisplayRetainedCursor, ReusedWindowsPathNumbersCannotRestoreOntoAnotherDisplay) {
  cursor_probe_t fake;
  start_exclusive(fake.display);
  fake.cursor = POINT {123, 456};
  manager_t manager(fake.io());
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained));
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto index = named_index(fake.display.current, L"virtual");
  // Reuse the same CCD numeric IDs while replacing the stable monitor identity.
  fake.display.current.device_paths[index] = L"replacement-physical-monitor";
  manager.restore_retained_cursor(retained);
  EXPECT_TRUE(fake.cursor_sets.empty());
}

TEST(PrimaryDisplayExclusiveCursor, ClipsOnlyVerifiedTopologyAndRefreshesForResizeAndReconnect) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  std::vector<std::optional<cursor_bounds_t>> clips;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view identity, std::optional<cursor_bounds_t> bounds) {
    EXPECT_EQ(identity, L"virtual");
    fake.events.push_back(bounds ? "cursor_acquire" : "cursor_release");
    clips.push_back(bounds);
    if (bounds) {
      EXPECT_EQ(fake.current.paths.size(), 2u);
      EXPECT_EQ(fake.current.device_paths[0], L"virtual");
      EXPECT_EQ(bounds->x, 0);
      EXPECT_EQ(bounds->y, 0);
    }
    return true;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_EQ(clips.back(), (cursor_bounds_t {0, 0, 1920, 1080}));
  EXPECT_LT(std::ranges::find(fake.events, "apply"), std::ranges::find(fake.events, "cursor_acquire"));

  const auto index = named_index(fake.current, L"virtual");
  fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.width = 3840;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_EQ(clips.back(), (cursor_bounds_t {0, 0, 3840, 1080}));
  fake.events.clear();
  ASSERT_TRUE(manager.restore(L"virtual"));
  ASSERT_FALSE(fake.events.empty());
  EXPECT_EQ(fake.events.front(), "cursor_release");
  EXPECT_FALSE(clips.back());
  ASSERT_TRUE(manager.promote(L"virtual", true));
  EXPECT_TRUE(clips.back());
}

TEST(PrimaryDisplayExclusiveCursor, SoleVirtualOutputDoesNotAcquireGlobalClip) {
  fake_io_t fake;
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
  EXPECT_EQ(fake.current.paths.size(), 1u);
  ASSERT_EQ(clips.size(), 1u);
  EXPECT_FALSE(clips.back());
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_FALSE(clips.back());
}

TEST(PrimaryDisplayLocalExclusive, SavesExactSinkPolicyAndRejectsUnapprovedTargets) {
  fake_io_t fake;
  fake.preserved_exclusive = {L"physical-left", L"physical-primary"};
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(fake.journal);
  EXPECT_EQ(fake.journal->local_sink, L"physical-left");
  EXPECT_EQ(fake.journal->exclusive_preserved, (std::vector<std::wstring> {L"physical-left"}));
  const auto decoded = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->local_sink, L"physical-left");
  auto malformed = nlohmann::json::parse(serialize(*fake.journal));
  malformed["local_sink"] = "other-output";
  EXPECT_FALSE(deserialize(malformed.dump()));
  fake.journal.reset();
  fake.preserved_exclusive.clear();
  EXPECT_FALSE(manager.prepare(true, L"physical-left"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, PromotesSourceAndConfinesCursorWithOnlySelectedSinkActive) {
  fake_io_t fake;
  fake.preserved_exclusive = {L"physical-left", L"physical-primary"};
  std::optional<cursor_bounds_t> clip;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    clip = bounds;
    return true;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  EXPECT_TRUE(manager.is_local_exclusive(L"virtual"));
  EXPECT_FALSE(manager.is_local_exclusive(L"other-source"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
  EXPECT_EQ(clip, (cursor_bounds_t {0, 0, 1920, 1080}));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, baseline);
  EXPECT_FALSE(clip);
}

TEST(PrimaryDisplayLocalExclusive, ReconcileAdoptsHardwareModeColorAndRestoresSinkPosition) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto sink = named_index(fake.current, L"physical-left");
  auto &source = fake.current.modes[fake.current.paths[sink].sourceInfo.sourceModeInfoIdx].sourceMode;
  source.width = 3840;
  source.position.x = -3840;
  fake.current.paths[sink].targetInfo.refreshRate = {90000, 1000};
  fake.current.colors[sink]->hdr_user_enabled = true;
  fake.current.colors[sink]->advanced_color_active = true;
  fake.current.colors[sink]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  const auto expected_color = *fake.current.colors[sink];
  const auto virtual_index = named_index(fake.current, L"virtual");
  fake.current.colors[virtual_index] = expected_color;
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -3840, 0}});
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"virtual")]->hdr_user_enabled);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"physical-left")]->hdr_user_enabled);
  ASSERT_TRUE(fake.journal);
  EXPECT_EQ(fake.journal->original_topology->modes[0].sourceMode.width, 1920u);
  EXPECT_FALSE(fake.journal->original_topology->colors[0]->hdr_user_enabled);
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-left", -3840, 120}, {L"physical-primary", 0, 0}, {L"virtual", 1920, -200}});
  const auto restored_sink = named_index(fake.current, L"physical-left");
  EXPECT_EQ(fake.current.paths[restored_sink].targetInfo.refreshRate.Numerator, 90000u);
  EXPECT_TRUE(fake.current.colors[restored_sink]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, UnpluggedSinkDoesNotBlockVerifiedOrdinaryDisplayRestore) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.catalog.paths[named_index(fake.catalog, L"physical-left")].targetInfo.targetAvailable = FALSE;
  fake.ignore_apply = true;
  EXPECT_FALSE(manager.restore(L"virtual"));
  EXPECT_TRUE(fake.journal);
  fake.ignore_apply = false;
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, MissingOrdinaryOutputDoesNotBlockAvailableGlassesRecovery) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.catalog.paths[named_index(fake.catalog, L"physical-primary")].targetInfo.targetAvailable = FALSE;
  EXPECT_TRUE(manager.restore(L"virtual"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, SolePrimaryGlassesCanStartAndUnplugToHeadless) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"glasses", 0, 0}});
  fake.catalog = make_snapshot({{L"glasses", 0, 0}, {L"virtual", 1920, 0}});
  fake.preserved_exclusive.insert(L"glasses");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"glasses", -1920, 0}});
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  fake.catalog.paths[0].targetInfo.targetAvailable = FALSE;
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, NewApprovedGlassesRemainDisabledUnlessTheyAreSelectedSink) {
  fake_io_t fake;
  fake.preserved_exclusive = {L"physical-left", L"new-glasses"};
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.catalog = make_snapshot({{L"physical-left", -1920, 120}, {L"physical-primary", 0, 0}, {L"virtual", 1920, -200}, {L"new-glasses", 3840, 0}});
  fake.current = make_snapshot({{L"virtual", 0, 0}, {L"physical-left", -1920, 0}, {L"new-glasses", 1920, 0}});
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -1920, 0}});
  ASSERT_TRUE(fake.journal);
  EXPECT_EQ(fake.journal->exclusive_preserved, (std::vector<std::wstring> {L"physical-left"}));
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_NE(std::ranges::find(fake.current.device_paths, L"new-glasses"), fake.current.device_paths.end());
}

TEST(PrimaryDisplayLocalExclusive, FreshAddNormalizationKeepsPreAddPhysicalBaseline) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}});
  fake.catalog = make_snapshot({{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}, {L"virtual", 3840, 0}});
  fake.preserved_exclusive.insert(L"glasses");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"virtual", 1920, 0}, {L"glasses", 3840, 0}});
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}, {L"virtual", 3840, 0}});
}

TEST(PrimaryDisplayLocalExclusive, GrowingMiddleSinkRestoresContiguousTopologyWithoutOverlap) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}, {L"physical-right", 3840, 0}, {L"virtual", 5760, 0}});
  fake.catalog = fake.current;
  fake.preserved_exclusive.insert(L"glasses");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto sink = named_index(fake.current, L"glasses");
  auto &source = fake.current.modes[fake.current.paths[sink].sourceInfo.sourceModeInfoIdx].sourceMode;
  source.width = 3840;
  source.position.x = -3840;
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}, {L"physical-right", 5760, 0}, {L"virtual", 7680, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, ShrinkingMiddleSinkClosesTheGapBeforeRestore) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}, {L"physical-right", 5760, 0}, {L"virtual", 7680, 0}});
  fake.current.modes[fake.current.paths[1].sourceInfo.sourceModeInfoIdx].sourceMode.width = 3840;
  fake.catalog = fake.current;
  fake.preserved_exclusive.insert(L"glasses");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto sink = named_index(fake.current, L"glasses");
  auto &source = fake.current.modes[fake.current.paths[sink].sourceInfo.sourceModeInfoIdx].sourceMode;
  source.width = 1920;
  source.position.x = -1920;
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}, {L"physical-right", 3840, 0}, {L"virtual", 5760, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, HardwareSbsSwitchRecoversRememberedExtendedLayout) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"lg-monitor", 0, 0}, {L"glasses", 5120, 0}});
  fake.current.modes[0].sourceMode.width = 5120;
  fake.current.modes[0].sourceMode.height = 2160;
  fake.current.colors[0]->hdr_user_enabled = true;
  fake.current.colors[0]->advanced_color_active = true;
  fake.current.colors[0]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  const auto monitor_color = *fake.current.colors[0];
  fake.preserved_exclusive.insert(L"glasses");
  std::optional<cursor_bounds_t> clip;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    clip = bounds;
    return true;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  fake.current = make_snapshot({{L"lg-monitor", 0, 0}, {L"glasses", 5120, 0}, {L"virtual", 7040, 0}});
  fake.current.modes[0].sourceMode.width = 5120;
  fake.current.modes[0].sourceMode.height = 2160;
  fake.current.colors[0] = monitor_color;
  fake.catalog = fake.current;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"glasses", -1920, 0}});

  // Captured Windows state from the physical glasses' 2D -> SBS switch: the LG
  // becomes primary, the source moves to x=5120, and the wider sink moves to 7040.
  fake.current = make_snapshot({{L"lg-monitor", 0, 0}, {L"virtual", 5120, 0}, {L"glasses", 7040, 0}});
  fake.current.modes[0].sourceMode.width = 5120;
  fake.current.modes[0].sourceMode.height = 2160;
  fake.current.colors[0] = monitor_color;
  fake.current.modes[4].sourceMode.width = 3840;
  fake.current.paths[2].targetInfo.refreshRate = {120013, 1000};
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"glasses", -3840, 0}});
  const auto sink = named_index(fake.current, L"glasses");
  EXPECT_EQ(fake.current.modes[fake.current.paths[sink].sourceInfo.sourceModeInfoIdx].sourceMode.width, 3840u);
  EXPECT_EQ(fake.current.paths[sink].targetInfo.refreshRate.Numerator, 120013u);
  EXPECT_FALSE(fake.current.colors[sink]->hdr_user_enabled);
  EXPECT_EQ(clip, (cursor_bounds_t {0, 0, 1920, 1080}));
  ASSERT_TRUE(fake.journal);
  expect_positions(*fake.journal->original_topology, {{L"lg-monitor", 0, 0}, {L"glasses", 5120, 0}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"lg-monitor", 0, 0}, {L"glasses", 5120, 0}, {L"virtual", 8960, 0}});
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"lg-monitor")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, ReassertsSourcePrimaryWhenGlassesHardwareMakesSinkPrimary) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"physical-left", 0, 0}, {L"virtual", 3840, 0}});
  fake.current.modes[0].sourceMode.width = 3840;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"physical-left", -3840, 0}});
}

TEST(PrimaryDisplayLocalExclusive, DirectPromotionDoesNotAdoptAnUnrecordedOutput) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"unrecorded-monitor", 0, 0}, {L"physical-left", 1920, 0}, {L"virtual", 3840, 0}});
  fake.events.clear();
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplayLocalExclusive, StartupRecoversHardwareModeSwitchAfterDriverRetiresSource) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"lg-monitor", 0, 0}, {L"glasses", 5120, 0}, {L"virtual", 7040, 0}});
  fake.current.modes[0].sourceMode.width = 5120;
  fake.current.modes[0].sourceMode.height = 2160;
  fake.current.colors[0]->hdr_user_enabled = true;
  fake.current.colors[0]->advanced_color_active = true;
  fake.current.colors[0]->active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  fake.catalog = fake.current;
  fake.preserved_exclusive.insert(L"glasses");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.journal = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(fake.journal);

  fake.current = make_snapshot({{L"lg-monitor", 0, 0}, {L"glasses", 7040, 0}});
  fake.current.modes[0].sourceMode.width = 5120;
  fake.current.modes[0].sourceMode.height = 2160;
  fake.current.modes[2].sourceMode.width = 3840;
  fake.current.paths[1].targetInfo.refreshRate = {120013, 1000};
  manager_t restarted(fake.io());
  fake.ignore_apply = true;
  EXPECT_FALSE(restarted.restore());
  EXPECT_TRUE(fake.journal);
  fake.ignore_apply = false;
  ASSERT_TRUE(restarted.restore());
  expect_positions(fake.current, {{L"lg-monitor", 0, 0}, {L"glasses", 5120, 0}});
  EXPECT_EQ(fake.current.paths[named_index(fake.current, L"glasses")].targetInfo.refreshRate.Numerator, 120013u);
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"lg-monitor")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, SourceAbsentRecoveryPreservesUsableUserDesktopAndCompletes) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"physical-left"));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"physical-left", 1920, 0}, {L"unrecorded-output", 5760, 0}});
  fake.current.modes[2].sourceMode.width = 3840;
  fake.events.clear();
  EXPECT_TRUE(manager.restore());
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  expect_positions(fake.current, {{L"physical-primary", 0, 0}, {L"physical-left", 1920, 0}, {L"unrecorded-output", 5760, 0}});
  EXPECT_EQ(fake.current.modes[2].sourceMode.width, 3840u);
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayLocalExclusive, GlassesUnpluggedBeforeAddDoesNotLeavePreparedRecoveryBlocked) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"physical-primary", 0, 0}, {L"glasses", 1920, 0}});
  fake.catalog = fake.current;
  fake.preserved_exclusive.insert(L"glasses");
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"glasses"));
  fake.current = make_snapshot({{L"physical-primary", 0, 0}});
  fake.catalog.paths[1].targetInfo.targetAvailable = FALSE;
  ASSERT_TRUE(manager.restore());
  expect_positions(fake.current, {{L"physical-primary", 0, 0}});
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayExclusiveCursor, PrimaryOnlyModeDoesNotAcquireAGlobalClip) {
  fake_io_t fake;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    EXPECT_FALSE(bounds);
    return true;
  };
  manager_t manager(io);
  EXPECT_TRUE(manager.promote(L"virtual", false));
  EXPECT_TRUE(manager.restore(L"virtual"));
}

TEST(PrimaryDisplayExclusiveCursor, FailedTopologyVerificationCannotAcquireClip) {
  fake_io_t fake;
  fake.ignore_apply = true;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    EXPECT_FALSE(bounds);
    return true;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  EXPECT_FALSE(manager.promote(L"virtual", true));
}

TEST(PrimaryDisplayExclusiveCursor, FailedClipAcquisitionRejectsPromotionAndReleasesTentativeOwnership) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  std::vector<bool> requested;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    requested.push_back(bounds.has_value());
    return !bounds;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(requested, (std::vector<bool> {true, false}));
  EXPECT_TRUE(fake.journal);
}

TEST(PrimaryDisplayExclusiveCursor, FailedClipReleasePreventsTopologyRestoreUntilRetry) {
  fake_io_t fake;
  fake.preserved_exclusive.insert(L"physical-left");
  bool release_ok = false;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, std::optional<cursor_bounds_t> bounds) {
    return bounds.has_value() || release_ok;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true));
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  fake.events.clear();
  EXPECT_FALSE(manager.restore(L"virtual"));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  EXPECT_TRUE(fake.journal);
  release_ok = true;
  EXPECT_TRUE(manager.restore(L"virtual"));
}
