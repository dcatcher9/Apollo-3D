/**
 * @file tests/unit/test_host_sbs_depth_diagnostics.cpp
 * @brief CPU tests of the depth estimator's outcome report, its schedule and its once-only notices.
 */
#include "../tests_common.h"

#include <src/host_sbs/depth_diagnostics.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>

namespace {
  using namespace std::chrono_literals;
  using models::host_sbs_depth_diagnostics::depth_diagnostics_t;
  using models::host_sbs_depth_diagnostics::outcome_report_t;
  using models::host_sbs_gpu_outcomes::counts_t;

  // A clock the test moves, counting how often the diagnostics read it.
  struct fake_clock_t {
    depth_diagnostics_t::time_point at {1000s};
    unsigned reads = 0u;

    auto reader() {
      return [this] {
        ++reads;
        return at;
      };
    }
  };

  std::string line_of(const outcome_report_t &report) {
    std::ostringstream out;
    out << report;
    return out.str();
  }
}  // namespace

TEST(HostSbsDepthDiagnosticsTest, TheOutcomeLineKeepsItsWordsAndOneDecimalOfReuse) {
  EXPECT_EQ(
    line_of({.delta = {7u, 3u, 1u}, .totals = {70u, 30u, 2u}}),
    "Host SBS GPU outcomes: infer=7 reuse=3 invalid=1 reuse_percent=30"
    " cumulative_infer=70 cumulative_reuse=30 cumulative_invalid=2"
  );
  EXPECT_EQ(
    line_of({.delta = {2u, 1u, 0u}, .totals = {2u, 1u, 0u}}),
    "Host SBS GPU outcomes: infer=2 reuse=1 invalid=0 reuse_percent=33.3"
    " cumulative_infer=2 cumulative_reuse=1 cumulative_invalid=0"
  );
  EXPECT_EQ(
    line_of({.delta = {1u, 2u, 0u}, .totals = {1000001u, 2000002u, 3u}}),
    "Host SBS GPU outcomes: infer=1 reuse=2 invalid=0 reuse_percent=66.7"
    " cumulative_infer=1000001 cumulative_reuse=2000002 cumulative_invalid=3"
  );
  const auto largest = std::numeric_limits<std::uint64_t>::max();
  EXPECT_EQ(
    line_of({.delta = {0u, 5u, 0u}, .totals = {largest, largest, largest}}),
    "Host SBS GPU outcomes: infer=0 reuse=5 invalid=0 reuse_percent=100"
    " cumulative_infer=18446744073709551615 cumulative_reuse=18446744073709551615"
    " cumulative_invalid=18446744073709551615"
  );
}

TEST(HostSbsDepthDiagnosticsTest, AnIntervalWithoutAValidOutcomeReportsZeroPercent) {
  EXPECT_EQ(
    line_of({.delta = {0u, 0u, 4u}, .totals = {9u, 0u, 4u}}),
    "Host SBS GPU outcomes: infer=0 reuse=0 invalid=4 reuse_percent=0"
    " cumulative_infer=9 cumulative_reuse=0 cumulative_invalid=4"
  );
  EXPECT_EQ(
    line_of({}),
    "Host SBS GPU outcomes: infer=0 reuse=0 invalid=0 reuse_percent=0"
    " cumulative_infer=0 cumulative_reuse=0 cumulative_invalid=0"
  );
}

TEST(HostSbsDepthDiagnosticsTest, NothingIsDueAndTheClockIsNotReadWithoutARequest) {
  fake_clock_t clock;
  depth_diagnostics_t diagnostics;

  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()));
  EXPECT_FALSE(diagnostics.observe_outcomes({4u, 1u, 0u}));
  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()))
    << "observed counts are reported only once a report was requested";
  EXPECT_EQ(clock.reads, 0u);
}

TEST(HostSbsDepthDiagnosticsTest, TheFirstLineFollowsTheFirstRequestByTheIntervalAndCarriesEverySnapshot) {
  fake_clock_t clock;
  depth_diagnostics_t diagnostics;

  EXPECT_FALSE(diagnostics.observe_outcomes({4u, 1u, 0u}));
  diagnostics.request_report(clock.reader());
  EXPECT_EQ(clock.reads, 1u) << "the first request schedules the first line";

  clock.at += 2s;
  EXPECT_FALSE(diagnostics.observe_outcomes({9u, 3u, 1u}));
  diagnostics.request_report(clock.reader());
  EXPECT_EQ(clock.reads, 1u) << "a scheduled line is not rescheduled";

  clock.at += 3s - 1ns;
  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()));
  EXPECT_EQ(clock.reads, 2u);

  clock.at += 1ns;
  const auto report = diagnostics.take_due_report(clock.reader());
  ASSERT_TRUE(report);
  EXPECT_EQ(
    line_of(*report),
    "Host SBS GPU outcomes: infer=9 reuse=3 invalid=1 reuse_percent=25"
    " cumulative_infer=9 cumulative_reuse=3 cumulative_invalid=1"
  );

  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()));
  EXPECT_EQ(clock.reads, 3u) << "a taken line leaves no request behind";
}

TEST(HostSbsDepthDiagnosticsTest, LaterLinesCarryOnlyTheirIntervalBesideTheTotals) {
  fake_clock_t clock;
  depth_diagnostics_t diagnostics;
  EXPECT_FALSE(diagnostics.observe_outcomes({10u, 0u, 0u}));
  diagnostics.request_report(clock.reader());
  clock.at += 7s;
  ASSERT_TRUE(diagnostics.take_due_report(clock.reader()));

  // The next line is due one interval after the line that was taken, not after its schedule.
  clock.at += 1s;
  EXPECT_FALSE(diagnostics.observe_outcomes({11u, 3u, 0u}));
  diagnostics.request_report(clock.reader());
  clock.at += 4s - 1ns;
  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()));
  clock.at += 1ns;
  const auto second = diagnostics.take_due_report(clock.reader());
  ASSERT_TRUE(second);
  EXPECT_EQ(
    line_of(*second),
    "Host SBS GPU outcomes: infer=1 reuse=3 invalid=0 reuse_percent=75"
    " cumulative_infer=11 cumulative_reuse=3 cumulative_invalid=0"
  );

  // A request without new counts still produces its line, with an empty interval.
  diagnostics.request_report(clock.reader());
  clock.at += 5s;
  const auto third = diagnostics.take_due_report(clock.reader());
  ASSERT_TRUE(third);
  EXPECT_EQ(
    line_of(*third),
    "Host SBS GPU outcomes: infer=0 reuse=0 invalid=0 reuse_percent=0"
    " cumulative_infer=11 cumulative_reuse=3 cumulative_invalid=0"
  );
}

TEST(HostSbsDepthDiagnosticsTest, RestartedCountersBeginANewEpochAndDropTheUnreportedInterval) {
  fake_clock_t clock;
  depth_diagnostics_t diagnostics;
  EXPECT_FALSE(diagnostics.observe_outcomes({20u, 5u, 1u}));
  EXPECT_TRUE(diagnostics.observe_outcomes({2u, 1u, 0u}));
  EXPECT_FALSE(diagnostics.observe_outcomes({3u, 1u, 0u}));
  diagnostics.request_report(clock.reader());
  clock.at += 5s;

  const auto report = diagnostics.take_due_report(clock.reader());
  ASSERT_TRUE(report);
  EXPECT_EQ(
    line_of(*report),
    "Host SBS GPU outcomes: infer=3 reuse=1 invalid=0 reuse_percent=25"
    " cumulative_infer=3 cumulative_reuse=1 cumulative_invalid=0"
  );
}

TEST(HostSbsDepthDiagnosticsTest, ResettingTheOutcomesForgetsTheCountsTheRequestAndTheSchedule) {
  fake_clock_t clock;
  depth_diagnostics_t diagnostics;
  EXPECT_FALSE(diagnostics.observe_outcomes({20u, 5u, 1u}));
  diagnostics.request_report(clock.reader());
  clock.at += 60s;

  diagnostics.reset_outcomes();
  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()));
  EXPECT_EQ(clock.reads, 1u) << "the reset withdrew the request";

  EXPECT_FALSE(diagnostics.observe_outcomes({1u, 1u, 0u}))
    << "counts after a reset are a new epoch, not a restart";
  diagnostics.request_report(clock.reader());
  EXPECT_EQ(clock.reads, 2u) << "the new epoch schedules its own first line";
  clock.at += 5s - 1ns;
  EXPECT_FALSE(diagnostics.take_due_report(clock.reader()));
  clock.at += 1ns;
  const auto report = diagnostics.take_due_report(clock.reader());
  ASSERT_TRUE(report);
  EXPECT_EQ(
    line_of(*report),
    "Host SBS GPU outcomes: infer=1 reuse=1 invalid=0 reuse_percent=50"
    " cumulative_infer=1 cumulative_reuse=1 cumulative_invalid=0"
  );
}

TEST(HostSbsDepthDiagnosticsTest, EachUnavailableNoticeIsGivenOnceAndSurvivesAnOutcomeReset) {
  depth_diagnostics_t diagnostics;

  EXPECT_TRUE(diagnostics.first_outcome_failure());
  EXPECT_FALSE(diagnostics.first_outcome_failure());
  EXPECT_TRUE(diagnostics.first_trace_failure()) << "the two notices are independent";
  EXPECT_FALSE(diagnostics.first_trace_failure());

  diagnostics.reset_outcomes();
  EXPECT_FALSE(diagnostics.first_outcome_failure());
  EXPECT_FALSE(diagnostics.first_trace_failure());
}
