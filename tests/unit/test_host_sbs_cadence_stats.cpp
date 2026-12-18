/**
 * @file tests/unit/test_host_sbs_cadence_stats.cpp
 * @brief The "SBS cadence:" line's text, its interval, and the unknown-frame error throttle.
 */
#include "../tests_common.h"

#include <chrono>
#include <optional>
#include <sstream>
#include <src/host_sbs/cadence_stats.h>
#include <string>

namespace {
  using namespace std::chrono_literals;
  using models::host_sbs_cadence_stats_t;
  using models::host_sbs_unknown_frame_error_throttle_t;
  using time_point = std::chrono::steady_clock::time_point;

  std::string line(const host_sbs_cadence_stats_t &stats) {
    std::ostringstream out;
    out << stats;
    return out.str();
  }

  // The expected lines were produced by the formatting code this owner replaced in
  // display_vram.cpp, fed the same counter values.
  constexpr const char *zero_line =
    "SBS cadence: conversions=0 completed=0 repeats=0 (0%) content_skips=0 (0%) "
    "current_color_reuses=0 (0%) damage_skips=0 (0%) damage_reuses=0 (0%) "
    "video_roi_route_outputs=0 (0%) age_ms_avg/max=0/0 roi_direct_inputs/dump_copies=0/0 "
    "output_warped_new/packed_repeat/flat=0/0/0 p010_y_mrt=0 flat_pending_miss=0 "
    "same_frame_repeated_wait_attempt/hit=0/0 timeout/failure=0/0 immediate_hits=0 poll_queries=0 "
    "same_frame_wait_hit_buckets_le2/2to2_5/2_5to3/over3=0/0/0/0 repeated_wait_ms_avg/max=0/0 "
    "planned_budget_ms_avg/max=0/0 hard_cap/cadence_timeouts=0/0 "
    "same_frame_outcomes=submissions/immediate_hit/wait_hit/cadence_ineligible_busy/"
    "eligible_timeout/ready_failure/wait_unavailable_busy=0/0/0/0/0/0/0 "
    "publication_late_ready/force_missing_proof/failure_polls=0/0/0";

  void repeat(int count, auto &&event) {
    for (int i = 0; i < count; ++i) {
      event();
    }
  }

  // Every event at least once, with a different count for each field of the line.
  void note_scripted_interval(host_sbs_cadence_stats_t &stats) {
    repeat(8, [&] {
      stats.note_conversion();
    });
    repeat(3, [&] {
      stats.note_video_roi_route_output();
    });
    stats.note_completion(10.5);
    stats.note_completion(30.25);
    repeat(2, [&] {
      stats.note_output_packed_repeat();
      stats.note_repeat();
    });
    stats.note_content_skip(false);
    stats.note_content_skip(true);
    stats.note_content_skip(false);
    stats.note_content_reuse(true);
    stats.note_content_reuse(false);
    repeat(4, [&] {
      stats.note_roi_direct_input();
    });
    stats.note_roi_dump_copy();
    repeat(5, [&] {
      stats.note_output_warped_new();
    });
    stats.note_output_flat();
    stats.note_output_flat_pending_miss();
    repeat(3, [&] {
      stats.note_output_p010_y_mrt();
    });
    repeat(6, [&] {
      stats.note_same_frame_submission();
    });
    // The query total is 64 bits wide; two full 32-bit counts do not wrap it.
    stats.note_same_frame_queries(4294967295u);
    stats.note_same_frame_queries(4294967295u);
    stats.note_same_frame_queries(10u);
    stats.note_same_frame_plan(2.5);
    stats.note_same_frame_plan(4.0);
    // The largest wait is neither the first nor the last.
    stats.note_same_frame_wait(1.5);
    stats.note_same_frame_wait(3.5);
    stats.note_same_frame_wait(2.75);
    repeat(2, [&] {
      stats.note_same_frame_immediate_hit();
    });
    repeat(10, [&] {
      stats.note_same_frame_wait_hit();
    });
    stats.note_same_frame_wait_hit_within_2_ms();
    repeat(2, [&] {
      stats.note_same_frame_wait_hit_between_2_and_2_5_ms();
    });
    repeat(3, [&] {
      stats.note_same_frame_wait_hit_between_2_5_and_3_ms();
    });
    repeat(4, [&] {
      stats.note_same_frame_wait_hit_over_3_ms();
    });
    stats.note_same_frame_cadence_ineligible_busy();
    stats.note_same_frame_timeout(true);
    stats.note_same_frame_timeout(false);
    stats.note_same_frame_timeout(false);
    repeat(5, [&] {
      stats.note_same_frame_ready_failure();
    });
    repeat(7, [&] {
      stats.note_same_frame_wait_unavailable_busy();
    });
    repeat(2, [&] {
      stats.note_publication_late_ready();
    });
    repeat(3, [&] {
      stats.note_force_missing_publication();
    });
    repeat(4, [&] {
      stats.note_publication_failure_poll();
    });
  }
}  // namespace

TEST(HostSbsCadenceStats, AnOwnerWithoutEventsWritesTheZeroLine) {
  const host_sbs_cadence_stats_t stats;
  EXPECT_EQ(line(stats), zero_line);
}

TEST(HostSbsCadenceStats, AScriptedIntervalWritesTheOriginalLine) {
  host_sbs_cadence_stats_t stats;
  note_scripted_interval(stats);
  EXPECT_EQ(
    line(stats),
    "SBS cadence: conversions=8 completed=2 repeats=2 (25%) content_skips=3 (37.5%) "
    "current_color_reuses=2 (25%) damage_skips=1 (12.5%) damage_reuses=1 (12.5%) "
    "video_roi_route_outputs=3 (37.5%) age_ms_avg/max=20.375/30.25 "
    "roi_direct_inputs/dump_copies=4/1 output_warped_new/packed_repeat/flat=5/2/1 p010_y_mrt=3 "
    "flat_pending_miss=1 same_frame_repeated_wait_attempt/hit=3/10 timeout/failure=3/5 "
    "immediate_hits=2 poll_queries=8589934600 "
    "same_frame_wait_hit_buckets_le2/2to2_5/2_5to3/over3=1/2/3/4 "
    "repeated_wait_ms_avg/max=2.58333/3.5 planned_budget_ms_avg/max=3.25/4 "
    "hard_cap/cadence_timeouts=1/2 "
    "same_frame_outcomes=submissions/immediate_hit/wait_hit/cadence_ineligible_busy/"
    "eligible_timeout/ready_failure/wait_unavailable_busy=6/2/10/1/3/5/7 "
    "publication_late_ready/force_missing_proof/failure_polls=2/3/4"
  );
}

TEST(HostSbsCadenceStats, WritingTheLineChangesNothing) {
  host_sbs_cadence_stats_t stats;
  note_scripted_interval(stats);
  const auto first = line(stats);
  EXPECT_EQ(line(stats), first);
}

TEST(HostSbsCadenceStats, SharesAndAveragesWithoutADenominatorAreZero) {
  // Repeats and a skip without a counted conversion; no completion, wait or plan.
  host_sbs_cadence_stats_t stats;
  repeat(2, [&] {
    stats.note_output_packed_repeat();
    stats.note_repeat();
  });
  stats.note_content_skip(false);
  EXPECT_EQ(
    line(stats),
    "SBS cadence: conversions=0 completed=0 repeats=2 (0%) content_skips=1 (0%) "
    "current_color_reuses=0 (0%) damage_skips=0 (0%) damage_reuses=0 (0%) "
    "video_roi_route_outputs=0 (0%) age_ms_avg/max=0/0 roi_direct_inputs/dump_copies=0/0 "
    "output_warped_new/packed_repeat/flat=0/2/0 p010_y_mrt=0 flat_pending_miss=0 "
    "same_frame_repeated_wait_attempt/hit=0/0 timeout/failure=0/0 immediate_hits=0 poll_queries=0 "
    "same_frame_wait_hit_buckets_le2/2to2_5/2_5to3/over3=0/0/0/0 repeated_wait_ms_avg/max=0/0 "
    "planned_budget_ms_avg/max=0/0 hard_cap/cadence_timeouts=0/0 "
    "same_frame_outcomes=submissions/immediate_hit/wait_hit/cadence_ineligible_busy/"
    "eligible_timeout/ready_failure/wait_unavailable_busy=0/0/0/0/0/0/0 "
    "publication_late_ready/force_missing_proof/failure_polls=0/0/0"
  );
}

TEST(HostSbsCadenceStats, ResetClearsEveryCounterNoneIsCumulative) {
  host_sbs_cadence_stats_t stats;
  note_scripted_interval(stats);
  stats.reset(time_point {} + 1h);
  EXPECT_EQ(line(stats), zero_line);

  // The next interval counts from zero, the maxima included.
  stats.note_conversion();
  stats.note_completion(4.0);
  stats.note_same_frame_wait(0.5);
  stats.note_same_frame_plan(1.0);
  const auto second = line(stats);
  EXPECT_NE(second.find("conversions=1 completed=1 "), std::string::npos) << second;
  EXPECT_NE(second.find(" age_ms_avg/max=4/4 "), std::string::npos) << second;
  EXPECT_NE(second.find(" repeated_wait_ms_avg/max=0.5/0.5 "), std::string::npos) << second;
  EXPECT_NE(second.find(" planned_budget_ms_avg/max=1/1 "), std::string::npos) << second;
}

TEST(HostSbsCadenceStats, ALineIsDueFiveSecondsAfterTheReset) {
  host_sbs_cadence_stats_t stats;
  const auto start = time_point {} + 1h;
  // Never reset: the interval started at the clock's epoch.
  EXPECT_TRUE(stats.interval_elapsed(start));
  EXPECT_FALSE(stats.interval_elapsed(time_point {} + 4999ms));

  stats.reset(start);
  EXPECT_FALSE(stats.interval_elapsed(start));
  EXPECT_FALSE(stats.interval_elapsed(start + 5s - 1ns));
  EXPECT_TRUE(stats.interval_elapsed(start + 5s));
  EXPECT_TRUE(stats.interval_elapsed(start + 5s + 1ns));

  // Events do not move the interval; only a reset does.
  note_scripted_interval(stats);
  EXPECT_FALSE(stats.interval_elapsed(start + 5s - 1ns));
  stats.reset(start + 7s);
  EXPECT_FALSE(stats.interval_elapsed(start + 12s - 1ns));
  EXPECT_TRUE(stats.interval_elapsed(start + 12s));
}

#ifdef SUNSHINE_TESTS
TEST(HostSbsCadenceStats, OutputCountsAreReadableByTheConverterFixture) {
  host_sbs_cadence_stats_t stats;
  stats.note_output_flat();
  repeat(2, [&] {
    stats.note_output_warped_new();
  });
  repeat(3, [&] {
    stats.note_output_packed_repeat();
  });
  EXPECT_EQ(stats.output_flat(), 1u);
  EXPECT_EQ(stats.output_warped_new(), 2u);
  EXPECT_EQ(stats.output_packed_repeat(), 3u);
  stats.reset(time_point {} + 1s);
  EXPECT_EQ(stats.output_flat(), 0u);
  EXPECT_EQ(stats.output_warped_new(), 0u);
  EXPECT_EQ(stats.output_packed_repeat(), 0u);
}
#endif

TEST(HostSbsUnknownFrameErrorThrottle, ReportsTheFirstThenOncePerThirtySecondsWithTheSuppressedCount) {
  host_sbs_unknown_frame_error_throttle_t throttle;
  const auto start = time_point {} + 1h;
  EXPECT_EQ(throttle.note(start), std::optional<unsigned> {0u});
  EXPECT_FALSE(throttle.note(start).has_value());
  EXPECT_FALSE(throttle.note(start + 10s).has_value());
  EXPECT_FALSE(throttle.note(start + 30s - 1ns).has_value());
  EXPECT_EQ(throttle.note(start + 30s), std::optional<unsigned> {3u});
  // The period restarts at the reported occurrence and the count at zero.
  EXPECT_FALSE(throttle.note(start + 59s).has_value());
  EXPECT_EQ(throttle.note(start + 60s), std::optional<unsigned> {1u});
  // Nothing was suppressed in a quiet period.
  EXPECT_EQ(throttle.note(start + 5min), std::optional<unsigned> {0u});
}

TEST(HostSbsUnknownFrameErrorThrottle, ResetForgetsTheLastReportAndTheSuppressedCount) {
  host_sbs_unknown_frame_error_throttle_t throttle;
  const auto start = time_point {} + 1h;
  EXPECT_EQ(throttle.note(start), std::optional<unsigned> {0u});
  EXPECT_FALSE(throttle.note(start + 1s).has_value());
  EXPECT_FALSE(throttle.note(start + 2s).has_value());
  throttle.reset();
  EXPECT_EQ(throttle.note(start + 3s), std::optional<unsigned> {0u});
  EXPECT_FALSE(throttle.note(start + 4s).has_value());
}

TEST(HostSbsUnknownFrameErrorThrottle, AReportAtTheClockEpochCountsAsNoReport) {
  // The epoch marks "never reported", as in the code this replaced.
  host_sbs_unknown_frame_error_throttle_t throttle;
  EXPECT_EQ(throttle.note(time_point {}), std::optional<unsigned> {0u});
  EXPECT_EQ(throttle.note(time_point {} + 1s), std::optional<unsigned> {0u});
  EXPECT_FALSE(throttle.note(time_point {} + 2s).has_value());
}
