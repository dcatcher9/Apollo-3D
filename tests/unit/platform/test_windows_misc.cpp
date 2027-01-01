/**
 * @file tests/unit/platform/test_windows_misc.cpp
 * @brief Tests for Windows platform state helpers.
 */
#include "../../tests_common.h"

#include <algorithm>
#include <array>
#include <boost/filesystem/path.hpp>
#include <boost/process/v1/child.hpp>
#include <boost/process/v1/environment.hpp>
#include <boost/process/v1/group.hpp>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
  // display.h declares the small D3DKMT function table without depending on the WDK headers.
  // Match display_base.cpp's prerequisite after boost/process has selected its Windows headers.
  typedef long NTSTATUS;
#include <src/host_sbs/resolution.h>
#include <src/platform/windows/display.h>
#include <src/platform/windows/capture_virtual_recovery.h>
#include <src/platform/windows/misc.h>
#include <src/video_depth_estimator.h>
#include <sddl.h>
#include <ShlObj.h>
#include <string>
#include <thread>
#include <vector>

namespace {
  TEST(WindowsVirtualCaptureRecoveryTest, RecoversBeforeFactoryChangeButNeverRetriesAccessDenied) {
    using namespace platf::dxgi::detail;
    EXPECT_TRUE(duplication_lost(DXGI_ERROR_ACCESS_LOST));
    EXPECT_TRUE(duplication_lost(WAIT_ABANDONED));
    EXPECT_FALSE(duplication_lost(DXGI_ERROR_ACCESS_DENIED));
    EXPECT_FALSE(duplication_lost(DXGI_ERROR_WAIT_TIMEOUT));
    EXPECT_TRUE(transient_duplicate_failure(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE));
    EXPECT_FALSE(transient_duplicate_failure(E_ACCESSDENIED));
    EXPECT_FALSE(transient_duplicate_failure(DXGI_ERROR_DEVICE_REMOVED));
  }

  TEST(WindowsVirtualCaptureRecoveryTest, RequiresOriginalSessionTargetAndColourSpace) {
    platf::dxgi::detail::virtual_capture_t original {};
    original.generation = 42;
    original.target.device_path = L"virtual-a";
    original.target.display_name = L"DISPLAY5";
    original.output.AttachedToDesktop = TRUE;
    original.output.DesktopCoordinates = {0, 0, 3840, 2160};
    EXPECT_TRUE(original.same_output(original));
    auto next = original;
    ++next.generation;
    EXPECT_FALSE(original.same_output(next));
    next = original;
    next.target.device_path = L"virtual-b";
    EXPECT_FALSE(original.same_output(next));
    next = original;
    ++next.target.adapter_id.LowPart;
    EXPECT_FALSE(original.same_output(next));
    next = original;
    next.output.ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    EXPECT_FALSE(original.same_output(next));
    next = original;
    ++next.output.DesktopCoordinates.left;
    EXPECT_FALSE(original.same_output(next));
    next = original;
    next.output.AttachedToDesktop = FALSE;
    EXPECT_FALSE(original.same_output(next));
  }

  TEST(WindowsVirtualCaptureRecoveryTest, IndirectTargetDoesNotSelectTheRenderAdapter) {
    platf::dxgi::detail::virtual_capture_t original {};
    original.capture_adapter_id = {73, 1};
    original.target.adapter_id = {9, 2};
    original.target.device_path = L"virtual-a";
    original.target.display_name = L"DISPLAY5";
    original.output.AttachedToDesktop = TRUE;
    EXPECT_TRUE(original.same_capture_adapter({73, 1}));
    EXPECT_FALSE(original.same_capture_adapter({73, 2}));
    EXPECT_FALSE(original.same_capture_adapter(original.target.adapter_id));
    EXPECT_TRUE(original.same_output(original));
    auto other = original;
    other.capture_adapter_id = original.target.adapter_id;
    EXPECT_FALSE(original.same_output(other));
    other = original;
    other.target.adapter_id = original.capture_adapter_id;
    EXPECT_FALSE(original.same_output(other));
  }

  TEST(WindowsVirtualCaptureRecoveryTest, ConfirmedResizeEndsRenewalWhileDxgiIsStillUnavailable) {
    platf::dxgi::detail::virtual_capture_t original {};
    original.output.DesktopCoordinates = {-3840, 0, 0, 2160};
    original.target.adapter_id = {9, 2};
    original.target.target_id = 12;
    platf::display_config::topology_t desktop;
    EXPECT_FALSE(original.source_size_changed(desktop));
    auto &path = desktop.paths.emplace_back();
    path.flags = DISPLAYCONFIG_PATH_ACTIVE;
    path.targetInfo.adapterId = original.target.adapter_id;
    path.targetInfo.id = original.target.target_id;
    path.sourceInfo.adapterId = {13, 0};
    path.sourceInfo.id = 5;
    path.sourceInfo.modeInfoIdx = 0;
    EXPECT_FALSE(original.source_size_changed(desktop));
    auto &mode = desktop.modes.emplace_back();
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.id = path.sourceInfo.id;
    mode.sourceMode.width = 3840;
    mode.sourceMode.height = 2160;
    EXPECT_FALSE(original.source_size_changed(desktop));
    mode.sourceMode.width = 2560;
    mode.sourceMode.height = 1440;
    EXPECT_TRUE(original.source_size_changed(desktop));
    auto suspect = desktop;
    suspect.paths.push_back(path);
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    suspect.paths.front().flags = 0;
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    ++suspect.paths.front().targetInfo.id;
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    ++suspect.paths.front().targetInfo.adapterId.LowPart;
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    suspect.paths.front().sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    ++suspect.modes.front().id;
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    ++suspect.modes.front().adapterId.HighPart;
    EXPECT_FALSE(original.source_size_changed(suspect));
    suspect = desktop;
    suspect.modes.front().infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    EXPECT_FALSE(original.source_size_changed(suspect));
    mode.sourceMode.width = 0;
    EXPECT_FALSE(original.source_size_changed(desktop));
  }

  TEST(WindowsVirtualCaptureRecoveryTest, RejectsChangesToCapturedMode) {
    platf::dxgi::detail::virtual_capture_t original {};
    original.duplication.ModeDesc.RefreshRate = {90, 1};
    original.duplication.ModeDesc.Width = 3840;
    original.duplication.ModeDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    auto mode = original.duplication;
    EXPECT_TRUE(original.same_mode(mode));
    mode.ModeDesc.RefreshRate.Numerator = 60;
    EXPECT_FALSE(original.same_mode(mode));
    mode = original.duplication;
    mode.ModeDesc.Width = 1920;
    EXPECT_FALSE(original.same_mode(mode));
    mode = original.duplication;
    mode.ModeDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    EXPECT_FALSE(original.same_mode(mode));
  }

  struct fake_keyed_mutex_t {
    HRESULT acquire_result = S_OK;
    unsigned acquire_calls = 0;
    unsigned release_calls = 0;
    UINT64 acquired_key = 0;
    UINT64 released_key = 0;

    HRESULT AcquireSync(const UINT64 key, DWORD) noexcept {
      ++acquire_calls;
      acquired_key = key;
      return acquire_result;
    }

    HRESULT ReleaseSync(const UINT64 key) noexcept {
      ++release_calls;
      released_key = key;
      return S_OK;
    }
  };

  TEST(WindowsKeyedMutexLockTest, ReleasesSuccessfulAcquisitionOnEarlyReturn) {
    fake_keyed_mutex_t mutex;
    const auto conversion_with_early_return = [&]() {
      platf::dxgi::detail::keyed_mutex_lock_t lock {&mutex};
      if (lock.lock(3, INFINITE, 7) != S_OK) {
        return true;
      }
      return false;
    };

    EXPECT_FALSE(conversion_with_early_return());
    EXPECT_EQ(mutex.acquire_calls, 1u);
    EXPECT_EQ(mutex.release_calls, 1u);
    EXPECT_EQ(mutex.acquired_key, 3u);
    EXPECT_EQ(mutex.released_key, 7u);
  }

  TEST(WindowsKeyedMutexLockTest, DoesNotReleaseFailedAcquisition) {
    fake_keyed_mutex_t mutex;
    mutex.acquire_result = WAIT_TIMEOUT;
    {
      platf::dxgi::detail::keyed_mutex_lock_t lock {&mutex};
      EXPECT_EQ(lock.lock(), WAIT_TIMEOUT);
      EXPECT_FALSE(lock.owns_lock());
    }

    EXPECT_EQ(mutex.acquire_calls, 1u);
    EXPECT_EQ(mutex.release_calls, 0u);
  }

  TEST(WindowsLocalPresenterTimingTest, ExactSinkCadencePreservesUpwardAndMilliHzFractionalRates) {
    // This exercises the real capture owner's publication without opening a monitor or GPU.
    platf::dxgi::display_ddup_vram_t capture;
    std::uint64_t expected_generation = 0;
    for (const int refresh_millihz : {60120, 59940, 59941, 60000}) {
      capture.set_local_frame_rate_millihz(refresh_millihz);
      EXPECT_EQ(capture.client_frame_rate, 60);
      EXPECT_EQ(capture.client_frame_rate_strict.Numerator, refresh_millihz);
      EXPECT_EQ(capture.client_frame_rate_strict.Denominator, 1000u);
      EXPECT_EQ(capture.client_frame_rate_generation.load(), ++expected_generation);

      // Reapplying an unchanged sink contract must not restart the capture pacing group.
      capture.set_local_frame_rate_millihz(refresh_millihz);
      EXPECT_EQ(capture.client_frame_rate_generation.load(), expected_generation);
    }
  }

  TEST(WindowsLocalPresenterTimingTest, LocalCadenceDoesNotChangeRemoteRateInterpretationOrFallback) {
    platf::dxgi::display_ddup_vram_t capture;
    capture.set_local_frame_rate_millihz(59941);
    capture.set_client_frame_rate(60, 5994);
    EXPECT_EQ(capture.client_frame_rate_strict.Numerator, 60000u);
    EXPECT_EQ(capture.client_frame_rate_strict.Denominator, 1001u);

    // A client without an exact rate still gets the established DXGI refresh adaptation.
    capture.set_client_frame_rate(60, 0);
    EXPECT_EQ(capture.client_frame_rate, 60);
    EXPECT_EQ(capture.client_frame_rate_strict.Numerator, 0u);
    EXPECT_EQ(capture.client_frame_rate_strict.Denominator, 0u);
  }

  TEST(WindowsLocalPresenterTimingTest, InvalidLocalCadencePreservesLastPublishedRate) {
    platf::dxgi::display_ddup_vram_t capture;
    capture.set_local_frame_rate_millihz(60120);
    const auto generation = capture.client_frame_rate_generation.load();
    for (const int invalid : {0, -1}) {
      capture.set_local_frame_rate_millihz(invalid);
      EXPECT_EQ(capture.client_frame_rate_strict.Numerator, 60120u);
      EXPECT_EQ(capture.client_frame_rate_strict.Denominator, 1000u);
      EXPECT_EQ(capture.client_frame_rate_generation.load(), generation);
    }
  }

  TEST(WindowsDdupTimestampTest, CursorOnlyUpdateRetainsDesktopContentTimestamp) {
    using timestamp_t = std::int64_t;
    const auto initial_present = platf::dxgi::detail::select_ddup_timestamps(
      std::optional<timestamp_t> {100},
      std::optional<timestamp_t> {},
      std::optional<timestamp_t> {}
    );
    ASSERT_EQ(initial_present.presentation_timestamp, 100);
    ASSERT_EQ(initial_present.content_timestamp, 100);

    const auto cursor_only = platf::dxgi::detail::select_ddup_timestamps(
      std::optional<timestamp_t> {},
      std::optional<timestamp_t> {200},
      initial_present.content_timestamp
    );
    EXPECT_EQ(cursor_only.presentation_timestamp, 200);
    EXPECT_EQ(cursor_only.content_timestamp, 100);
  }

  TEST(WindowsDdupTimestampTest, NewerCursorCadenceDoesNotReplacePresentContentTime) {
    using timestamp_t = std::int64_t;
    const auto timestamps = platf::dxgi::detail::select_ddup_timestamps(
      std::optional<timestamp_t> {300},
      std::optional<timestamp_t> {350},
      std::optional<timestamp_t> {100}
    );

    EXPECT_EQ(timestamps.presentation_timestamp, 350);
    EXPECT_EQ(timestamps.content_timestamp, 300);
  }

  TEST(WindowsDdupDroppedDesktopTest, ReleasedExportOnAStaticDesktopDeliversACopiedWholeDesktop) {
    platf::dxgi::detail::ddup_dropped_desktop_t desktop;
    // A live export owns the output: the present that reveals the desktop is forwarded as
    // metadata (a pixels_skipped image), and no retained surface keeps it.
    auto acquisition = desktop.acquire(true, true);
    EXPECT_TRUE(acquisition.skip_pixels);
    EXPECT_FALSE(acquisition.read_desktop);
    EXPECT_TRUE(desktop.dropped());
    EXPECT_FALSE(desktop.reduplicate_on_timeout(true));

    // The export releases the output and the static desktop presents nothing more. The capture
    // timeout re-duplicates the output once, never repeatedly.
    EXPECT_TRUE(desktop.reduplicate_on_timeout(false));
    EXPECT_FALSE(desktop.reduplicate_on_timeout(false));

    // The new duplication's first acquisition is copied as a whole desktop, with or without a
    // present, and without dirty metadata that would relate it to pixels never copied.
    for (const bool has_present : {false, true}) {
      auto copy = desktop;
      acquisition = copy.acquire(false, has_present);
      EXPECT_FALSE(acquisition.skip_pixels);
      EXPECT_TRUE(acquisition.read_desktop);
      EXPECT_TRUE(acquisition.unknown_damage);
    }
    acquisition = desktop.acquire(false, false);
    ASSERT_TRUE(acquisition.read_desktop);
    desktop.copied();
    EXPECT_FALSE(desktop.dropped());

    // Afterwards pointer-only updates are ordinary again and timeouts change nothing.
    acquisition = desktop.acquire(false, false);
    EXPECT_FALSE(acquisition.skip_pixels);
    EXPECT_FALSE(acquisition.read_desktop);
    EXPECT_FALSE(acquisition.unknown_damage);
    EXPECT_FALSE(desktop.reduplicate_on_timeout(false));
    acquisition = desktop.acquire(false, true);
    EXPECT_TRUE(acquisition.read_desktop);
    EXPECT_FALSE(acquisition.unknown_damage);
  }

  TEST(WindowsDdupDroppedDesktopTest, PointerUpdateAfterReleaseReadsTheDesktopWithoutReduplicating) {
    platf::dxgi::detail::ddup_dropped_desktop_t desktop;
    ASSERT_TRUE(desktop.acquire(true, true).skip_pixels);
    // Cursor-only updates while the export still owns the output stay metadata.
    EXPECT_TRUE(desktop.acquire(true, false).skip_pixels);
    EXPECT_TRUE(desktop.dropped());

    const auto acquisition = desktop.acquire(false, false);
    EXPECT_FALSE(acquisition.skip_pixels);
    EXPECT_TRUE(acquisition.read_desktop);
    EXPECT_TRUE(acquisition.unknown_damage);
    desktop.copied();
    EXPECT_FALSE(desktop.reduplicate_on_timeout(false));
  }

  TEST(WindowsDdupDroppedDesktopTest, OnlyDroppedPresentsNeedRecoveryAndEachDropMayReduplicateOnce) {
    platf::dxgi::detail::ddup_dropped_desktop_t desktop;
    // A cursor-only update under an export drops no desktop pixels.
    EXPECT_TRUE(desktop.acquire(true, false).skip_pixels);
    EXPECT_FALSE(desktop.dropped());
    EXPECT_FALSE(desktop.reduplicate_on_timeout(false));
    EXPECT_FALSE(desktop.acquire(false, false).read_desktop);

    // An export that resumes after a re-duplication and drops another present gets one more.
    ASSERT_TRUE(desktop.acquire(true, true).skip_pixels);
    EXPECT_TRUE(desktop.reduplicate_on_timeout(false));
    ASSERT_TRUE(desktop.acquire(true, true).skip_pixels);
    EXPECT_TRUE(desktop.reduplicate_on_timeout(false));
    EXPECT_FALSE(desktop.reduplicate_on_timeout(false));
  }

  TEST(WindowsDdupDamageTest, NormalizesDirtyAndBothSidesOfMoveRects) {
    const RECT dirty {10, 20, 30, 40};
    DXGI_OUTDUPL_MOVE_RECT move {};
    move.SourcePoint = {100, 120};
    move.DestinationRect = {200, 220, 240, 260};

    const auto update = platf::dxgi::detail::make_ddup_damage_update(
      std::span<const RECT> {&dirty, 1u},
      std::span<const DXGI_OUTDUPL_MOVE_RECT> {&move, 1u},
      640,
      480
    );

    ASSERT_TRUE(update.known);
    ASSERT_EQ(update.rects.size(), 3u);
    EXPECT_EQ(update.rects[0].left, 10);
    EXPECT_EQ(update.rects[1].left, 100);
    EXPECT_EQ(update.rects[1].top, 120);
    EXPECT_EQ(update.rects[1].right, 140);
    EXPECT_EQ(update.rects[1].bottom, 160);
    EXPECT_EQ(update.rects[2].left, 200);
    EXPECT_EQ(update.rects[2].top, 220);
  }

  TEST(WindowsDdupDamageTest, ExactRangeReportsChangedUnchangedAndCursorIdentity) {
    using enum platf::dxgi::detail::ddup_damage_intersection_e;
    auto history = std::make_shared<platf::dxgi::detail::ddup_damage_history_t>();
    const auto base = history->commit({true, {}});
    const auto outside = history->commit({true, {{300, 300, 340, 340}}});
    const auto inside = history->commit({true, {{40, 40, 80, 80}}});
    const RECT roi {0, 0, 100, 100};

    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, base, roi),
      unchanged
    );
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, outside, roi),
      unchanged
    );
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(outside, inside, roi),
      changed
    );
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, inside, roi),
      changed
    );
  }

  void expect_capture_copy_plan(
    const platf::dxgi::detail::ddup_capture_copy_plan_t &plan,
    const platf::dxgi::detail::ddup_capture_copy_kind_e kind,
    const RECT &region = {}
  ) {
    EXPECT_EQ(plan.kind, kind);
    EXPECT_EQ(plan.region.left, region.left);
    EXPECT_EQ(plan.region.top, region.top);
    EXPECT_EQ(plan.region.right, region.right);
    EXPECT_EQ(plan.region.bottom, region.bottom);
  }

  TEST(WindowsDdupCaptureCopyTest, AccumulatesEveryRetainedUpdateCurrentMoveAndOldCursor) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({false, {}});
    (void) history->commit({true, {{40, 30, 50, 40}}});
    const auto previous = history->commit({true, {{60, 50, 80, 70}}});
    const RECT dirty {100, 80, 120, 100};
    const DXGI_OUTDUPL_MOVE_RECT move {{130, 110}, {160, 140, 180, 160}};
    const auto current = make_ddup_damage_update({&dirty, 1u}, {&move, 1u}, 640, 480);
    ASSERT_TRUE(current.known);
    expect_capture_copy_plan(
      plan_ddup_capture_copy(1u, 4u, baseline, previous, current, {10, 20, 20, 30}, 640, 480),
      ddup_capture_copy_kind_e::region, {10, 20, 180, 160}
    );
    // The new copy planner never commits the acquired update or changes observation identity.
    EXPECT_EQ(previous.token, baseline.token + 2u);
    EXPECT_EQ(history->query(baseline.token, previous.token, {100, 80, 120, 100}),
      ddup_damage_intersection_e::unchanged);
  }

  TEST(WindowsDdupCaptureCopyTest, SameDesktopRetainsExistingCursorOnlyBehaviorWithoutDamageAuthority) {
    using namespace platf::dxgi::detail;
    expect_capture_copy_plan(plan_ddup_capture_copy(9u, 9u, {}, {}, {}, {}, 640, 480),
      ddup_capture_copy_kind_e::none);
    expect_capture_copy_plan(plan_ddup_capture_copy(9u, 9u, {}, {}, {}, {0, 450, 8, 480}, 640, 480),
      ddup_capture_copy_kind_e::region, {0, 450, 8, 480});
    expect_capture_copy_plan(plan_ddup_capture_copy(0u, 9u, {}, {}, {}, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    expect_capture_copy_plan(plan_ddup_capture_copy(9u, 8u, {}, {}, {}, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    expect_capture_copy_plan(plan_ddup_capture_copy(9u, 9u, {}, {}, {}, {0, 0, 641, 1}, 640, 480),
      ddup_capture_copy_kind_e::full);
  }

  TEST(WindowsDdupCaptureCopyTest, ChangedDesktopRequiresTheCompleteSameHistoryRange) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const auto previous = history->commit({true, {{2, 2, 4, 4}}});
    auto unrelated = std::make_shared<ddup_damage_history_t>();
    const auto foreign = unrelated->commit({true, {}});
    const ddup_damage_update_t current {true, {{8, 8, 10, 10}}};
    for (const auto &from : std::array<std::optional<ddup_damage_snapshot_t>, 4u> {
           std::nullopt, foreign, ddup_damage_snapshot_t {history, 0u},
           ddup_damage_snapshot_t {history, previous.token + 1u}}) {
      expect_capture_copy_plan(plan_ddup_capture_copy(1u, 3u, from, previous, current, {}, 640, 480),
        ddup_capture_copy_kind_e::full);
    }
    const auto unknown = history->commit({false, {}});
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 4u, baseline, {}, current, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 4u, baseline, unknown, current, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    auto latest = unknown;
    for (std::size_t i = 0u; i < ddup_damage_history_frame_budget; ++i) {
      latest = history->commit({true, {}});
    }
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, latest.token + 1u, baseline, latest, current, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
  }

  TEST(WindowsDdupCaptureCopyTest, SerialGapsWithoutMatchingCommittedUpdatesRequireWholeCopy) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const ddup_damage_update_t current {true, {{8, 8, 10, 10}}};
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 2u, baseline, baseline, current, {}, 640, 480),
      ddup_capture_copy_kind_e::region, {8, 8, 10, 10});
    // A skipped uncertain acquisition changed the private serial, but supplied no committed
    // damage record. Same-token history cannot bridge that missing desktop observation.
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 3u, baseline, baseline, current, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    const auto previous = history->commit({true, {{2, 2, 4, 4}}});
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 4u, baseline, previous, current, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 2u, baseline, previous, current, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
  }

  TEST(WindowsDdupCaptureCopyTest, UnknownMalformedAndFullDamageKeepTheWholeSurfaceFallback) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const std::array<ddup_damage_update_t, 5u> updates {{
      {}, {false, {{1, 1, 2, 2}}}, {true, {{-1, 0, 2, 2}}},
      {true, {{1, 1, 641, 2}}}, {true, {{0, 0, 640, 480}}},
    }};
    for (const auto &current : updates) {
      expect_capture_copy_plan(plan_ddup_capture_copy(1u, 2u, baseline, baseline, current, {}, 640, 480),
        ddup_capture_copy_kind_e::full);
    }
    ddup_damage_update_t oversized {true, std::vector<RECT>(ddup_damage_frame_rect_budget + 1u, {1, 1, 2, 2})};
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 2u, baseline, baseline, oversized, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    const auto malformed = history->commit({true, {{-1, 0, 2, 2}}});
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 3u, baseline, malformed, {true, {}}, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
    const auto full = history->commit({true, {{0, 0, 640, 480}}});
    expect_capture_copy_plan(plan_ddup_capture_copy(2u, 4u, malformed, full, {true, {}}, {}, 640, 480),
      ddup_capture_copy_kind_e::full);
  }

  TEST(WindowsDdupCaptureCopyTest, KnownEmptyUpdateCanRetainPixelsButStillRestoresTheOldCursor) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const auto previous = history->commit({true, {}});
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 3u, baseline, previous, {true, {}}, {}, 640, 480),
      ddup_capture_copy_kind_e::none);
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 3u, baseline, previous, {true, {}}, {20, 30, 24, 34}, 640, 480),
      ddup_capture_copy_kind_e::region, {20, 30, 24, 34});
    expect_capture_copy_plan(plan_ddup_capture_copy(1u, 3u, baseline, previous, {true, {}}, {}, 0, 480),
      ddup_capture_copy_kind_e::full);
  }

  TEST(WindowsDdupDamageTest, ClassifiesFullContentAndExactRoiProofsSeparately) {
    using enum platf::dxgi::detail::host_sbs_ddup_reuse_proof_e;
    using clock_t = std::chrono::steady_clock;
    const auto first_content = clock_t::time_point {std::chrono::milliseconds {1}};
    const auto second_content = clock_t::time_point {std::chrono::milliseconds {2}};
    const RECT roi {0, 0, 100, 100};
    auto history = std::make_shared<platf::dxgi::detail::ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const auto outside = history->commit({true, {{200, 200, 220, 220}}});
    const auto inside = history->commit({true, {{50, 50, 60, 60}}});

    EXPECT_EQ(
      platf::dxgi::detail::classify_host_sbs_ddup_reuse(
        first_content, std::nullopt, false, roi, first_content, std::nullopt
      ),
      content_clock
    );
    EXPECT_EQ(
      platf::dxgi::detail::classify_host_sbs_ddup_reuse(
        first_content, baseline, false, roi, second_content, outside
      ),
      none
    );
    EXPECT_EQ(
      platf::dxgi::detail::classify_host_sbs_ddup_reuse(
        first_content, baseline, true, roi, first_content, baseline
      ),
      content_clock
    );
    EXPECT_EQ(
      platf::dxgi::detail::classify_host_sbs_ddup_reuse(
        first_content, baseline, true, roi, second_content, outside
      ),
      roi_damage
    );
    EXPECT_EQ(
      platf::dxgi::detail::classify_host_sbs_ddup_reuse(
        first_content, baseline, true, roi, second_content, inside
      ),
      none
    );
  }

  TEST(WindowsDdupDamageTest, UnknownAndUnrelatedHistoriesFailOpen) {
    using enum platf::dxgi::detail::ddup_damage_intersection_e;
    auto first_history = std::make_shared<platf::dxgi::detail::ddup_damage_history_t>();
    auto second_history = std::make_shared<platf::dxgi::detail::ddup_damage_history_t>();
    const auto base = first_history->commit({true, {}});
    const auto discontinuity = first_history->commit({false, {}});
    const auto unrelated = second_history->commit({true, {}});
    const RECT roi {0, 0, 100, 100};

    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, discontinuity, roi),
      unknown
    );
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, unrelated, roi),
      unknown
    );
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(std::nullopt, base, roi),
      unknown
    );
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, base, RECT {0, 0, 0, 100}),
      unknown
    );
  }

  TEST(WindowsDdupDamageTest, EvictedSequenceRangeFailsOpen) {
    using enum platf::dxgi::detail::ddup_damage_intersection_e;
    auto history = std::make_shared<platf::dxgi::detail::ddup_damage_history_t>();
    const auto base = history->commit({true, {}});
    platf::dxgi::detail::ddup_damage_snapshot_t current;
    for (
      std::size_t i = 0u;
      i <= platf::dxgi::detail::ddup_damage_history_frame_budget;
      ++i
    ) {
      current = history->commit({true, {}});
    }

    const RECT roi {0, 0, 100, 100};
    EXPECT_FALSE(platf::dxgi::detail::has_complete_ddup_damage_between(base, current));
    EXPECT_TRUE(platf::dxgi::detail::has_complete_ddup_damage_between(base, base));
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(base, current, roi),
      unknown
    );
    const auto recent = history->commit({true, {}});
    EXPECT_TRUE(platf::dxgi::detail::has_complete_ddup_damage_between(current, recent));
    EXPECT_EQ(
      platf::dxgi::detail::query_ddup_damage_between(current, recent, roi),
      unchanged
    );
  }

  TEST(WindowsDdupDamageTest, RollingExactRoiProofOutlivesHistoryWithoutMovingModelOwner) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto inference = history->commit({true, {}});
    const RECT roi {0, 0, 100, 100};
    ddup_unchanged_roi_proof_t proof;
    proof.reset(inference, roi);
    auto current = inference;
    for (std::size_t i = 0u; i < ddup_damage_history_frame_budget * 5u; ++i) {
      current = history->commit({true, {{300, 300, 340, 340}}});
      ASSERT_TRUE(proof.observe(current, roi)) << i;
      ASSERT_TRUE(proof.observe(current, roi)) << "repeated immutable delivery " << i;
    }
    EXPECT_EQ(inference.token, 1u);
    EXPECT_EQ(query_ddup_damage_between(inference, current, roi), ddup_damage_intersection_e::unknown);
    // A fresh dirty interval cannot be bypassed by later clean metadata.
    (void) history->commit({true, {{40, 40, 60, 60}}});
    current = history->commit({true, {{300, 300, 340, 340}}});
    EXPECT_FALSE(proof.observe(current, roi));
    EXPECT_FALSE(proof.observe(history->commit({true, {}}), roi));
    proof.reset(current, roi);  // Only a new inference can seed a new model/proof pair.
    EXPECT_TRUE(proof.observe(current, roi));
  }

  TEST(WindowsDdupDamageTest, RollingExactRoiProofRequiresEveryUncheckedInterval) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    auto current = history->commit({true, {}});
    const RECT roi {0, 0, 100, 100};
    ddup_unchanged_roi_proof_t proof;
    proof.reset(current, roi);
    // Coalesced deliveries remain valid when every skipped acquisition is fully retained.
    (void) history->commit({true, {{300, 300, 340, 340}}});
    current = history->commit({true, {}});
    EXPECT_TRUE(proof.observe(current, roi));
    (void) history->commit({false, {}});
    current = history->commit({true, {}});
    EXPECT_FALSE(proof.observe(current, roi));
    EXPECT_FALSE(proof.observe(current, roi));
    proof.reset(current, roi);
    for (std::size_t i = 0u; i <= ddup_damage_history_frame_budget; ++i) {
      current = history->commit({true, {}});
    }
    EXPECT_FALSE(proof.observe(current, roi));
    EXPECT_FALSE(proof.observe(history->commit({true, {}}), roi));
    proof.reset(current, roi);
    EXPECT_FALSE(proof.observe(std::nullopt, roi));
    EXPECT_FALSE(proof.observe(current, roi));
  }

  TEST(WindowsDdupDamageTest, RollingExactRoiProofRejectsEpochPlacementAndRegressedIdentity) {
    using namespace platf::dxgi::detail;
    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const auto current = history->commit({true, {}});
    const RECT roi {0, 0, 100, 100};
    ddup_unchanged_roi_proof_t proof;
    proof.reset(baseline, roi);
    EXPECT_TRUE(proof.observe(current, roi));
    EXPECT_FALSE(proof.observe(baseline, roi));
    EXPECT_FALSE(proof.observe(current, roi));
    proof.reset(current, roi);
    EXPECT_FALSE(proof.observe(current, RECT {1, 0, 101, 100}));
    EXPECT_FALSE(proof.observe(current, roi));
    proof.reset(current, roi);
    auto new_epoch = std::make_shared<ddup_damage_history_t>();
    EXPECT_FALSE(proof.observe(new_epoch->commit({true, {}}), roi));
    EXPECT_FALSE(proof.observe(current, roi));
    proof.reset(current, roi);
    proof.reset();  // Source/transfer/authority revocation destroys the owning lineage.
    EXPECT_FALSE(proof.observe(current, roi));
  }

  TEST(WindowsDdupDamageTest, InvalidAndOversizeMetadataBecomeUnknown) {
    const RECT invalid_dirty {-1, 0, 10, 10};
    EXPECT_FALSE(
      platf::dxgi::detail::make_ddup_damage_update(
        std::span<const RECT> {&invalid_dirty, 1u},
        {},
        640,
        480
      ).known
    );

    DXGI_OUTDUPL_MOVE_RECT invalid_move {};
    invalid_move.SourcePoint = {630, 470};
    invalid_move.DestinationRect = {10, 10, 30, 30};
    EXPECT_FALSE(
      platf::dxgi::detail::make_ddup_damage_update(
        {},
        std::span<const DXGI_OUTDUPL_MOVE_RECT> {&invalid_move, 1u},
        640,
        480
      ).known
    );

    std::vector<RECT> too_many(
      platf::dxgi::detail::ddup_damage_frame_rect_budget + 1u,
      RECT {0, 0, 1, 1}
    );
    EXPECT_FALSE(
      platf::dxgi::detail::make_ddup_damage_update(
        too_many,
        {},
        640,
        480
      ).known
    );
    EXPECT_FALSE(
      platf::dxgi::detail::make_ddup_damage_update({}, {}, 640, 480, false).known
    );
  }

  TEST(WindowsDdupDamageTest, ContentPresentWithoutUpdateMetadataFailsOpen) {
    DXGI_OUTDUPL_FRAME_INFO frame_info {};
    frame_info.LastPresentTime.QuadPart = 1;
    frame_info.AccumulatedFrames = 1u;

    EXPECT_FALSE(
      platf::dxgi::detail::ddup_frame_damage_metadata_available(frame_info)
    );
    frame_info.TotalMetadataBufferSize = static_cast<UINT>(sizeof(RECT));
    EXPECT_TRUE(
      platf::dxgi::detail::ddup_frame_damage_metadata_available(frame_info)
    );
  }

  TEST(WindowsDdupDamageTest, IntersectionClipsDamageAndUsesHalfOpenEdges) {
    using namespace platf::dxgi::detail;
    using enum ddup_damage_intersection_e;

    auto history = std::make_shared<ddup_damage_history_t>();
    const auto base = history->commit({true, {}});
    const auto current = history->commit({
      true,
      {
        {10, 10, 20, 20},
        {10, 10, 20, 20},
        {60, 50, 40, 70},
        {95, 95, 110, 110},
      },
    });

    EXPECT_EQ(query_ddup_damage_between(base, current, {0, 0, 100, 100}), changed);
    EXPECT_EQ(query_ddup_damage_between(base, current, {94, 94, 100, 100}), changed);
    EXPECT_EQ(query_ddup_damage_between(base, current, {20, 20, 95, 95}), unchanged);
    EXPECT_EQ(query_ddup_damage_between(base, current, {20, 20, 20, 95}), unknown);
  }

  TEST(WindowsDdupDamageTest, ContinuityRejectsUnknownAndCrossHistoryIntervals) {
    using namespace platf::dxgi::detail;
    using enum ddup_damage_intersection_e;

    auto first_history = std::make_shared<ddup_damage_history_t>();
    auto second_history = std::make_shared<ddup_damage_history_t>();
    const auto base = first_history->commit({true, {}});
    const auto updated = first_history->commit({true, {{0, 0, 100, 100}}});
    const auto discontinuity = first_history->commit({false, {}});
    const auto resumed = first_history->commit({true, {}});
    const auto unrelated = second_history->commit({true, {}});
    const RECT roi {0, 0, 100, 100};

    EXPECT_TRUE(has_complete_ddup_damage_between(base, updated));
    EXPECT_FALSE(has_complete_ddup_damage_between(base, resumed));
    EXPECT_FALSE(has_complete_ddup_damage_between(base, unrelated));
    EXPECT_FALSE(has_complete_ddup_damage_between(resumed, base));
    EXPECT_FALSE(has_complete_ddup_damage_between(std::nullopt, updated));
    EXPECT_FALSE(has_complete_ddup_damage_between(ddup_damage_snapshot_t {first_history, 0u}, updated));
    EXPECT_TRUE(has_complete_ddup_damage_between(discontinuity, resumed));
    EXPECT_TRUE(has_complete_ddup_damage_between(discontinuity, discontinuity));
    EXPECT_EQ(query_ddup_damage_between(base, updated, roi), changed);
    EXPECT_EQ(query_ddup_damage_between(base, resumed, roi), unknown);
    EXPECT_EQ(query_ddup_damage_between(discontinuity, resumed, roi), unchanged);
  }

  TEST(WindowsHostSbsEncoderInputStateTest, FirstRepeatStillInitializesPersistentInput) {
    platf::dxgi::detail::host_sbs_encoder_input_state_t state;

    EXPECT_TRUE(state.conversion_required(true, false));
    state.mark_converted();
    EXPECT_FALSE(state.conversion_required(true, false));
    EXPECT_TRUE(state.conversion_required(false, false));
  }

  TEST(WindowsHostSbsEncoderInputStateTest, ResetInvalidatesPersistentInput) {
    platf::dxgi::detail::host_sbs_encoder_input_state_t state;
    state.mark_converted();
    ASSERT_TRUE(state.initialized());

    state.reset();

    EXPECT_FALSE(state.initialized());
    EXPECT_TRUE(state.conversion_required(true, false));
  }

  TEST(WindowsHostSbsEncoderInputStateTest, LocalRgbBackbufferIsNeverReused) {
    platf::dxgi::detail::host_sbs_encoder_input_state_t state;
    state.mark_converted();

    EXPECT_TRUE(state.conversion_required(true, true));
  }

  TEST(WindowsHostSbsP010MrtPolicyTest, RequiresEveryOptionalFastPathAuthority) {
    using platf::dxgi::detail::host_sbs_p010_y_mrt_eligible;
    constexpr std::array all_true {true, true, true, true, true, true, true, true};
    EXPECT_TRUE(host_sbs_p010_y_mrt_eligible(
      true, true, true, true, true, false, true, true
    ));

    // Each positive authority is independently fail-open to the established RGB conversion.
    for (std::size_t missing = 0; missing < all_true.size(); ++missing) {
      auto values = all_true;
      values[missing] = false;
      const bool dump_requested = !values[5];
      EXPECT_FALSE(host_sbs_p010_y_mrt_eligible(
        values[0], values[1], values[2], values[3], values[4], dump_requested,
        values[6], values[7]
      )) << "missing authority " << missing;
    }
  }

  TEST(WindowsHostSbsCompletionWaitTest, LeaseQualifiesOnlyAnAboveNormalConversionOwner) {
    // Remote encoders and local AR and shutter presenters convert on a thread_priority_e::high
    // owner under the presentation lease, and their depth waits share this one qualification.
    bool high_owner = false, normal_owner = true;
    std::thread owner([&]() {
      const auto cpu_scheduling = platf::testing::acquire_presentation_cpu_scheduling_for_test();
      platf::adjust_thread_priority(platf::thread_priority_e::high);
      high_owner = platf::host_sbs_completion_wait_available();
      platf::adjust_thread_priority(platf::thread_priority_e::normal);
      normal_owner = platf::host_sbs_completion_wait_available();
    });
    owner.join();
    EXPECT_TRUE(high_owner);
    EXPECT_FALSE(normal_owner);
  }

  TEST(WindowsLocalPresenterScheduleTest, EachDxgiAdmissionReceivesItsOwnBoundedBudget) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    const std::chrono::steady_clock::time_point start {};
    local_presenter_schedule_t schedule {60000};
    // DXGI can admit the next draw before or after an unrelated software refresh grid. In the
    // old grid the second admission below had only 1.26 ms left after the output reserve,
    // repeatedly missing an otherwise fast 2.6 ms depth transaction.
    for (const auto offset : {0us, 12'400us, 29'100us, 46'500us}) {
      const auto admitted = start + offset;
      const auto target = schedule.begin_frame(admitted);
      EXPECT_EQ(target, admitted + 16'666'666ns);
      const auto poll_started = admitted + 1ms;
      const auto plan = host_sbs_same_frame_poll_plan(true, false, target, poll_started);
      ASSERT_TRUE(plan.eligible);
      EXPECT_TRUE(plan.limited_by_hard_cap);
      EXPECT_EQ(plan.budget, 8ms);
      EXPECT_LE(poll_started + 2600us, plan.deadline);
      schedule.record_presented();
    }
  }

  TEST(WindowsLocalPresenterScheduleTest, BusyOutputNeverRenewsItsExpiredDeadline) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    const std::chrono::steady_clock::time_point start {};
    local_presenter_schedule_t schedule {60000};
    const auto target = schedule.begin_frame(start);
    // Neither a busy Present retry nor a newer source replacing its pixels owns another DXGI
    // admission. Every begin_frame before successful Present retains the first deadline.
    for (int retry = 1; retry <= 100; ++retry) {
      EXPECT_EQ(schedule.begin_frame(start + retry * 5ms), target);
    }
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(true, false, target, start + 500ms).eligible);
    schedule.record_presented();
    const auto resumed = schedule.begin_frame(start + 500ms);
    EXPECT_EQ(resumed, start + 500ms + 16'666'666ns);
  }

  TEST(WindowsLocalPresenterScheduleTest, SetupConsumesTheAdmittedBudgetWithoutRenewal) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    const std::chrono::steady_clock::time_point start {};
    local_presenter_schedule_t schedule {60000};
    const auto target = schedule.begin_frame(start);
    const auto last_eligible = target - 3ms - 250us;
    const auto plan = host_sbs_same_frame_poll_plan(true, false, target, last_eligible);
    ASSERT_TRUE(plan.eligible);
    EXPECT_FALSE(plan.limited_by_hard_cap);
    EXPECT_EQ(plan.budget, 250us);
    EXPECT_EQ(schedule.begin_frame(last_eligible + 1ns), target);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(true, false, target, last_eligible + 1ns).eligible);
  }

  TEST(WindowsLocalPresenterScheduleTest, FractionalRefreshAndLongIdleHaveNoAccumulatedDebt) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    const std::chrono::steady_clock::time_point start {};
    local_presenter_schedule_t schedule {120013};
    const auto interval = std::chrono::nanoseconds {1'000'000'000'000LL / 120013};
    EXPECT_EQ(schedule.begin_frame(start), start + interval);
    schedule.record_presented();
    const auto resumed = schedule.begin_frame(start + 1h);
    EXPECT_EQ(resumed, start + 1h + interval);
    const auto poll_started = start + 1h + 1ms;
    const auto plan = host_sbs_same_frame_poll_plan(true, false, resumed, poll_started);
    ASSERT_TRUE(plan.eligible);
    EXPECT_FALSE(plan.limited_by_hard_cap);
    EXPECT_EQ(plan.budget, interval - 1ms - 3ms);
    EXPECT_LT(plan.budget, 8ms);
  }

  TEST(WindowsLocalPresenterRetryTest, BusyOutputKeepsItsSlotAndDoesNotReconvertForDepthPolling) {
    platf::dxgi::detail::local_presenter_retry_state_t state;
    state.observe_source();
    EXPECT_TRUE(state.needs_presentation_slot());
    state.record_slot_acquired();
    state.record_converted();

    // A failed nonblocking Present still owns its writable slot and completed pixels, even if
    // depth has finished or pipeline construction raises another notification in the meantime.
    for (int retry = 0; retry < 4; ++retry) {
      EXPECT_FALSE(state.needs_presentation_slot());
      EXPECT_TRUE(state.should_process(true, true, true));
      EXPECT_FALSE(state.should_convert(true, true, true));
    }
    state.observe_source();
    EXPECT_FALSE(state.needs_presentation_slot());
    EXPECT_TRUE(state.should_convert(true, true, true));
    state.record_converted();
    state.record_presented();
    EXPECT_TRUE(state.needs_presentation_slot());
    EXPECT_TRUE(state.should_convert(true, true, true));
  }

  TEST(WindowsLocalPresenterRetryTest, BusyFinalSourceSurvivesCaptureTimeout) {
    platf::dxgi::detail::local_presenter_retry_state_t state;
    EXPECT_FALSE(state.should_process(false, false, false));
    EXPECT_FALSE(state.should_convert(false, false, false));

    state.observe_source();
    EXPECT_TRUE(state.conversion_pending());
    EXPECT_FALSE(state.presentation_pending());
    EXPECT_TRUE(state.should_process(true, false, false));
    EXPECT_TRUE(state.should_convert(true, false, false));

    // A busy frame-latency wait leaves source conversion pending. Once conversion succeeds, a
    // busy Present retries the backbuffer without converting/enqueuing those pixels again.
    EXPECT_TRUE(state.should_convert(true, false, false));
    state.record_converted();
    EXPECT_FALSE(state.conversion_pending());
    EXPECT_TRUE(state.presentation_pending());
    // A busy Present leaves the converted backbuffer as the only pending step.
    EXPECT_TRUE(state.should_process(true, false, false));
    EXPECT_FALSE(state.should_convert(true, false, false));
    state.record_presented();
    EXPECT_FALSE(state.presentation_pending());
    EXPECT_FALSE(state.should_process(true, false, false));
    EXPECT_FALSE(state.should_convert(true, false, false));
  }

  TEST(WindowsLocalPresenterRetryTest, NewestSourceSupersedesPendingBackbuffer) {
    platf::dxgi::detail::local_presenter_retry_state_t state;
    state.observe_source();
    state.record_converted();
    ASSERT_TRUE(state.presentation_pending());

    // A newer retained source invalidates the old backbuffer retry and must be converted first.
    state.observe_source();
    EXPECT_TRUE(state.conversion_pending());
    EXPECT_FALSE(state.presentation_pending());
    EXPECT_TRUE(state.should_process(true, false, false));
    EXPECT_TRUE(state.should_convert(true, false, false));

    // Re-observing while conversion is already pending is idempotent.
    state.observe_source();
    EXPECT_TRUE(state.conversion_pending());
    EXPECT_FALSE(state.presentation_pending());
    state.record_converted();
    EXPECT_FALSE(state.conversion_pending());
    EXPECT_TRUE(state.presentation_pending());
    state.record_presented();
    EXPECT_FALSE(state.should_process(true, false, false));
  }

  TEST(WindowsLocalPresenterRetryTest, AsyncDepthRearmsPresentedStaticSource) {
    platf::dxgi::detail::local_presenter_retry_state_t state;
    state.observe_source();
    state.record_converted();
    state.record_presented();

    EXPECT_FALSE(state.should_convert(true, false, false));
    EXPECT_TRUE(state.should_convert(true, true, false));
    EXPECT_TRUE(state.should_convert(true, false, true));
    EXPECT_FALSE(state.should_convert(false, true, true));

    // The ready notification is consumed before conversion. If Present is then busy, the
    // converted depth result itself remains pending even with no second notification or poll.
    state.record_converted();
    EXPECT_TRUE(state.presentation_pending());
    EXPECT_TRUE(state.should_process(true, false, false));
    EXPECT_FALSE(state.should_convert(true, false, false));
    state.record_presented();
    EXPECT_FALSE(state.should_process(true, false, false));
    EXPECT_FALSE(state.should_convert(true, false, false));
  }

  TEST(WindowsDdupDamageTest, AdaptiveCandidateUsesCompleteHistoryNotDamageShape) {
    using namespace platf::dxgi::detail;

    auto history = std::make_shared<ddup_damage_history_t>();
    const auto accepted = history->commit({true, {}});
    DXGI_OUTDUPL_MOVE_RECT move {};
    move.SourcePoint = {0, 0};
    move.DestinationRect = {0, 0, 40, 100};
    const auto overlapping_move = make_ddup_damage_update(
      {},
      std::span<const DXGI_OUTDUPL_MOVE_RECT> {&move, 1u},
      100,
      100
    );
    ASSERT_TRUE(overlapping_move.known);
    ASSERT_EQ(overlapping_move.rects.size(), 2u);
    const auto moved = history->commit(overlapping_move);
    const auto small = history->commit({true, {{24, 32, 26, 34}}});
    const auto broad = history->commit({true, {{0, 0, 50, 100}}});

    EXPECT_TRUE(has_complete_ddup_damage_between(accepted, moved));
    EXPECT_TRUE(has_complete_ddup_damage_between(moved, small));
    EXPECT_TRUE(has_complete_ddup_damage_between(small, broad));
    EXPECT_TRUE(has_complete_ddup_damage_between(accepted, broad));
  }

  TEST(WindowsDdupDamageTest, AdaptiveCandidateCoversBothTopHalfPhases) {
    using namespace platf::dxgi::detail;

    auto history = std::make_shared<ddup_damage_history_t>();
    const auto baseline = history->commit({true, {}});
    const RECT top_half {0, 0, 770, 217};
    const auto first_phase = history->commit({true, {top_half}});
    const auto second_phase = history->commit({true, {top_half}});
    const RECT analysis_region {0, 0, 770, 434};

    EXPECT_TRUE(has_complete_ddup_damage_between(baseline, first_phase));
    EXPECT_TRUE(has_complete_ddup_damage_between(first_phase, second_phase));
    EXPECT_EQ(query_ddup_damage_between(baseline, first_phase, analysis_region), ddup_damage_intersection_e::changed);
    EXPECT_EQ(query_ddup_damage_between(first_phase, second_phase, analysis_region), ddup_damage_intersection_e::changed);
  }

  TEST(WindowsHostSbsSameFramePollTest, RemoteEditKeepsOneDeadlineAndBacksOffOnSlowConversion) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    const auto now = std::chrono::steady_clock::time_point {1s};
    host_sbs_setting_poll_t setting_poll;
    EXPECT_FALSE(setting_poll.active(now));
    setting_poll.edited(now);
    EXPECT_TRUE(setting_poll.active(now + 99ms));
    EXPECT_FALSE(setting_poll.active(now + 100ms));
    const auto prior = host_sbs_same_frame_poll_plan(true, false, now + 9500us, now);
    EXPECT_EQ(prior.budget, 6500us);
    const auto lane = setting_poll.lane(now, false);
    const auto plan = host_sbs_same_frame_poll_plan(true, false, now + 9500us, now, {}, lane);
    EXPECT_EQ(plan.budget, 7500us);
    EXPECT_EQ(host_sbs_same_frame_poll_plan(true, false, now + 12ms, now, {}, lane).budget, 8ms);
    EXPECT_EQ(host_sbs_same_frame_poll_plan(true, false, now + 9500us, now + 1ms, prior, lane).deadline, prior.deadline);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(true, false, now + 3100us, now, {}, lane).eligible);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(true, true, now + 10ms, now, {}, lane).eligible);
    setting_poll.converted(now + 8500us, now + 9500us, {true, true});
    EXPECT_TRUE(setting_poll.active(now + 9ms));
    setting_poll.converted(now + 9ms, now + 9500us, {});
    setting_poll.edited(now + 200ms);
    EXPECT_FALSE(setting_poll.active(now + 250ms));
    EXPECT_TRUE(setting_poll.active(now + 260ms));
  }

  TEST(WindowsHostSbsSameFramePollTest, FocusJoinsWithinOneBudgetAndSharesTheEditBackoff) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    const auto now = std::chrono::steady_clock::time_point {1s};
    host_sbs_setting_poll_t setting_poll;
    EXPECT_TRUE(setting_poll.active(now, true));
    EXPECT_FALSE(setting_poll.active(now, false));
    const auto plan = host_sbs_same_frame_poll_plan(true, false, now + 9600us, now, {}, setting_poll.lane(now, true));
    EXPECT_EQ(plan.budget, 7600us);
    EXPECT_LE(host_sbs_same_frame_poll_plan(true, false, now + 12ms, now + 1ms, plan, setting_poll.lane(now, true)).deadline, plan.deadline);
    setting_poll.converted(now + 9200us, now + 9600us, {true, true});
    setting_poll.edited(now + 20ms);
    EXPECT_FALSE(setting_poll.active(now + 30ms, true));
    EXPECT_FALSE(setting_poll.active(now + 30ms, false));
    EXPECT_TRUE(setting_poll.active(now + 260ms, true));
    EXPECT_FALSE(setting_poll.active(now + 260ms, false));
  }

  TEST(WindowsHostSbsSameFramePollTest, FastEditNeedsSustainedSlackAndCannotExtendPriorPoll) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    using lane = host_sbs_poll_lane_e;
    const auto start = std::chrono::steady_clock::time_point {1s};
    host_sbs_setting_poll_t setting_poll;
    setting_poll.edited(start);
    for (int i = 0; i < 4; ++i) {
      const auto t = start + 11ms * i;
      EXPECT_EQ(setting_poll.lane(t, true), lane::interactive);
      setting_poll.converted(t + 8ms, t + 11ms, {true, true});
    }
    const auto now = start + 44ms;
    const auto fast = setting_poll.lane(now, false);
    EXPECT_EQ(fast, lane::fast_edit);
    const auto prior = host_sbs_same_frame_poll_plan(true, false, now + 9ms, now);
    EXPECT_EQ(host_sbs_same_frame_poll_plan(true, false, now + 9ms, now, {}, fast).budget, 7500us);
    EXPECT_EQ(host_sbs_same_frame_poll_plan(true, false, now + 12ms, now, {}, fast).budget, 8ms);
    EXPECT_EQ(host_sbs_same_frame_poll_plan(true, false, now + 9ms, now + 1ms, prior, fast).deadline, prior.deadline);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(true, false, now + 3100us, now, {}, fast).eligible);
    EXPECT_EQ(setting_poll.lane(start + 100ms, true), lane::interactive);
    auto next = setting_poll;
    next.edited(start + 100ms);
    EXPECT_EQ(next.lane(start + 100ms, false), lane::interactive);
    setting_poll.converted(now + 10ms, now + 11ms, {true, true});
    EXPECT_EQ(setting_poll.lane(now + 11ms, false), lane::interactive);
    setting_poll.converted(now + 22ms, now + 22ms, {true, true});
    EXPECT_EQ(setting_poll.lane(now + 23ms, true), lane::normal);
  }

  TEST(WindowsHostSbsSameFramePollTest, RepeatsTimeoutsAndFallbackCannotEarnOrKeepAFastEdit) {
    using namespace std::chrono_literals;
    using namespace platf::dxgi::detail;
    using lane = host_sbs_poll_lane_e;
    using sample = host_sbs_setting_poll_t::sample_t;
    constexpr sample fresh {.fresh_90hz_hit = true, .drew_current_warp = true};
    for (const sample missed : {
           sample {},                             // Timeout followed by packed repeat.
           sample {.fresh_90hz_hit = true},      // Completed but discarded before the draw.
           sample {.drew_current_warp = true},   // Draw without a fresh 90 Hz poll hit.
         }) {
      host_sbs_setting_poll_t setting_poll;
      auto now = std::chrono::steady_clock::time_point {1s};
      const auto deliver = [&](sample frame) {
        setting_poll.edited(now);
        setting_poll.converted(now + 5ms, now + 11ms, frame);
        now += 11ms;
      };
      for (int i = 0; i < 4; ++i) deliver(missed);
      EXPECT_EQ(setting_poll.lane(now, false), lane::interactive);
      for (int i = 0; i < 4; ++i) deliver(fresh);
      EXPECT_EQ(setting_poll.lane(now, false), lane::fast_edit);
      deliver(missed);
      EXPECT_EQ(setting_poll.lane(now, true), lane::interactive);
      for (int i = 0; i < 3; ++i) deliver(fresh);
      EXPECT_EQ(setting_poll.lane(now, false), lane::interactive);
      deliver(fresh);
      EXPECT_EQ(setting_poll.lane(now, false), lane::fast_edit);
      setting_poll.converted(now + 9500us, now + 11ms, fresh);
      EXPECT_EQ(setting_poll.lane(now + 11ms, false), lane::interactive);
    }
  }

  TEST(WindowsHostSbsSameFramePollTest, CadenceSlackCapsAndFailClosesWaitBudget) {
    using namespace std::chrono_literals;
    using platf::dxgi::detail::host_sbs_same_frame_poll_plan;

    const auto now = std::chrono::steady_clock::time_point {1s};
    const auto ample = host_sbs_same_frame_poll_plan(
      true,
      false,
      now + 20ms,
      now
    );
    ASSERT_TRUE(ample.eligible);
    EXPECT_EQ(ample.budget, 8ms);
    EXPECT_EQ(ample.deadline, now + 8ms);
    EXPECT_TRUE(ample.limited_by_hard_cap);

    const auto cadence_limited_large = host_sbs_same_frame_poll_plan(
      true,
      false,
      now + 10ms,
      now
    );
    ASSERT_TRUE(cadence_limited_large.eligible);
    EXPECT_EQ(cadence_limited_large.budget, 7ms);
    EXPECT_EQ(cadence_limited_large.deadline, now + 7ms);
    EXPECT_FALSE(cadence_limited_large.limited_by_hard_cap);

    const auto cadence_limited = host_sbs_same_frame_poll_plan(
      true,
      false,
      now + 5500us,
      now
    );
    ASSERT_TRUE(cadence_limited.eligible);
    EXPECT_EQ(cadence_limited.budget, 2500us);
    EXPECT_EQ(cadence_limited.deadline, now + 2500us);
    EXPECT_FALSE(cadence_limited.limited_by_hard_cap);

    const auto exact_minimum = host_sbs_same_frame_poll_plan(
      true,
      false,
      now + 3250us,
      now
    );
    ASSERT_TRUE(exact_minimum.eligible);
    EXPECT_EQ(exact_minimum.budget, 250us);
    EXPECT_FALSE(exact_minimum.limited_by_hard_cap);

    const auto exact_hard_cap_boundary = host_sbs_same_frame_poll_plan(
      true,
      false,
      now + 11ms,
      now
    );
    ASSERT_TRUE(exact_hard_cap_boundary.eligible);
    EXPECT_EQ(exact_hard_cap_boundary.budget, 8ms);
    EXPECT_TRUE(exact_hard_cap_boundary.limited_by_hard_cap);

    EXPECT_FALSE(host_sbs_same_frame_poll_plan(
                   true, false, now + 3249us, now
                 )
                   .eligible);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(
                   true, false, now + 2ms, now
                 )
                   .eligible);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(
                   false, false, now + 10ms, now
                 )
                   .eligible);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(
                   true, true, now + 10ms, now
                 )
                   .eligible);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(
                   true, false, std::nullopt, now
                 )
                   .eligible);
  }

  TEST(WindowsHostSbsSameFramePollTest, PriorCompletionAndNewSubmissionShareOneDeliveryDeadline) {
    using namespace std::chrono_literals;
    using platf::dxgi::detail::host_sbs_same_frame_poll_plan;

    const auto started = std::chrono::steady_clock::time_point {1s};
    const auto target = started + 20ms;
    const auto prior = host_sbs_same_frame_poll_plan(true, false, target, started);
    ASSERT_TRUE(prior.eligible);

    const auto followup = [&](auto elapsed) {
      return host_sbs_same_frame_poll_plan(true, false, target, started + elapsed, prior);
    };
    const auto remaining = followup(6ms);
    EXPECT_EQ(remaining.deadline, prior.deadline);
    EXPECT_EQ(remaining.budget, 2ms);
    EXPECT_TRUE(remaining.eligible);
    EXPECT_EQ(remaining.limited_by_hard_cap, prior.limited_by_hard_cap);

    EXPECT_TRUE(followup(7750us).eligible);
    EXPECT_FALSE(followup(7751us).eligible);
    const auto expired = followup(8ms);
    EXPECT_EQ(expired.deadline, prior.deadline);
    EXPECT_EQ(expired.budget, 0us);
    EXPECT_FALSE(expired.eligible);

    const auto unavailable = host_sbs_same_frame_poll_plan(true, true, target, started);
    EXPECT_FALSE(host_sbs_same_frame_poll_plan(
      true, false, target, started + 1ms, unavailable
    ).eligible);
  }

  TEST(WindowsHostSbsSameFramePollTest, HitWaitBucketsKeepExactIntervalBoundaries) {
    using namespace std::chrono_literals;
    using bucket_e =
      platf::dxgi::detail::host_sbs_same_frame_poll_hit_bucket_e;
    using platf::dxgi::detail::host_sbs_same_frame_poll_hit_bucket;

    EXPECT_EQ(host_sbs_same_frame_poll_hit_bucket(0us), bucket_e::within_2_ms);
    EXPECT_EQ(host_sbs_same_frame_poll_hit_bucket(2ms), bucket_e::within_2_ms);
    EXPECT_EQ(
      host_sbs_same_frame_poll_hit_bucket(2001us),
      bucket_e::between_2_and_2_5_ms
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_hit_bucket(2500us),
      bucket_e::between_2_and_2_5_ms
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_hit_bucket(2501us),
      bucket_e::between_2_5_and_3_ms
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_hit_bucket(3ms),
      bucket_e::between_2_5_and_3_ms
    );
    EXPECT_EQ(host_sbs_same_frame_poll_hit_bucket(3001us), bucket_e::over_3_ms);
  }


  TEST(WindowsHostSbsSameFramePollTest, ExactOwnerIsAdoptedOnlyAfterReadyMatch) {
    using decision_e =
      platf::dxgi::detail::host_sbs_same_frame_completion_e;
    using outcome_e =
      platf::dxgi::detail::host_sbs_same_frame_poll_outcome_e;
    using platf::dxgi::detail::host_sbs_same_frame_completion;
    using platf::dxgi::detail::host_sbs_same_frame_poll_outcome;

    EXPECT_EQ(
      host_sbs_same_frame_completion(false, false, 0u, 42u),
      decision_e::keep_pending
    );
    EXPECT_EQ(
      host_sbs_same_frame_completion(false, true, 42u, 42u),
      decision_e::keep_pending
    );
    EXPECT_EQ(
      host_sbs_same_frame_completion(true, true, 42u, 42u),
      decision_e::adopt_exact
    );
    EXPECT_EQ(
      host_sbs_same_frame_completion(true, true, 41u, 42u),
      decision_e::discard_ready
    );
    EXPECT_EQ(
      host_sbs_same_frame_completion(true, false, 42u, 42u),
      decision_e::discard_ready
    );

    EXPECT_EQ(
      host_sbs_same_frame_poll_outcome(true, false, false, decision_e::adopt_exact),
      outcome_e::immediate_hit
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_outcome(true, true, false, decision_e::adopt_exact),
      outcome_e::wait_hit
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_outcome(false, false, false, decision_e::keep_pending),
      outcome_e::cadence_ineligible_busy
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_outcome(true, true, true, decision_e::keep_pending),
      outcome_e::eligible_timeout
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_outcome(true, true, false, decision_e::discard_ready),
      outcome_e::ready_failure
    );
    EXPECT_EQ(
      host_sbs_same_frame_poll_outcome(true, false, false, decision_e::keep_pending),
      outcome_e::wait_unavailable_busy
    );
  }

  TEST(WindowsHostSbsAuthorityTest, SamplingRequiresAnEstimatorConsumer) {
    EXPECT_FALSE(
      platf::dxgi::detail::host_sbs_window_authority_observation_needed(
        false,
        true
      )
    );
    EXPECT_FALSE(
      platf::dxgi::detail::host_sbs_window_authority_observation_needed(
        true,
        false
      )
    );
    EXPECT_TRUE(
      platf::dxgi::detail::host_sbs_window_authority_observation_needed(
        true,
        true
      )
    );
  }

  TEST(WindowsHostSbsContentReuseTest, RenderRequiresEveryFailClosedGate) {
    using platf::dxgi::detail::host_sbs_cached_geometry_render_allowed;
    const auto authorized =
      platf::dxgi::detail::make_host_sbs_depth_reuse_authorization(
        platf::dxgi::detail::host_sbs_depth_reuse_kind_e::exact_content,
        10u,
        11u,
        true
      );
    const platf::dxgi::detail::host_sbs_depth_reuse_authorization_t denied;

    EXPECT_TRUE(host_sbs_cached_geometry_render_allowed(
      true, true, authorized, 10u, 11u, true
    ));
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      false, true, authorized, 10u, 11u, true
    ));
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      true, false, authorized, 10u, 11u, true
    ));
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      true, true, denied, 10u, 11u, true
    ));
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      true, true, authorized, 9u, 11u, true
    ));
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      true, true, authorized, 10u, 12u, true
    ));
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      true, true, authorized, 10u, 11u, false
    ));
  }

  TEST(WindowsHostSbsContentReuseTest, LatestLineageRetentionDoesNotAuthorizeRender) {
    using platf::dxgi::detail::host_sbs_cached_geometry_render_allowed;
    using platf::dxgi::detail::host_sbs_latest_v2_completion_retention_allowed;

    EXPECT_TRUE(host_sbs_latest_v2_completion_retention_allowed(true, true, true, true));
    EXPECT_FALSE(host_sbs_latest_v2_completion_retention_allowed(false, true, true, true));
    EXPECT_FALSE(host_sbs_latest_v2_completion_retention_allowed(true, false, true, true));
    EXPECT_FALSE(host_sbs_latest_v2_completion_retention_allowed(true, true, false, true));
    EXPECT_FALSE(host_sbs_latest_v2_completion_retention_allowed(
      true, true, true, false
    ));

    // Retained authenticated resources still fail closed without a current exact geometry match.
    EXPECT_FALSE(host_sbs_cached_geometry_render_allowed(
      true,
      true,
      {},
      10u,
      11u,
      true
    ));
  }


  TEST(WindowsHostSbsTelemetryTest, CachedOutputsDoNotCreateNewHealthPublications) {
    platf::dxgi::detail::host_sbs_telemetry_sample_gate_t gate;
    const auto copied_at = std::chrono::steady_clock::time_point {1s};
    ASSERT_TRUE(gate.accept(42u, copied_at));

    // Ten cursor-only or packed-repeat outputs still describe one GPU health sample.
    for (int output = 0; output < 10; ++output) {
      EXPECT_FALSE(gate.accept(42u, copied_at));
    }

    // Frame IDs alone cannot identify a copy: the same frame may be sampled again.
    EXPECT_TRUE(gate.accept(42u, copied_at + 1ms));
    EXPECT_FALSE(gate.accept(42u, copied_at + 1ms));
    // Nor can time alone identify it: distinct frames may share a clock tick.
    EXPECT_TRUE(gate.accept(43u, copied_at + 1ms));
    EXPECT_FALSE(gate.accept(43u, copied_at + 1ms));
  }

  TEST(WindowsHostSbsTelemetryTest, FailureAndGenerationResetAllowHealthRecovery) {
    platf::dxgi::detail::host_sbs_telemetry_sample_gate_t gate;
    const auto copied_at = std::chrono::steady_clock::time_point {1s};
    ASSERT_TRUE(gate.accept(42u, copied_at));
    EXPECT_FALSE(gate.accept(42u, copied_at));

    // Failure has superseded the ready snapshot on the wire. Recovery must be published.
    gate.reset();
    EXPECT_TRUE(gate.accept(42u, copied_at));
    EXPECT_FALSE(gate.accept(42u, copied_at));

    // Reinitializing the pipeline starts a new telemetry generation, even for the same key.
    gate.reset();
    EXPECT_TRUE(gate.accept(42u, copied_at));
    EXPECT_FALSE(gate.accept(42u, copied_at));
  }

  TEST(WindowsHostSbsCompletedSourceTest, SettingChangeReprocessesStillCaptureAndUnchangedRoiOnce) {
    using namespace platf::dxgi::detail;
    const auto captured = std::chrono::steady_clock::now();
    const host_sbs_completed_source_proof_t completed {11u, captured, true};
    host_sbs_source_admission_t admission {
      .pipeline_active = true, .parallax_v2_renderer = true, .setting_changed = true,
    };
    EXPECT_FALSE(admission.ddup_reuse_allowed(captured));
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, completed, completed), host_sbs_completed_source_action_e::observe);
    admission.setting_changed = false;
    EXPECT_TRUE(admission.ddup_reuse_allowed(captured));
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, {}, completed), host_sbs_completed_source_action_e::repeat_packed);
  }

  TEST(WindowsHostSbsCompletedSourceTest, TextReportedLateReprocessesStillCaptureOnceAndMayKeepItsDepth) {
    using namespace platf::dxgi::detail;
    const auto captured = std::chrono::steady_clock::now();
    const host_sbs_completed_source_proof_t completed {11u, captured, true};
    host_sbs_source_admission_t admission {
      .pipeline_active = true, .parallax_v2_renderer = true, .text_changed = true,
    };
    // The converter repeats a finished picture only while it may reuse the capture's content.
    const auto finished = [&] {
      return host_sbs_completed_source_proof_t {11u, captured, admission.ddup_reuse_allowed(captured)};
    };
    // Its completion has just come in: it is drawn. After that the text is missing from the
    // finished picture, which is submitted again instead of being repeated.
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, completed, finished()), host_sbs_completed_source_action_e::render_matched);
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, {}, finished()), host_sbs_completed_source_action_e::observe);
    // Unlike a retry, new text leaves the detector to decide whether the depth is kept. It is
    // no edit of the depth setting either.
    EXPECT_TRUE(admission.detector_allowed(captured, false));
    EXPECT_FALSE(admission.detector_allowed({}, false));
    EXPECT_FALSE(admission.setting_edit(false, false));
    admission.setting_changed = true;
    EXPECT_FALSE(admission.detector_allowed(captured, false));
    EXPECT_TRUE(admission.detector_allowed(captured, admission.setting_edit(false, false)));
    admission.setting_changed = false;
    // Submitted: the still picture is repeated again.
    admission.text_changed = false;
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, {}, finished()), host_sbs_completed_source_action_e::repeat_packed);
  }

  TEST(WindowsHostSbsCompletedSourceTest, TextGameFollowsGameOwnerIndependentlyOfHostDepth) {
    using platf::dxgi::detail::requested_depth;
    config::video_t::sbs_t settings;
    // The evaluator and the offline pass have no running setting.
    settings.depth = {6.5f, 1.2f};
    EXPECT_EQ(requested_depth(settings, false), settings.depth);
    EXPECT_EQ(requested_depth(settings, true), settings.depth);
    settings.live_depth = std::make_shared<stereo_depth::live_t>(stereo_depth::setting_t {4.f, 2.f});
    settings.live_game_depth = std::make_shared<stereo_depth::live_t>();
    EXPECT_EQ(requested_depth(settings, false), (stereo_depth::setting_t {4.f, 2.f}));
    EXPECT_EQ(requested_depth(settings, true), stereo_depth::setting_t {});
    settings.live_game_depth->store({3.f, 1.f});
    EXPECT_EQ(requested_depth(settings, true), (stereo_depth::setting_t {3.f, 1.f}));
    EXPECT_EQ(requested_depth(settings, false), (stereo_depth::setting_t {4.f, 2.f}));
  }

  TEST(WindowsHostSbsCompletedSourceTest, HeldExportPollsUntilTheCurrentSettingWasDrawn) {
    using platf::dxgi::detail::packed_setting_pending;
    config::video_t::sbs_t settings;
    const stereo_depth::setting_t first {5.f, 0.f}, drag {5.f, 1.2f};
    settings.live_game_depth = std::make_shared<stereo_depth::live_t>(first);
    EXPECT_FALSE(packed_setting_pending(settings, std::nullopt));
    EXPECT_FALSE(packed_setting_pending(settings, first));
    settings.live_game_depth->store(drag);
    EXPECT_TRUE(packed_setting_pending(settings, first));
    EXPECT_FALSE(packed_setting_pending(settings, drag));
    settings.live_game_depth->store({6.f, 1.2f});
    EXPECT_TRUE(packed_setting_pending(settings, drag));
  }

  TEST(WindowsHostSbsCompletedSourceTest, HostAndTextGameSettingEditMayCompareRawDepthButNeverRedeliversOldGeometry) {
    using namespace platf::dxgi::detail;
    const auto captured = std::chrono::steady_clock::now();
    const stereo_depth::setting_t start;
    for (const bool game : {false, true}) {
      config::video_t::sbs_t settings;
      settings.live_depth = std::make_shared<stereo_depth::live_t>(start);
      settings.live_game_depth = std::make_shared<stereo_depth::live_t>(start);
      for (const auto edit : {stereo_depth::setting_t {6.f, 0.f},
                              stereo_depth::setting_t {5.f, 1.5f},
                              stereo_depth::setting_t {0.f, 0.f}}) {
        (game ? settings.live_game_depth : settings.live_depth)->store(edit);
        ASSERT_EQ(requested_depth(settings, game), edit);
        ASSERT_EQ(requested_depth(settings, !game), start);
        host_sbs_source_admission_t a {
          .pipeline_active = true, .parallax_v2_renderer = true,
          .setting_changed = requested_depth(settings, game) != start,
        };
        const bool editing = a.setting_edit(false, false);
        EXPECT_TRUE(editing);
        EXPECT_FALSE(a.ddup_reuse_allowed(captured));
        EXPECT_FALSE(a.completed_source_allowed());
        EXPECT_TRUE(a.detector_allowed(captured, editing));
        EXPECT_FALSE(a.detector_allowed({}, editing));
        EXPECT_FALSE(a.detector_allowed(captured, a.setting_edit(true, false)));
        EXPECT_FALSE(a.detector_allowed(captured, a.setting_edit(false, true)));
        a.authority_reprocess_pending = true;
        EXPECT_FALSE(a.detector_allowed(captured, editing));
        a.authority_reprocess_pending = false;
        a.snapshot_debug_inputs = true;
        EXPECT_FALSE(a.detector_allowed(captured, editing));
      }
    }
  }

  TEST(WindowsHostSbsCompletedSourceTest, PackedRedeliveryKeepsHeldAnalysisWithoutAnExpiration) {
    using namespace std::chrono_literals;
    using action_e = platf::dxgi::detail::host_sbs_completed_source_action_e;
    using proof_t = platf::dxgi::detail::host_sbs_completed_source_proof_t;
    using platf::dxgi::detail::host_sbs_completed_source_action;
    const platf::dxgi::detail::host_sbs_source_admission_t admission {
      .pipeline_active = true, .parallax_v2_renderer = true,
    };
    namespace receipts = models::host_sbs_gpu_completion_receipt;
    const auto captured = std::chrono::steady_clock::time_point {1100ms};
    const receipts::receipt_t publication {
      .expected = {
        .estimator_generation = 1u, .publication_sequence = 2u,
        .frame_id = 11u, .transaction_token = 11u, .domain_tag = 1u,
        .observation_timestamp_us = 1100000u, .baseline_frame_id = 10u,
        .width = 320u, .height = 180u, .expected_work = 2u,
        .submission_class = receipts::submission_class_e::gpu_undecided,
      },
      .depth = receipts::depth_disposition_e::reuse,
      .geometry_valid = true, .depth_owner_valid = true,
      .depth_owner_frame_id = 10u, .depth_owner_timestamp_us = 1000000u,
      // A reuse keeps its depth owner (10) and observes its own frame's text (11).
      .subtitle = receipts::subtitle_disposition_e::abstention,
      .subtitle_frame_id = 11u, .subtitle_domain_tag = 1u,
    };
    const proof_t completed {11u, captured, true};
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, completed, {}), action_e::render_matched);
    for (unsigned repeat = 0; repeat < 1000u; ++repeat) {
      EXPECT_EQ(host_sbs_completed_source_action(captured, admission, {}, completed), action_e::repeat_packed);
    }
    EXPECT_EQ(host_sbs_completed_source_action(captured + 40ms, admission, {}, completed), action_e::observe);
    // Even after long idle time, a new eligible dirty image goes to the detector. Time and
    // delivery count never force a full update of the legally kept depth.
    const auto changed = models::make_gpu_adaptive_request(
      1012u, true, &publication, publication.expected, 3601140000u
    );
    EXPECT_TRUE(changed.authorize_gpu_undecided_reuse);
    EXPECT_EQ(changed.baseline_frame_id, 10u);
    EXPECT_EQ(models::classify_gpu_adaptive_submission(1012u, changed, false, true),
              models::gpu_adaptive_submission_class_e::gpu_undecided);
  }

  TEST(WindowsHostSbsCompletedSourceTest, CursorAndContentChangesCannotReusePackedPixels) {
    using namespace std::chrono_literals;
    using action_e = platf::dxgi::detail::host_sbs_completed_source_action_e;
    using proof_t = platf::dxgi::detail::host_sbs_completed_source_proof_t;
    using platf::dxgi::detail::host_sbs_completed_source_action;
    const platf::dxgi::detail::host_sbs_source_admission_t admission {
      .pipeline_active = true, .parallax_v2_renderer = true,
    };
    const auto content = std::chrono::steady_clock::time_point {1s};
    const proof_t packed {11u, content, true};
    const auto cursor_only = platf::dxgi::detail::select_ddup_timestamps<std::chrono::steady_clock::time_point>(
      std::nullopt,
      content + 10ms,
      content
    );
    ASSERT_EQ(cursor_only.content_timestamp, content);
    ASSERT_NE(cursor_only.presentation_timestamp, packed.source_timestamp);
    EXPECT_EQ(host_sbs_completed_source_action(cursor_only.presentation_timestamp, admission, {}, packed), action_e::observe);
    const auto changed = platf::dxgi::detail::select_ddup_timestamps<std::chrono::steady_clock::time_point>(
      content + 20ms,
      std::nullopt,
      content
    );
    EXPECT_EQ(host_sbs_completed_source_action(changed.presentation_timestamp, admission, {}, packed), action_e::observe);
    // A stale source may not replay a newer image or conceal a source-clock regression either.
    EXPECT_EQ(host_sbs_completed_source_action(content - 1ms, admission, {}, packed), action_e::observe);
  }

  TEST(WindowsHostSbsCompletedSourceTest, MissingIdentityAndRevokedRouteFailOpenToObservation) {
    using namespace std::chrono_literals;
    using action_e = platf::dxgi::detail::host_sbs_completed_source_action_e;
    using proof_t = platf::dxgi::detail::host_sbs_completed_source_proof_t;
    using platf::dxgi::detail::host_sbs_completed_source_action;
    const platf::dxgi::detail::host_sbs_source_admission_t admission {
      .pipeline_active = true, .parallax_v2_renderer = true,
    };
    const auto captured = std::chrono::steady_clock::time_point {1s};
    const proof_t valid {11u, captured, true};
    for (const auto &invalid : {
           proof_t {0u, captured, true},
           proof_t {11u, std::nullopt, true},
           proof_t {11u, captured, false},
         }) {
      EXPECT_EQ(host_sbs_completed_source_action(captured, admission, invalid, {}), action_e::observe);
      EXPECT_EQ(host_sbs_completed_source_action(captured, admission, {}, invalid), action_e::observe);
    }
    EXPECT_EQ(host_sbs_completed_source_action(std::nullopt, admission, valid, valid), action_e::observe);
    // Dump/reprocess, terminal producer, interactive move/size, or an unlatched renderer closes
    // the same production retention gate regardless of which existing pixels are available.
    EXPECT_EQ(host_sbs_completed_source_action(captured, {}, valid, valid), action_e::observe);
    EXPECT_EQ(host_sbs_completed_source_action(captured, admission, valid, valid), action_e::render_matched);
  }

  TEST(WindowsHostSbsCompletedSourceTest, WgcCompletionDoesNotRequireContentClockOrDamage) {
    using namespace std::chrono_literals;
    namespace detail = platf::dxgi::detail;
    const detail::host_sbs_source_admission_t admission {
      .pipeline_active = true, .parallax_v2_renderer = true,
    };
    // These are the actual metadata supplied by display_wgc_vram_t::snapshot(): an immutable
    // presentation identity, no LastPresentTime-equivalent content clock, and no DDup history.
    const auto captured = std::chrono::steady_clock::time_point {1s};
    const std::optional<std::chrono::steady_clock::time_point> content_timestamp;
    const std::optional<detail::ddup_damage_snapshot_t> damage;
    const detail::host_sbs_completed_source_proof_t completion {11u, captured, true};

    EXPECT_FALSE(admission.ddup_reuse_allowed(content_timestamp));
    EXPECT_EQ(detail::classify_host_sbs_ddup_reuse(
                content_timestamp, damage, false, RECT {0, 0, 1920, 1080},
                content_timestamp, damage),
              detail::host_sbs_ddup_reuse_proof_e::none);
    // Finishing the retained root must render it without submitting the same WGC image again.
    EXPECT_EQ(detail::host_sbs_completed_source_action(captured, admission, completion, {}),
              detail::host_sbs_completed_source_action_e::render_matched);
    // Missing DDup proof remains insufficient to carry that completion onto a new image.
    EXPECT_EQ(detail::host_sbs_completed_source_action(captured + 10ms, admission, completion, {}),
              detail::host_sbs_completed_source_action_e::observe);
  }

  TEST(WindowsHostSbsCompletedSourceTest, WgcCompletionPreservesEveryRetentionRevocation) {
    using namespace std::chrono_literals;
    namespace detail = platf::dxgi::detail;
    using admission_t = detail::host_sbs_source_admission_t;
    const admission_t admission {.pipeline_active = true, .parallax_v2_renderer = true};
    const auto captured = std::chrono::steady_clock::time_point {1s};
    const detail::host_sbs_completed_source_proof_t completion {11u, captured, true};
    const auto expect_blocked = [&](const admission_t &blocked) {
      EXPECT_EQ(detail::host_sbs_completed_source_action(captured, blocked, completion, {}),
                detail::host_sbs_completed_source_action_e::observe);
    };
    for (const auto flag : {
           &admission_t::snapshot_debug_inputs,
           &admission_t::authority_reprocess_pending,
           &admission_t::producer_terminal,
           &admission_t::interactive_move_size,
         }) {
      auto blocked = admission;
      blocked.*flag = true;
      expect_blocked(blocked);
    }
    for (const auto flag : {&admission_t::pipeline_active, &admission_t::parallax_v2_renderer}) {
      auto blocked = admission;
      blocked.*flag = false;
      expect_blocked(blocked);
    }
    auto revoked_route = completion;
    revoked_route.route_matches = false;
    EXPECT_EQ(detail::host_sbs_completed_source_action(captured, admission, revoked_route, {}),
              detail::host_sbs_completed_source_action_e::observe);
  }


  TEST(WindowsHostSbsContentReuseTest, LatestLineageResetCoversAuthorityAndAliasRevocation) {
    using platf::dxgi::detail::host_sbs_latest_v2_lineage_reset_required;

    EXPECT_FALSE(host_sbs_latest_v2_lineage_reset_required(
      false, false, true, true, true
    ));
    EXPECT_FALSE(host_sbs_latest_v2_lineage_reset_required(
      true, true, false, false, false
    ));
    EXPECT_TRUE(host_sbs_latest_v2_lineage_reset_required(
      true, false, false, false, false
    ));
    EXPECT_TRUE(host_sbs_latest_v2_lineage_reset_required(
      true, true, true, false, false
    ));
    EXPECT_TRUE(host_sbs_latest_v2_lineage_reset_required(
      true, true, false, true, false
    ));
    EXPECT_TRUE(host_sbs_latest_v2_lineage_reset_required(
      true, true, false, false, true
    ));
  }

  TEST(WindowsHostSbsContentReuseTest, ExactContentHasNoDeliveryCountOrClockExpiry) {
    using namespace platf::dxgi::detail;
    using namespace std::chrono_literals;
    const auto original = std::chrono::steady_clock::time_point {1s};
    const RECT full_source {0, 0, 3840, 2160};
    for (const std::uint64_t delivery : {42u, 1000u, 1000000u}) {
      const auto proof = classify_host_sbs_ddup_reuse(
        original,
        std::nullopt,
        false,
        full_source,
        original,
        std::nullopt
      );
      const auto authorization = select_host_sbs_cached_depth_reuse(proof, 40u, delivery);
      EXPECT_TRUE(authorization.valid());
      EXPECT_TRUE(host_sbs_cached_geometry_render_allowed(
        true,
        true,
        authorization,
        40u,
        delivery,
        true
      ));
      // The exact-current color branch restamps only presentation attribution. An hour-old
      // inference is not stale when its current input has an independent unchanged proof.
      EXPECT_TRUE(models::host_sbs_matched_completion_is_current(true, 1h));
    }
    EXPECT_EQ(classify_host_sbs_ddup_reuse(original, std::nullopt, false, full_source, original + 1h, std::nullopt), host_sbs_ddup_reuse_proof_e::none);
  }

  TEST(WindowsHostSbsContentReuseTest, TypedAuthorizationRequiresExactProofAndIdentity) {
    using kind_e = platf::dxgi::detail::host_sbs_depth_reuse_kind_e;
    using proof_e = platf::dxgi::detail::host_sbs_ddup_reuse_proof_e;
    using platf::dxgi::detail::select_host_sbs_cached_depth_reuse;

    const auto exact = select_host_sbs_cached_depth_reuse(
      proof_e::content_clock, 40u, 42u
    );
    EXPECT_TRUE(exact.valid());
    EXPECT_EQ(exact.kind, kind_e::exact_content);

    const auto roi = select_host_sbs_cached_depth_reuse(
      proof_e::roi_damage, 40u, 42u
    );
    EXPECT_TRUE(roi.valid());
    EXPECT_EQ(roi.kind, kind_e::exact_roi_damage);

    const auto denied = select_host_sbs_cached_depth_reuse(
      proof_e::none, 40u, 42u
    );
    EXPECT_FALSE(denied.valid());

    auto malformed = exact;
    malformed.text_mask_safe = false;
    EXPECT_FALSE(malformed.valid());
    malformed = exact;
    malformed.current_frame_id = malformed.baseline_frame_id;
    EXPECT_FALSE(malformed.valid());
  }




  TEST(WindowsUploadedValueStateTest, CommitsOnlyExplicitlyAcceptedValue) {
    platf::dxgi::detail::uploaded_value_state_t<std::array<int, 3>> state;
    constexpr std::array first {1, 2, 3};
    constexpr std::array second {1, 2, 4};

    EXPECT_FALSE(state.is_current(first));
    state.commit(first);
    EXPECT_TRUE(state.is_current(first));
    EXPECT_FALSE(state.is_current(second));
    state.reset();
    EXPECT_FALSE(state.is_current(first));
  }

  struct fake_desktop_retry_operations_t {
    std::vector<bool> attempt_results;
    bool synchronization_result = true;
    std::size_t attempt_count = 0;
    std::size_t synchronization_count = 0;

    bool attempt() {
      const auto result = attempt_results.at(attempt_count);
      ++attempt_count;
      return result;
    }

    bool synchronize() {
      ++synchronization_count;
      return synchronization_result;
    }
  };

  struct fake_desktop_handle_operations_t {
    std::uintptr_t candidate = 2;
    bool set_succeeds = true;
    std::vector<std::string> calls;

    std::uintptr_t open_input_desktop() {
      calls.emplace_back("open:" + std::to_string(candidate));
      return candidate;
    }

    bool set_thread_desktop(std::uintptr_t desktop) {
      calls.emplace_back("set:" + std::to_string(desktop));
      return set_succeeds;
    }

    void close_desktop(std::uintptr_t desktop) {
      calls.emplace_back("close:" + std::to_string(desktop));
    }
  };

  TEST(WindowsQpcTimeTest, ConvertsPerformanceCounterTicksToNanoseconds) {
    LARGE_INTEGER frequency {};
    ASSERT_TRUE(QueryPerformanceFrequency(&frequency));
    ASSERT_GT(frequency.QuadPart, 0);

    EXPECT_NEAR(
      platf::qpc_time_difference(frequency.QuadPart, 0).count(),
      1'000'000'000LL,
      1LL
    );
    EXPECT_NEAR(
      platf::qpc_time_difference(0, frequency.QuadPart).count(),
      -1'000'000'000LL,
      1LL
    );
  }

  struct fake_token_job_launch_operations_t {
    bool assignment_succeeds = true;
    bool resume_succeeds = true;
    DWORD failure = ERROR_ACCESS_DENIED;
    std::vector<std::string> calls;

    bool assign_to_job() {
      calls.emplace_back("assign");
      return assignment_succeeds;
    }

    bool resume_initial_thread() {
      calls.emplace_back("resume");
      return resume_succeeds;
    }

    DWORD last_error() {
      calls.emplace_back("last-error");
      return failure;
    }

    void terminate_process(const DWORD exit_code) {
      calls.emplace_back("terminate:" + std::to_string(exit_code));
    }

    void close_initial_thread() {
      calls.emplace_back("close-thread");
    }

    void close_process() {
      calls.emplace_back("close-process");
    }
  };

  struct fake_explorer_restart_operations_t {
    std::optional<platf::explorer_restart_result_e> preflight_failure;
    bool terminate_succeeds = true;
    bool exit_succeeds = true;
    bool automatic_replacement = false;
    bool replacement_before_launch = false;
    bool launch_succeeds = true;
    bool fallback_replacement = true;
    std::vector<std::string> calls;

    std::optional<platf::explorer_restart_result_e> preflight() {
      calls.emplace_back("preflight");
      return preflight_failure;
    }

    bool terminate_exact_shell() {
      calls.emplace_back("terminate");
      return terminate_succeeds;
    }

    bool wait_for_old_shell_exit() {
      calls.emplace_back("wait-exit");
      return exit_succeeds;
    }

    bool wait_for_replacement(bool after_fallback_launch) {
      calls.emplace_back(after_fallback_launch ? "wait-fallback" : "wait-auto");
      return after_fallback_launch ? fallback_replacement : automatic_replacement;
    }

    bool replacement_present_now() {
      calls.emplace_back("check-before-launch");
      return replacement_before_launch;
    }

    bool launch_captured_shell() {
      calls.emplace_back("launch");
      return launch_succeeds;
    }
  };

  MOUSEKEYS sample_mouse_keys_state() {
    MOUSEKEYS state {};
    state.cbSize = sizeof(state);
    state.dwFlags = MKF_MODIFIERS;
    state.iMaxSpeed = 37;
    state.iTimeToMaxSpeed = 1400;
    state.iCtrlSpeed = 3;
    return state;
  }

  void expect_same_mouse_keys_state(const MOUSEKEYS &actual, const MOUSEKEYS &expected) {
    EXPECT_EQ(actual.cbSize, expected.cbSize);
    EXPECT_EQ(actual.dwFlags, expected.dwFlags);
    EXPECT_EQ(actual.iMaxSpeed, expected.iMaxSpeed);
    EXPECT_EQ(actual.iTimeToMaxSpeed, expected.iTimeToMaxSpeed);
    EXPECT_EQ(actual.iCtrlSpeed, expected.iCtrlSpeed);
    EXPECT_EQ(actual.dwReserved1, expected.dwReserved1);
    EXPECT_EQ(actual.dwReserved2, expected.dwReserved2);
  }

  std::optional<std::string> token_sid(HANDLE token) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (bytes == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
      return std::nullopt;
    }
    std::vector<std::byte> buffer(bytes);
    if (!GetTokenInformation(
          token,
          TokenUser,
          buffer.data(),
          static_cast<DWORD>(buffer.size()),
          &bytes
        )) {
      return std::nullopt;
    }
    const auto token_user = reinterpret_cast<const TOKEN_USER *>(buffer.data());
    LPWSTR sid_text = nullptr;
    if (!ConvertSidToStringSidW(token_user->User.Sid, &sid_text) || !sid_text) {
      return std::nullopt;
    }
    auto sid_text_guard = util::fail_guard([&]() {
      LocalFree(sid_text);
    });
    return platf::to_utf8(sid_text);
  }
}  // namespace

TEST(WindowsInputDesktopRetryTest, DoesNotSynchronizeAfterImmediateSuccess) {
  fake_desktop_retry_operations_t operations {{true}};

  EXPECT_TRUE(platf::detail::run_with_desktop_retry([&]() {
    return operations.attempt();
  },
                                                    [&]() {
                                                      return operations.synchronize();
                                                    }));
  EXPECT_EQ(operations.attempt_count, 1u);
  EXPECT_EQ(operations.synchronization_count, 0u);
}

TEST(WindowsInputDesktopRetryTest, RetriesExactlyOnceAfterSuccessfulSynchronization) {
  fake_desktop_retry_operations_t operations {{false, false}};

  EXPECT_FALSE(platf::detail::run_with_desktop_retry([&]() {
    return operations.attempt();
  },
                                                     [&]() {
                                                       return operations.synchronize();
                                                     }));
  EXPECT_EQ(operations.attempt_count, 2u);
  EXPECT_EQ(operations.synchronization_count, 1u);
}

TEST(WindowsInputDesktopRetryTest, DoesNotRetryWhenSynchronizationFails) {
  fake_desktop_retry_operations_t operations {{false}};
  operations.synchronization_result = false;

  EXPECT_FALSE(platf::detail::run_with_desktop_retry([&]() {
    return operations.attempt();
  },
                                                     [&]() {
                                                       return operations.synchronize();
                                                     }));
  EXPECT_EQ(operations.attempt_count, 1u);
  EXPECT_EQ(operations.synchronization_count, 1u);
}

TEST(WindowsInputDesktopRetryTest, RetainsSuccessfulDesktopAndClosesSupersededHandle) {
  std::uintptr_t active = 1;
  fake_desktop_handle_operations_t operations;

  EXPECT_TRUE(platf::detail::replace_thread_desktop_handle(active, operations));
  EXPECT_EQ(active, 2u);
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {"open:2", "set:2", "close:1"})
  );
}

TEST(WindowsInputDesktopRetryTest, ClosesFailedCandidateAndPreservesActiveHandle) {
  std::uintptr_t active = 1;
  fake_desktop_handle_operations_t operations;
  operations.set_succeeds = false;

  EXPECT_FALSE(platf::detail::replace_thread_desktop_handle(active, operations));
  EXPECT_EQ(active, 1u);
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {"open:2", "set:2", "close:2"})
  );
}

TEST(ExplorerRestartControllerTest, AcceptsWindowsAutomaticRestartWithoutLaunchingAgain) {
  fake_explorer_restart_operations_t operations;
  operations.automatic_replacement = true;

  EXPECT_EQ(
    platf::detail::run_explorer_restart(operations),
    platf::explorer_restart_result_e::restarted_automatically
  );
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {
      "preflight",
      "terminate",
      "wait-exit",
      "wait-auto",
    })
  );
}

TEST(ExplorerRestartControllerTest, LaunchesExactlyOneFallbackAfterAutoRestartTimeout) {
  fake_explorer_restart_operations_t operations;

  EXPECT_EQ(
    platf::detail::run_explorer_restart(operations),
    platf::explorer_restart_result_e::relaunched
  );
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {
      "preflight",
      "terminate",
      "wait-exit",
      "wait-auto",
      "check-before-launch",
      "launch",
      "wait-fallback",
    })
  );
  EXPECT_EQ(
    std::ranges::count(operations.calls, "launch"),
    1
  );
}

TEST(ExplorerRestartControllerTest, CoalescesALateAutomaticRestartBeforeFallbackLaunch) {
  fake_explorer_restart_operations_t operations;
  operations.replacement_before_launch = true;

  EXPECT_EQ(
    platf::detail::run_explorer_restart(operations),
    platf::explorer_restart_result_e::restarted_automatically
  );
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {
      "preflight",
      "terminate",
      "wait-exit",
      "wait-auto",
      "check-before-launch",
      "wait-fallback",
    })
  );
  EXPECT_EQ(std::ranges::count(operations.calls, "launch"), 0);
}

TEST(ExplorerRestartControllerTest, NeverLaunchesWhenPreflightKillOrExitFails) {
  {
    fake_explorer_restart_operations_t operations;
    operations.preflight_failure =
      platf::explorer_restart_result_e::skipped_identity;
    EXPECT_EQ(
      platf::detail::run_explorer_restart(operations),
      platf::explorer_restart_result_e::skipped_identity
    );
    EXPECT_EQ(operations.calls, (std::vector<std::string> {"preflight"}));
  }
  {
    fake_explorer_restart_operations_t operations;
    operations.terminate_succeeds = false;
    EXPECT_EQ(
      platf::detail::run_explorer_restart(operations),
      platf::explorer_restart_result_e::terminate_failed
    );
    EXPECT_EQ(
      operations.calls,
      (std::vector<std::string> {"preflight", "terminate"})
    );
  }
  {
    fake_explorer_restart_operations_t operations;
    operations.exit_succeeds = false;
    EXPECT_EQ(
      platf::detail::run_explorer_restart(operations),
      platf::explorer_restart_result_e::exit_timeout
    );
    EXPECT_EQ(
      operations.calls,
      (std::vector<std::string> {"preflight", "terminate", "wait-exit"})
    );
  }
}

TEST(ExplorerRestartControllerTest, ReportsFallbackLaunchAndReplacementFailures) {
  {
    fake_explorer_restart_operations_t operations;
    operations.launch_succeeds = false;
    EXPECT_EQ(
      platf::detail::run_explorer_restart(operations),
      platf::explorer_restart_result_e::relaunch_failed
    );
    EXPECT_EQ(operations.calls.back(), "launch");
  }
  {
    fake_explorer_restart_operations_t operations;
    operations.fallback_replacement = false;
    EXPECT_EQ(
      platf::detail::run_explorer_restart(operations),
      platf::explorer_restart_result_e::replacement_timeout
    );
    EXPECT_EQ(operations.calls.back(), "wait-fallback");
    EXPECT_EQ(std::ranges::count(operations.calls, "launch"), 1);
  }
}

TEST(MouseKeysControllerTest, EnablesOnceAndRestoresTheExactPreviousState) {
  platf::detail::mouse_keys_controller_t controller;
  const auto original = sample_mouse_keys_state();
  MOUSEKEYS applied {};

  EXPECT_TRUE(controller.refresh(
    false,
    [&](MOUSEKEYS &state) {
      state = original;
      return true;
    },
    [&](MOUSEKEYS &state) {
      applied = state;
      return true;
    }
  ));
  EXPECT_TRUE(controller.enabled_by_host());
  EXPECT_EQ(applied.dwFlags & (MKF_MOUSEKEYSON | MKF_AVAILABLE), MKF_MOUSEKEYSON | MKF_AVAILABLE);
  EXPECT_EQ(applied.dwFlags & MKF_MODIFIERS, MKF_MODIFIERS);
  EXPECT_EQ(applied.iMaxSpeed, original.iMaxSpeed);
  EXPECT_EQ(applied.iTimeToMaxSpeed, original.iTimeToMaxSpeed);
  EXPECT_EQ(applied.iCtrlSpeed, original.iCtrlSpeed);

  EXPECT_FALSE(controller.refresh(
    false,
    [](MOUSEKEYS &) {
      ADD_FAILURE() << "The saved state must not be queried again";
      return false;
    },
    [](MOUSEKEYS &) {
      ADD_FAILURE() << "Mouse Keys must not be enabled twice";
      return false;
    }
  ));

  EXPECT_FALSE(controller.restore([](MOUSEKEYS &) {
    return false;
  }));
  EXPECT_TRUE(controller.enabled_by_host());

  MOUSEKEYS restored {};
  EXPECT_TRUE(controller.restore([&](MOUSEKEYS &state) {
    restored = state;
    return true;
  }));
  EXPECT_FALSE(controller.enabled_by_host());
  expect_same_mouse_keys_state(restored, original);
}

TEST(MouseKeysControllerTest, LeavesExistingOrUnavailableStateAlone) {
  platf::detail::mouse_keys_controller_t controller;
  int getter_calls = 0;
  int setter_calls = 0;

  EXPECT_FALSE(controller.refresh(
    true,
    [&](MOUSEKEYS &) {
      ++getter_calls;
      return true;
    },
    [&](MOUSEKEYS &) {
      ++setter_calls;
      return true;
    }
  ));
  EXPECT_EQ(getter_calls, 0);
  EXPECT_EQ(setter_calls, 0);

  EXPECT_FALSE(controller.refresh(
    false,
    [&](MOUSEKEYS &state) {
      ++getter_calls;
      state = sample_mouse_keys_state();
      state.dwFlags |= MKF_MOUSEKEYSON | MKF_AVAILABLE;
      return true;
    },
    [&](MOUSEKEYS &) {
      ++setter_calls;
      return true;
    }
  ));
  EXPECT_EQ(getter_calls, 1);
  EXPECT_EQ(setter_calls, 0);
  EXPECT_FALSE(controller.enabled_by_host());
}

TEST(MouseKeysControllerTest, RetriesAfterQueryOrEnableFailures) {
  platf::detail::mouse_keys_controller_t controller;
  const auto original = sample_mouse_keys_state();

  EXPECT_FALSE(controller.refresh(
    false,
    [](MOUSEKEYS &) {
      return false;
    },
    [](MOUSEKEYS &) {
      ADD_FAILURE() << "Setter must not run after a query failure";
      return false;
    }
  ));
  EXPECT_FALSE(controller.enabled_by_host());

  EXPECT_FALSE(controller.refresh(
    false,
    [&](MOUSEKEYS &state) {
      state = original;
      return true;
    },
    [](MOUSEKEYS &) {
      return false;
    }
  ));
  EXPECT_FALSE(controller.enabled_by_host());

  EXPECT_TRUE(controller.refresh(
    false,
    [&](MOUSEKEYS &state) {
      state = original;
      return true;
    },
    [](MOUSEKEYS &) {
      return true;
    }
  ));
  EXPECT_TRUE(controller.enabled_by_host());
}

TEST(UserLocalAppDataTest, MatchesTheCurrentOrLinkedStandardUserProfile) {
  DWORD process_session = 0;
  ASSERT_TRUE(ProcessIdToSessionId(GetCurrentProcessId(), &process_session));
  if (process_session != WTSGetActiveConsoleSessionId()) {
    GTEST_SKIP() << "This contract requires an interactive test process";
  }

  HANDLE process_token = nullptr;
  ASSERT_TRUE(OpenProcessToken(
    GetCurrentProcess(),
    TOKEN_QUERY,
    &process_token
  ));
  auto process_token_guard = util::fail_guard([&]() {
    CloseHandle(process_token);
  });

  TOKEN_ELEVATION_TYPE elevation_type {};
  DWORD returned = 0;
  ASSERT_TRUE(GetTokenInformation(
    process_token,
    TokenElevationType,
    &elevation_type,
    sizeof(elevation_type),
    &returned
  ));
  TOKEN_ELEVATION elevation {};
  ASSERT_TRUE(GetTokenInformation(
    process_token,
    TokenElevation,
    &elevation,
    sizeof(elevation),
    &returned
  ));
  if (
    elevation_type == TokenElevationTypeDefault &&
    elevation.TokenIsElevated != 0
  ) {
    GTEST_SKIP()
      << "A UAC-disabled administrator intentionally has no standard token";
  }

  HANDLE profile_token = nullptr;
  if (elevation_type == TokenElevationTypeFull) {
    TOKEN_LINKED_TOKEN linked {};
    ASSERT_TRUE(GetTokenInformation(
      process_token,
      TokenLinkedToken,
      &linked,
      sizeof(linked),
      &returned
    ));
    profile_token = linked.LinkedToken;
  }
  auto profile_token_guard = util::fail_guard([&]() {
    if (profile_token) {
      CloseHandle(profile_token);
    }
  });

  PWSTR expected_value = nullptr;
  ASSERT_TRUE(SUCCEEDED(SHGetKnownFolderPath(
    FOLDERID_LocalAppData,
    KF_FLAG_DEFAULT,
    profile_token,
    &expected_value
  )));
  ASSERT_NE(expected_value, nullptr);
  auto expected_value_guard = util::fail_guard([&]() {
    CoTaskMemFree(expected_value);
  });

  const auto actual = platf::user_local_appdata();
  ASSERT_FALSE(actual.empty());
  EXPECT_EQ(
    CompareStringOrdinal(
      actual.c_str(),
      -1,
      expected_value,
      -1,
      TRUE
    ),
    CSTR_EQUAL
  );
}

TEST(RunAsActiveUserTest, CanInspectTheUserProfileWithUsableImpersonation) {
  DWORD process_session = 0;
  ASSERT_TRUE(ProcessIdToSessionId(GetCurrentProcessId(), &process_session));
  if (process_session != WTSGetActiveConsoleSessionId()) {
    GTEST_SKIP() << "This contract requires an interactive test process";
  }

  HANDLE process_token = nullptr;
  ASSERT_TRUE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process_token));
  auto process_token_guard = util::fail_guard([&]() {
    CloseHandle(process_token);
  });
  TOKEN_ELEVATION process_elevation {};
  DWORD returned = 0;
  ASSERT_TRUE(GetTokenInformation(
    process_token,
    TokenElevation,
    &process_elevation,
    sizeof(process_elevation),
    &returned
  ));
  if (process_elevation.TokenIsElevated == 0) {
    GTEST_SKIP() << "The impersonation regression requires an elevated tray process";
  }

  const auto expected_user = platf::active_user_id();
  if (!expected_user) {
    GTEST_SKIP() << "Windows did not expose a validated active desktop user";
  }
  const auto profile = platf::user_local_appdata();
  ASSERT_FALSE(profile.empty());

  bool callback_called = false;
  const auto result = platf::run_as_active_user(
    [&]() {
      callback_called = true;

      HANDLE thread_token = nullptr;
      ASSERT_TRUE(OpenThreadToken(
        GetCurrentThread(),
        TOKEN_QUERY,
        TRUE,
        &thread_token
      ));
      auto thread_token_guard = util::fail_guard([&]() {
        CloseHandle(thread_token);
      });
      SECURITY_IMPERSONATION_LEVEL level = SecurityAnonymous;
      DWORD returned = 0;
      ASSERT_TRUE(GetTokenInformation(
        thread_token,
        TokenImpersonationLevel,
        &level,
        sizeof(level),
        &returned
      ));
      EXPECT_GE(level, SecurityImpersonation);

      TOKEN_ELEVATION elevation {};
      ASSERT_TRUE(GetTokenInformation(
        thread_token,
        TokenElevation,
        &elevation,
        sizeof(elevation),
        &returned
      ));
      EXPECT_EQ(elevation.TokenIsElevated, 0u);

      TOKEN_STATISTICS outer_statistics {};
      ASSERT_TRUE(GetTokenInformation(
        thread_token,
        TokenStatistics,
        &outer_statistics,
        sizeof(outer_statistics),
        &returned
      ));
      bool nested_callback_called = false;
      const auto nested_result = platf::run_as_active_user(
        [&]() {
          nested_callback_called = true;
        },
        expected_user
      );
      EXPECT_FALSE(nested_result);
      EXPECT_TRUE(nested_callback_called);

      HANDLE restored_thread_token = nullptr;
      ASSERT_TRUE(OpenThreadToken(
        GetCurrentThread(),
        TOKEN_QUERY,
        TRUE,
        &restored_thread_token
      ));
      auto restored_thread_token_guard = util::fail_guard([&]() {
        CloseHandle(restored_thread_token);
      });
      TOKEN_STATISTICS restored_statistics {};
      ASSERT_TRUE(GetTokenInformation(
        restored_thread_token,
        TokenStatistics,
        &restored_statistics,
        sizeof(restored_statistics),
        &returned
      ));
      EXPECT_EQ(restored_statistics.TokenId.HighPart, outer_statistics.TokenId.HighPart);
      EXPECT_EQ(restored_statistics.TokenId.LowPart, outer_statistics.TokenId.LowPart);

      HANDLE profile_handle = CreateFileW(
        profile.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr
      );
      ASSERT_NE(profile_handle, INVALID_HANDLE_VALUE)
        << "Win32 error " << GetLastError();
      CloseHandle(profile_handle);
    },
    expected_user
  );

  EXPECT_FALSE(result);
  EXPECT_TRUE(callback_called);
}

TEST(RunCommandUnelevatedTest, ElevatedTrayLaunchesProductionShapeStandardUserChild) {
  DWORD process_session = 0;
  ASSERT_TRUE(ProcessIdToSessionId(GetCurrentProcessId(), &process_session));
  if (process_session != WTSGetActiveConsoleSessionId()) {
    GTEST_SKIP() << "This contract requires an interactive test process";
  }

  HANDLE process_token = nullptr;
  ASSERT_TRUE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process_token));
  auto process_token_guard = util::fail_guard([&]() {
    CloseHandle(process_token);
  });
  TOKEN_ELEVATION process_elevation {};
  DWORD returned = 0;
  ASSERT_TRUE(GetTokenInformation(
    process_token,
    TokenElevation,
    &process_elevation,
    sizeof(process_elevation),
    &returned
  ));
  if (process_elevation.TokenIsElevated == 0) {
    GTEST_SKIP() << "The de-elevated launch regression requires an elevated tray process";
  }

  const auto expected_user = platf::active_user_id();
  if (!expected_user) {
    GTEST_SKIP() << "Windows did not expose a validated active desktop user";
  }

  std::vector<wchar_t> system_directory(MAX_PATH + 1, L'\0');
  const auto system_directory_size = GetSystemDirectoryW(
    system_directory.data(),
    static_cast<UINT>(system_directory.size())
  );
  ASSERT_GT(system_directory_size, 0u);
  ASSERT_LT(system_directory_size, system_directory.size());
  const std::filesystem::path ping =
    std::filesystem::path {system_directory.data()} / L"ping.exe";
  ASSERT_TRUE(std::filesystem::is_regular_file(ping));

  const auto command =
    std::string {"\""} + platf::to_utf8(ping.wstring()) +
    "\" 127.0.0.1 -n 6";
  boost::filesystem::path working_directory {
    platf::to_utf8(std::filesystem::path {system_directory.data()}.wstring())
  };
  auto environment = boost::this_process::environment();
  FILE *child_output = std::tmpfile();
  ASSERT_NE(child_output, nullptr);
  auto child_output_guard = util::fail_guard([&]() {
    std::fclose(child_output);
  });
  boost::process::v1::group child_group;
  std::error_code launch_error;
  auto child = platf::run_command_unelevated(
    false,
    command,
    working_directory,
    environment,
    child_output,
    launch_error,
    &child_group,
    expected_user
  );
  ASSERT_FALSE(launch_error) << launch_error.message();
  ASSERT_TRUE(child.valid());
  auto child_cleanup = util::fail_guard([&]() {
    if (child.valid() && child.running()) {
      std::error_code ignored;
      child.terminate(ignored);
    }
    if (child.valid()) {
      std::error_code ignored;
      child.wait(ignored);
    }
  });

  HANDLE child_process = OpenProcess(
    PROCESS_QUERY_LIMITED_INFORMATION,
    FALSE,
    static_cast<DWORD>(child.id())
  );
  ASSERT_NE(child_process, nullptr) << "Win32 error " << GetLastError();
  auto child_process_guard = util::fail_guard([&]() {
    CloseHandle(child_process);
  });
  HANDLE child_token = nullptr;
  ASSERT_TRUE(OpenProcessToken(child_process, TOKEN_QUERY, &child_token))
    << "Win32 error " << GetLastError();
  auto child_token_guard = util::fail_guard([&]() {
    CloseHandle(child_token);
  });
  TOKEN_ELEVATION child_elevation {};
  ASSERT_TRUE(GetTokenInformation(
    child_token,
    TokenElevation,
    &child_elevation,
    sizeof(child_elevation),
    &returned
  ));
  EXPECT_EQ(child_elevation.TokenIsElevated, 0u);

  TOKEN_ELEVATION_TYPE child_elevation_type = TokenElevationTypeFull;
  ASSERT_TRUE(GetTokenInformation(
    child_token,
    TokenElevationType,
    &child_elevation_type,
    sizeof(child_elevation_type),
    &returned
  ));
  EXPECT_NE(child_elevation_type, TokenElevationTypeFull);

  const auto child_user = token_sid(child_token);
  ASSERT_TRUE(child_user);
  EXPECT_EQ(*child_user, *expected_user);

  DWORD child_session = 0xFFFFFFFF;
  ASSERT_TRUE(GetTokenInformation(
    child_token,
    TokenSessionId,
    &child_session,
    sizeof(child_session),
    &returned
  ));
  EXPECT_EQ(child_session, process_session);
  EXPECT_EQ(child_session, WTSGetActiveConsoleSessionId());

  BOOL child_is_in_job = FALSE;
  ASSERT_TRUE(IsProcessInJob(
    child_process,
    child_group.native_handle(),
    &child_is_in_job
  )) << "Win32 error "
     << GetLastError();
  EXPECT_TRUE(child_is_in_job);

  std::error_code wait_error;
  child.wait(wait_error);
  ASSERT_FALSE(wait_error) << wait_error.message();
  ASSERT_EQ(_fseeki64(child_output, 0, SEEK_END), 0);
  const auto output_size = _ftelli64(child_output);
  ASSERT_GE(output_size, 0);
  EXPECT_GT(output_size, 0) << "The child did not inherit the redirected output handle";
}

TEST(RunCommandUnelevatedTest, TokenLaunchAssignsJobBeforeResumingChild) {
  constexpr DWORD requested_flags =
    EXTENDED_STARTUPINFO_PRESENT |
    CREATE_UNICODE_ENVIRONMENT |
    CREATE_NO_WINDOW;

  constexpr auto isolated =
    platf::detail::create_process_with_token_plan(requested_flags, true);
  EXPECT_EQ(isolated.creation_flags & EXTENDED_STARTUPINFO_PRESENT, 0u);
  EXPECT_NE(isolated.creation_flags & CREATE_SUSPENDED, 0u);
  EXPECT_NE(isolated.creation_flags & CREATE_UNICODE_ENVIRONMENT, 0u);
  EXPECT_NE(isolated.creation_flags & CREATE_NO_WINDOW, 0u);
  EXPECT_EQ(isolated.startup_info_size, sizeof(STARTUPINFOW));
  EXPECT_TRUE(isolated.assign_job_after_create);

  constexpr auto ungrouped =
    platf::detail::create_process_with_token_plan(requested_flags, false);
  EXPECT_EQ(ungrouped.creation_flags & EXTENDED_STARTUPINFO_PRESENT, 0u);
  EXPECT_EQ(ungrouped.creation_flags & CREATE_SUSPENDED, 0u);
  EXPECT_EQ(ungrouped.startup_info_size, sizeof(STARTUPINFOW));
  EXPECT_FALSE(ungrouped.assign_job_after_create);
}

TEST(RunCommandUnelevatedTest, SuspendedJobLaunchAssignsBeforeResume) {
  fake_token_job_launch_operations_t operations;

  EXPECT_EQ(
    platf::detail::finish_suspended_job_launch(operations),
    ERROR_SUCCESS
  );
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {"assign", "resume"})
  );
}

TEST(RunCommandUnelevatedTest, SuspendedJobLaunchCleansUpAssignmentFailure) {
  fake_token_job_launch_operations_t operations;
  operations.assignment_succeeds = false;
  operations.failure = ERROR_SUCCESS;

  EXPECT_EQ(
    platf::detail::finish_suspended_job_launch(operations),
    ERROR_PROCESS_ABORTED
  );
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {
      "assign",
      "last-error",
      "terminate:" + std::to_string(ERROR_PROCESS_ABORTED),
      "close-thread",
      "close-process",
    })
  );
}

TEST(RunCommandUnelevatedTest, SuspendedJobLaunchCleansUpResumeFailure) {
  fake_token_job_launch_operations_t operations;
  operations.resume_succeeds = false;
  operations.failure = ERROR_ACCESS_DENIED;

  EXPECT_EQ(
    platf::detail::finish_suspended_job_launch(operations),
    ERROR_ACCESS_DENIED
  );
  EXPECT_EQ(
    operations.calls,
    (std::vector<std::string> {
      "assign",
      "resume",
      "last-error",
      "terminate:" + std::to_string(ERROR_ACCESS_DENIED),
      "close-thread",
      "close-process",
    })
  );
}
