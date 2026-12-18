/**
 * @file tests/unit/test_primary_display_monitor_replacement.cpp
 * @brief Primary-display transactions where the virtual display replaces a monitor.
 */
#include "test_primary_display_support.h"

namespace {
  void monitor_baseline(fake_io_t &fake, bool primary) {
    layout_t physical;
    if (primary) {
      physical = {{L"monitor", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}};
    } else {
      physical = {{L"other", 0, 0}, {L"monitor", 1920, 0}, {L"left", -1920, 0}};
    }
    fake.current = make_snapshot(physical);
    set_display_mode(fake.current, L"monitor", 2560, 1440, 165);
    auto added = physical;
    added.push_back({L"virtual", 4480, 0});
    fake.catalog = make_snapshot(added);
    set_display_mode(fake.catalog, L"monitor", 2560, 1440, 165);
    set_display_mode(fake.catalog, L"virtual", 2560, 1440, 165);
  }

  void secondary_tv_baseline(fake_io_t &fake) {
    const layout_t physical {{L"UltraGear", 0, 0}, {L"TV", -3840, 0}};
    fake.current = make_snapshot(physical);
    set_display_mode(fake.current, L"UltraGear", 5120, 2160, 165);
    set_display_mode(fake.current, L"TV", 3840, 2160, 120);
    auto &color = *fake.current.colors[named_index(fake.current, L"TV")];
    color.hdr_user_enabled = color.advanced_color_active = true;
    color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
    color.bits_per_color_channel = 12;
    fake.catalog = make_snapshot({{L"UltraGear", 0, 0}, {L"TV", -3840, 0}, {L"virtual", 5120, 0}});
    set_display_mode(fake.catalog, L"UltraGear", 5120, 2160, 165);
    set_display_mode(fake.catalog, L"TV", 3840, 2160, 120);
    set_display_mode(fake.catalog, L"virtual", 3840, 2160, 120);
    fake.catalog.colors[named_index(fake.catalog, L"TV")] = color;
  }

  void secondary_tv_inactive_after_add(fake_io_t &fake, bool native_source = true) {
    fake.current = make_snapshot({{L"UltraGear", 0, 0}, {L"virtual", 5120, 0}});
    set_display_mode(fake.current, L"UltraGear", 5120, 2160, 165);
    set_display_mode(fake.current, L"virtual", native_source ? 3840 : 1920, native_source ? 2160 : 1080, native_source ? 120 : 60);
  }
}  // namespace

// The physical sink is parked up and to the right of the desktop, sharing one pixel of edge with
// it: a 1440-line sink beside a desktop whose right edge is 4480 sits at (4480, -1439).
TEST(PrimaryDisplayMonitorReplacement, PrimaryMonitorKeepsOtherDesktopOutputsAndNativeRaster) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  std::vector<std::optional<cursor_bounds_t>> clips;
  auto io = fake.io();
  io.cursor_clip = [&](std::wstring_view, auto bounds) {
    clips.push_back(bounds);
    return true;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"monitor", 4480, -1439}});
  EXPECT_TRUE(std::ranges::all_of(clips, [](auto bounds) {
    return !bounds;
  }));
  const auto &path = fake.current.paths[named_index(fake.current, L"virtual")];
  EXPECT_EQ(fake.current.modes[path.sourceInfo.sourceModeInfoIdx].sourceMode.width, 2560u);
  EXPECT_EQ(fake.current.modes[path.sourceInfo.sourceModeInfoIdx].sourceMode.height, 1440u);
  EXPECT_EQ(path.targetInfo.refreshRate.Numerator, 165u);
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"monitor", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"virtual", 4480, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, SecondaryMonitorDoesNotStealThePhysicalPrimary) {
  fake_io_t fake;
  monitor_baseline(fake, false);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 1920, 0}, {L"other", 0, 0}, {L"left", -1920, 0}, {L"monitor", 4480, -1439}});
  const auto encoded = serialize(*fake.journal);
  ASSERT_FALSE(encoded.empty());
  auto roundtrip = deserialize(encoded);
  ASSERT_TRUE(roundtrip);
  EXPECT_TRUE(roundtrip->monitor_replacement);
  EXPECT_EQ(nlohmann::json::parse(encoded)["version"], 5);
  fake.journal = *roundtrip;
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"other", 0, 0}, {L"monitor", 1920, 0}, {L"left", -1920, 0}, {L"virtual", 4480, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, ReadOnlyVerificationAcceptsCommittedPrimaryAndSecondaryReplacement) {
  for (const bool primary : {false, true}) {
    SCOPED_TRACE(primary);
    fake_io_t fake;
    monitor_baseline(fake, primary);
    manager_t manager(fake.io());
    ASSERT_TRUE(manager.prepare(true, L"monitor", true));
    fake.current = fake.catalog;
    ASSERT_TRUE(manager.bind_pending(L"virtual"));
    ASSERT_TRUE(manager.promote(L"virtual", true));

    fake.events.clear();
    EXPECT_TRUE(manager.verify_local_monitor_replacement(L"virtual", L"monitor"));
    EXPECT_EQ(fake.events, (std::vector<std::string> {"load", "query"}));

    // Compare the read-only proof with re-promoting the very same replacement layout.
    fake.events.clear();
    ASSERT_TRUE(manager.promote(L"virtual", true));
    EXPECT_EQ(std::ranges::count(fake.events, "save"), 1);
    EXPECT_GT(std::ranges::count(fake.events, "query"), 1);
  }
}

TEST(PrimaryDisplayMonitorReplacement, ReadOnlyVerificationRejectsTopologyOrColorDrift) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  const auto committed = fake.current;
  const auto source = named_index(committed, L"virtual");
  const auto other = named_index(committed, L"other");
  const auto sink = named_index(committed, L"monitor");
  const auto verify_rejected = [&]() {
    fake.events.clear();
    EXPECT_FALSE(manager.verify_local_monitor_replacement(L"virtual", L"monitor"));
    EXPECT_EQ(fake.events, (std::vector<std::string> {"load", "query"}));
    fake.current = committed;
  };

  // A different origin owner can leave the sink and both display modes intact.
  std::swap(fake.current.modes[committed.paths[source].sourceInfo.sourceModeInfoIdx].sourceMode.position, fake.current.modes[committed.paths[other].sourceInfo.sourceModeInfoIdx].sourceMode.position);
  verify_rejected();

  fake.current.paths[sink].targetInfo.refreshRate = {120, 1};
  verify_rejected();

  auto &live_source_color = *fake.current.colors[source];
  live_source_color.hdr_user_enabled = live_source_color.advanced_color_active = true;
  live_source_color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  verify_rejected();

  fake.failed_queries.insert(fake.query_count + 1);
  verify_rejected();

  // Equality of two unknown values cannot qualify the live color contract.
  fake.journal->exclusive_topology->colors[source].reset();
  fake.current.colors[source].reset();
  verify_rejected();
}

TEST(PrimaryDisplayMonitorReplacement, ReadOnlyVerificationRejectsUncommittedOrDifferentOwnership) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  const auto verify_rejected = [&](std::wstring_view source, std::wstring_view sink) {
    fake.events.clear();
    EXPECT_FALSE(manager.verify_local_monitor_replacement(source, sink));
    EXPECT_EQ(fake.events, (std::vector<std::string> {"load"}));
  };

  verify_rejected(L"virtual", L"monitor");
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  verify_rejected(L"virtual", L"monitor");
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  verify_rejected(L"virtual", L"monitor");
  ASSERT_TRUE(manager.promote(L"virtual", true));

  verify_rejected(L"other", L"monitor");
  verify_rejected(L"virtual", L"other");

  ASSERT_TRUE(fake.journal);
  fake.journal->pending_restore = fake.current;
  verify_rejected(L"virtual", L"monitor");
}

TEST(PrimaryDisplayMonitorReplacement, ConnectedInactiveSecondary4kTvUsesRecordedNativeModeAndKeepsThe5120Primary) {
  fake_io_t fake;
  secondary_tv_baseline(fake);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"TV", true));
  secondary_tv_inactive_after_add(fake);
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", -3840, 0}, {L"UltraGear", 0, 0}, {L"TV", 5120, -2159}});
  const auto tv = named_index(fake.current, L"TV");
  const auto &tv_path = fake.current.paths[tv];
  EXPECT_EQ(fake.current.modes[tv_path.sourceInfo.sourceModeInfoIdx].sourceMode.width, 3840u);
  EXPECT_EQ(fake.current.modes[tv_path.sourceInfo.sourceModeInfoIdx].sourceMode.height, 2160u);
  EXPECT_EQ(tv_path.targetInfo.refreshRate.Numerator, 120u);
  ASSERT_TRUE(fake.current.colors[tv]);
  EXPECT_TRUE(fake.current.colors[tv]->hdr_user_enabled);
  EXPECT_TRUE(fake.current.colors[tv]->advanced_color_active);
  EXPECT_EQ(fake.current.colors[tv]->bits_per_color_channel, 12u);
  const auto &primary = fake.current.paths[named_index(fake.current, L"UltraGear")];
  EXPECT_EQ(fake.current.modes[primary.sourceInfo.sourceModeInfoIdx].sourceMode.width, 5120u);
  EXPECT_EQ(primary.targetInfo.refreshRate.Numerator, 165u);
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"TV", -3840, 0}, {L"UltraGear", 0, 0}, {L"virtual", 5120, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, InactiveTvRecoveryPreservesConvergedSourceHdrInsteadOfThePriorSdrJournal) {
  fake_io_t fake;
  secondary_tv_baseline(fake);
  const auto primary_color = *fake.current.colors[named_index(fake.current, L"UltraGear")];
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"TV", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  const auto &prior = *fake.journal->exclusive_topology;
  ASSERT_FALSE(prior.colors[named_index(prior, L"virtual")]->hdr_user_enabled);

  // An HDR toggle can deactivate the TV and reload the private source's old mode. The color
  // callback repairs that exact source to native HDR before the owner reconciles the topology.
  fake.current = make_snapshot({{L"UltraGear", 0, 0}, {L"virtual", -3840, 0}});
  set_display_mode(fake.current, L"UltraGear", 5120, 2160, 165);
  set_display_mode(fake.current, L"virtual", 3840, 2160, 120);
  fake.current.colors[named_index(fake.current, L"UltraGear")] = primary_color;
  auto &source_color = *fake.current.colors[named_index(fake.current, L"virtual")];
  source_color.hdr_user_enabled = source_color.advanced_color_active = true;
  source_color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  source_color.bits_per_color_channel = 10;
  // Exercise explicit color restoration too: a topology apply may reset every output to SDR.
  fake.reset_colors_on_apply = true;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", -3840, 0}, {L"UltraGear", 0, 0}, {L"TV", 5120, -2159}});
  for (const auto identity : {L"virtual", L"TV", L"UltraGear"}) {
    SCOPED_TRACE(identity);
    const auto index = named_index(fake.current, identity);
    const auto &path = fake.current.paths[index];
    const auto &mode = fake.current.modes[path.sourceInfo.sourceModeInfoIdx].sourceMode;
    const bool primary = std::wstring_view(identity) == L"UltraGear";
    EXPECT_EQ(mode.width, primary ? 5120u : 3840u);
    EXPECT_EQ(mode.height, 2160u);
    EXPECT_EQ(path.targetInfo.refreshRate.Numerator, primary ? 165u : 120u);
    EXPECT_EQ(path.targetInfo.refreshRate.Denominator, 1u);
    ASSERT_TRUE(fake.current.colors[index]);
    const auto &color = *fake.current.colors[index];
    EXPECT_EQ(color.hdr_user_enabled, !primary);
    EXPECT_FALSE(color.wcg_user_enabled);
    EXPECT_EQ(color.advanced_color_active, !primary);
    EXPECT_EQ(color.active_mode, primary ? DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR : DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR);
    // Link bit depth is reported by the driver, not set by the Advanced Color API. Keep the
    // ordinary SDR fixture at its native 8-bit baseline rather than inventing a 10-bit restore.
    EXPECT_EQ(color.bits_per_color_channel, primary ? primary_color.bits_per_color_channel : std::wstring_view(identity) == L"TV" ? 12u : 10u);
  }
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  const auto &converged = *fake.journal->exclusive_topology;
  EXPECT_TRUE(converged.colors[named_index(converged, L"virtual")]->hdr_user_enabled);
}

TEST(PrimaryDisplayMonitorReplacement, InactiveSecondaryTvWithoutConnectedRouteCannotApplyReplacement) {
  fake_io_t fake;
  secondary_tv_baseline(fake);
  auto io = fake.io();
  const auto query_all = io.query_all;
  io.query_all = [query_all]() -> std::optional<snapshot_t> {
    auto available = query_all();
    if (available) {
      for (size_t i = 0; i < available->paths.size(); ++i) {
        if (available->device_paths[i] == L"TV") {
          available->paths[i].targetInfo.targetAvailable = FALSE;
        }
      }
    }
    return available;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true, L"TV", true));
  secondary_tv_inactive_after_add(fake);
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.events.clear();
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  ASSERT_TRUE(fake.journal && fake.journal->original_topology);
  EXPECT_EQ(fake.journal->local_sink, L"TV");
  expect_positions(fake.current, {{L"UltraGear", 0, 0}, {L"virtual", 5120, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, AmbiguousInactiveTvTargetCannotApplyReplacement) {
  fake_io_t fake;
  secondary_tv_baseline(fake);
  auto io = fake.io();
  const auto query_all = io.query_all;
  io.query_all = [query_all]() -> std::optional<snapshot_t> {
    auto available = query_all();
    if (available) {
      const auto index = named_index(*available, L"TV");
      auto duplicate = available->paths[index];
      duplicate.targetInfo.id += 42;
      duplicate.sourceInfo.id += 42;
      available->paths.push_back(duplicate);
      available->device_paths.push_back(L"TV");
      available->colors.push_back(std::nullopt);
    }
    return available;
  };
  manager_t manager(io);
  ASSERT_TRUE(manager.prepare(true, L"TV", true));
  secondary_tv_inactive_after_add(fake);
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.events.clear();
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplayMonitorReplacement, InactiveTvRecoveryStillRequiresTheBootstrappedNativeSourceRaster) {
  fake_io_t fake;
  secondary_tv_baseline(fake);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"TV", true));
  secondary_tv_inactive_after_add(fake, false);
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.events.clear();
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
  expect_positions(fake.current, {{L"UltraGear", 0, 0}, {L"virtual", 5120, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, PauseResumeReplacesTheSameSecondaryWithoutRemovingNeighbors) {
  fake_io_t fake;
  monitor_baseline(fake, false);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained, L"monitor"));
  expect_positions(fake.current, {{L"other", 0, 0}, {L"monitor", 1920, 0}, {L"left", -1920, 0}});
  ASSERT_TRUE(retained);
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal && fake.journal->monitor_replacement);
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 1920, 0}, {L"other", 0, 0}, {L"left", -1920, 0}, {L"monitor", 4480, -1439}});
}

TEST(PrimaryDisplayMonitorReplacement, ReconcileRetainsOtherMonitorModeColorAndUserPosition) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  const auto other = named_index(fake.current, L"other");
  fake.current.modes[fake.current.paths[other].sourceInfo.sourceModeInfoIdx].sourceMode.position.y = 300;
  set_display_mode(fake.current, L"other", 1920, 1200, 144);
  auto &color = *fake.current.colors[other];
  color.bits_per_color_channel = 10;
  const auto expected_color = color;
  ASSERT_TRUE(manager.reconcile_active_exclusive(L"virtual"));
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"monitor", 0, 0}, {L"other", 2560, 300}, {L"left", -1920, 0}, {L"virtual", 4480, 300}});
  const auto restored = named_index(fake.current, L"other");
  EXPECT_EQ(fake.current.modes[fake.current.paths[restored].sourceInfo.sourceModeInfoIdx].sourceMode.height, 1200u);
  EXPECT_EQ(fake.current.colors[restored]->bits_per_color_channel, expected_color.bits_per_color_channel);
}

TEST(PrimaryDisplayMonitorReplacement, FailedJournalWriteCannotParkAnyOutput) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.save_ok = false;
  fake.events.clear();
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_EQ(std::ranges::count(fake.events, "apply"), 0);
}

TEST(PrimaryDisplayMonitorReplacement, FailedApplyRestoresOriginalSinkInsteadOfAppendedSource) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.ignore_apply = true;
  fake.apply_ok = false;
  EXPECT_FALSE(manager.promote(L"virtual", true));
  ASSERT_TRUE(fake.journal && fake.journal->exclusive_topology);
  fake.ignore_apply = false;
  fake.apply_ok = true;
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"monitor", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"virtual", 4480, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, StartupAfterSaveBeforeApplyPreservesSecondaryMonitorBaseline) {
  fake_io_t fake;
  monitor_baseline(fake, false);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.ignore_apply = true;
  EXPECT_FALSE(manager.promote(L"virtual", true));
  const auto durable = deserialize(serialize(*fake.journal));
  ASSERT_TRUE(durable);
  fake.journal = *durable;
  fake.ignore_apply = false;
  manager_t recovered(fake.io());
  ASSERT_TRUE(recovered.recover_inactive_exclusive());
  expect_positions(fake.current, {{L"other", 0, 0}, {L"monitor", 1920, 0}, {L"left", -1920, 0}, {L"virtual", 4480, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, RetryAfterUnappliedPromotionDoesNotAdoptTheAddPosition) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.ignore_apply = true;
  EXPECT_FALSE(manager.promote(L"virtual", true));
  fake.ignore_apply = false;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"monitor", 4480, -1439}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  expect_positions(fake.current, {{L"monitor", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"virtual", 4480, 0}});
}

TEST(PrimaryDisplayMonitorReplacement, GrowingSinkRestoresWithoutOverlapEvenWithAnUpperBridge) {
  fake_io_t fake;
  const layout_t physical {{L"monitor", 0, 0}, {L"other", 2560, 0}, {L"above", 0, -1080}};
  fake.current = make_snapshot(physical);
  set_display_mode(fake.current, L"monitor", 2560, 1440, 165);
  set_display_mode(fake.current, L"above", 4480, 1080, 60);
  auto added = physical;
  added.push_back({L"virtual", 4480, 0});
  fake.catalog = make_snapshot(added);
  set_display_mode(fake.catalog, L"monitor", 2560, 1440, 165);
  set_display_mode(fake.catalog, L"above", 4480, 1080, 60);
  set_display_mode(fake.catalog, L"virtual", 2560, 1440, 165);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  set_display_mode(fake.current, L"monitor", 3840, 1440, 165);
  ASSERT_TRUE(manager.restore(L"virtual"));
  for (size_t i = 0; i < fake.current.paths.size(); ++i) {
    const auto &a = fake.current.modes[fake.current.paths[i].sourceInfo.sourceModeInfoIdx].sourceMode;
    for (size_t j = 0; j < i; ++j) {
      const auto &b = fake.current.modes[fake.current.paths[j].sourceInfo.sourceModeInfoIdx].sourceMode;
      const bool overlap = static_cast<std::int64_t>(a.position.x) < static_cast<std::int64_t>(b.position.x) + b.width &&
                           static_cast<std::int64_t>(b.position.x) < static_cast<std::int64_t>(a.position.x) + a.width &&
                           static_cast<std::int64_t>(a.position.y) < static_cast<std::int64_t>(b.position.y) + b.height &&
                           static_cast<std::int64_t>(b.position.y) < static_cast<std::int64_t>(a.position.y) + a.height;
      EXPECT_FALSE(overlap);
    }
  }
  const auto index = named_index(fake.current, L"monitor");
  EXPECT_EQ(fake.current.modes[fake.current.paths[index].sourceInfo.sourceModeInfoIdx].sourceMode.width, 3840u);
}

TEST(PrimaryDisplayMonitorReplacement, PausedSourceReactivationCanDetachAfterSelectedSinkUnplugs) {
  fake_io_t fake;
  monitor_baseline(fake, false);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  platf::primary_display::retained_display_ptr retained;
  ASSERT_TRUE(manager.pause(L"virtual", retained, L"monitor"));
  fake.current = make_snapshot({{L"other", 0, 0}, {L"left", -1920, 0}, {L"virtual", 1920, 0}});
  set_display_mode(fake.current, L"virtual", 2560, 1440, 165);
  fake.available_override = fake.current;
  ASSERT_TRUE(manager.pause(L"virtual", retained, L"monitor"));
  expect_positions(fake.current, {{L"other", 0, 0}, {L"left", -1920, 0}});
  EXPECT_FALSE(fake.journal);
  EXPECT_TRUE(manager.pause(L"virtual", retained, L"monitor"));
  // Returning the same monitor resumes replacement policy rather than becoming an exclusive
  // two-output AR session after the unplug rollback.
  monitor_baseline(fake, false);
  fake.available_override.reset();
  ASSERT_TRUE(manager.reactivate(retained, true));
  ASSERT_TRUE(fake.journal && fake.journal->monitor_replacement);
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 1920, 0}, {L"other", 0, 0}, {L"left", -1920, 0}, {L"monitor", 4480, -1439}});
}

TEST(PrimaryDisplayMonitorReplacement, RestoreFinishesWhenNoPhysicalOutputRemains) {
  fake_io_t fake;
  fake.current = make_snapshot({{L"monitor", 0, 0}});
  set_display_mode(fake.current, L"monitor", 2560, 1440, 165);
  fake.catalog = make_snapshot({{L"monitor", 0, 0}, {L"virtual", 2560, 0}});
  set_display_mode(fake.catalog, L"monitor", 2560, 1440, 165);
  set_display_mode(fake.catalog, L"virtual", 2560, 1440, 165);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  ASSERT_TRUE(manager.promote(L"virtual", true));
  ASSERT_TRUE(fake.journal);
  // The only monitor is unplugged while its 3D desktop is live: nothing physical is left.
  fake.current = make_snapshot({{L"virtual", 0, 0}});
  set_display_mode(fake.current, L"virtual", 2560, 1440, 165);
  fake.available_override = fake.current;
  EXPECT_TRUE(manager.restore(L"virtual"));
  EXPECT_FALSE(fake.journal);
}

TEST(PrimaryDisplayMonitorReplacement, FailedApplyThenNeighborModeHdrAndHotplugCannotAuthorizeTheAddPosition) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.ignore_apply = true;
  EXPECT_FALSE(manager.promote(L"virtual", true));
  fake.ignore_apply = false;
  fake.current = make_snapshot({{L"monitor", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"virtual", 4480, 0}, {L"hotplug", 0, -1080}});
  set_display_mode(fake.current, L"monitor", 2560, 1440, 165);
  set_display_mode(fake.current, L"virtual", 2560, 1440, 165);
  set_display_mode(fake.current, L"other", 1920, 1200, 144);
  auto &color = *fake.current.colors[named_index(fake.current, L"other")];
  color.hdr_user_enabled = color.advanced_color_active = true;
  color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  ASSERT_TRUE(manager.promote(L"virtual", true));
  expect_positions(fake.current, {{L"virtual", 0, 0}, {L"other", 2560, 0}, {L"left", -1920, 0}, {L"hotplug", 0, -1080}, {L"monitor", 4480, -1439}});
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"other")]->hdr_user_enabled);
  const auto &other = fake.current.paths[named_index(fake.current, L"other")];
  EXPECT_EQ(other.targetInfo.refreshRate.Numerator, 144u);
  EXPECT_EQ(fake.current.paths.size(), 5u);
}

TEST(PrimaryDisplayMonitorReplacement, FailedColorSetupKeepsRecordedHdrIntentForRecovery) {
  fake_io_t fake;
  monitor_baseline(fake, true);
  for (auto *snapshot : {&fake.current, &fake.catalog}) {
    auto &color = *snapshot->colors[named_index(*snapshot, L"other")];
    color.hdr_user_enabled = color.advanced_color_active = true;
    color.active_mode = DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
  }
  manager_t manager(fake.io());
  ASSERT_TRUE(manager.prepare(true, L"monitor", true));
  fake.current = fake.catalog;
  ASSERT_TRUE(manager.bind_pending(L"virtual"));
  fake.reset_colors_on_apply = true;
  fake.color_set_ok = false;
  EXPECT_FALSE(manager.promote(L"virtual", true));
  EXPECT_FALSE(fake.current.colors[named_index(fake.current, L"other")]->hdr_user_enabled);
  fake.color_set_ok = true;
  ASSERT_TRUE(manager.restore(L"virtual"));
  EXPECT_TRUE(fake.current.colors[named_index(fake.current, L"other")]->hdr_user_enabled);
  EXPECT_FALSE(fake.journal);
}
