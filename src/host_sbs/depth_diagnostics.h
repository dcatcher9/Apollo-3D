/**
 * @file src/host_sbs/depth_diagnostics.h
 * @brief The depth estimator's GPU outcome report and the once-only notices of its optional diagnostics.
 */
#pragma once

#include "gpu_outcomes.h"

#include <chrono>
#include <cmath>
#include <optional>
#include <ostream>
#include <utility>

namespace models::host_sbs_depth_diagnostics {
  // The shortest time between two outcome lines, and from an epoch's first counts to its first.
  inline constexpr std::chrono::seconds outcome_report_interval {5};

  // One interval's outcome counts beside the counter epoch's totals.
  struct outcome_report_t {
    host_sbs_gpu_outcomes::counts_t delta;
    host_sbs_gpu_outcomes::counts_t totals;

    // Writes the "Host SBS GPU outcomes:" line, without a line end.
    friend std::ostream &operator<<(std::ostream &out, const outcome_report_t &report) {
      return out << "Host SBS GPU outcomes: infer=" << report.delta.infer
                 << " reuse=" << report.delta.reuse << " invalid=" << report.delta.invalid
                 << " reuse_percent=" << std::round(report.delta.reuse_percent() * 10.0) / 10.0
                 << " cumulative_infer=" << report.totals.infer
                 << " cumulative_reuse=" << report.totals.reuse
                 << " cumulative_invalid=" << report.totals.invalid;
    }
  };

  // The CPU side of the estimator's optional diagnostics: the cumulative outcome counts read back
  // with each completion receipt, when their next line is due, and whether each "unavailable"
  // notice was already given. It touches no GPU object and reads the clock only through the
  // caller's `now`, and only where a comment below says so. It keeps no estimator state: the
  // owner writes every log line, owns the trace and counter resources, and decides what a
  // failure means. Every call runs on the owner's thread.
  class depth_diagnostics_t {
  public:
    using time_point = std::chrono::steady_clock::time_point;

    // True the first time the completion trace is found unavailable; the latch is never reset.
    [[nodiscard]] bool first_trace_failure() noexcept {
      return !std::exchange(trace_failure_reported_, true);
    }

    // True the first time the outcome counters are found unavailable; the latch is never reset.
    [[nodiscard]] bool first_outcome_failure() noexcept {
      return !std::exchange(outcome_failure_reported_, true);
    }

    // The counter resource was released or recreated: a new epoch with no report scheduled.
    void reset_outcomes() noexcept {
      counts_.reset();
      next_report_ = {};
      report_pending_ = false;
    }

    // Takes one cumulative snapshot. True when the counters restarted and a new epoch began.
    [[nodiscard]] bool observe_outcomes(const host_sbs_gpu_outcomes::counts_t current) noexcept {
      return counts_.observe(current);
    }

    // Asks for a line about the observed counts. `now` is read only to schedule an epoch's first.
    template<class Now>
    void request_report(Now &&now) {
      if (next_report_ == time_point {}) {
        next_report_ = now() + outcome_report_interval;
      }
      report_pending_ = true;
    }

    // The line that is due, taking its interval's counts. `now` is not read without a request.
    template<class Now>
    [[nodiscard]] std::optional<outcome_report_t> take_due_report(Now &&now) {
      if (!report_pending_) {
        return std::nullopt;
      }
      const time_point current = now();
      if (current < next_report_) {
        return std::nullopt;
      }
      outcome_report_t report;
      report.delta = counts_.take_delta();
      report.totals = counts_.totals();
      next_report_ = current + outcome_report_interval;
      report_pending_ = false;
      return report;
    }

  private:
    host_sbs_gpu_outcomes::delta_tracker_t counts_;
    time_point next_report_ {};
    bool report_pending_ = false;
    bool trace_failure_reported_ = false;
    bool outcome_failure_reported_ = false;
  };
}  // namespace models::host_sbs_depth_diagnostics
