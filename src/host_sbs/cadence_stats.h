/**
 * @file src/host_sbs/cadence_stats.h
 * @brief Interval counters behind the "SBS cadence:" diagnostic line, and the unknown-frame error throttle.
 */
#pragma once
// Diagnostics only. Nothing here is read to decide what a conversion does: the converter reports
// what happened, decides when a line is due, and writes the line to the log itself.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string_view>
#include <utility>

namespace models {
  // What one converter did since the last "SBS cadence:" line. Every counter belongs to the
  // interval: reset() clears all of them and starts the next interval. The converter calls the
  // note_* events only while diagnostics are enabled.
  class host_sbs_cadence_stats_t {
  public:
    using clock = std::chrono::steady_clock;

    // A line is due once an interval is this old.
    static constexpr std::chrono::seconds interval {5};

    // Clears every counter and starts an interval at `now`.
    void reset(clock::time_point now) noexcept {
      started_ = now;
      counters_ = {};
    }

    // A converter that was never reset has an interval that started at the clock's epoch, so its
    // first conversion finds a line due.
    [[nodiscard]] bool interval_elapsed(clock::time_point now) const noexcept {
      return now - started_ >= interval;
    }

    // One conversion that reached its output.
    void note_conversion() noexcept {
      ++counters_.calls;
    }

    // The conversion's output came from the video-region route.
    void note_video_roi_route_output() noexcept {
      ++counters_.video_roi_route_outputs;
    }

    // A matched depth result was adopted; `age_ms` is the age of its frame's capture.
    void note_completion(double age_ms) noexcept {
      counters_.age_sum_ms += age_ms;
      counters_.age_max_ms = std::max(counters_.age_max_ms, age_ms);
      ++counters_.completions;
    }

    // The conversion repeated the packed picture.
    void note_repeat() noexcept {
      ++counters_.repeats;
    }

    // An unchanged picture was not submitted; `damage_guided` when region damage decided it.
    void note_content_skip(bool damage_guided) noexcept {
      ++counters_.content_skips;
      if (damage_guided) {
        ++counters_.damage_skips;
      }
    }

    // The current colour was drawn with cached depth; `damage_guided` when region damage allowed it.
    void note_content_reuse(bool damage_guided) noexcept {
      ++counters_.content_reuses;
      if (damage_guided) {
        ++counters_.damage_reuses;
      }
    }

    // A video-region picture went to the estimator without a crop copy.
    void note_roi_direct_input() noexcept {
      ++counters_.roi_direct_inputs;
    }

    // A dump made its diagnostic copy of the video region.
    void note_roi_dump_copy() noexcept {
      ++counters_.roi_dump_copies;
    }

    // What the conversion's output pass was.
    void note_output_warped_new() noexcept {
      ++counters_.output_warped_new;
    }

    void note_output_packed_repeat() noexcept {
      ++counters_.output_packed_repeat;
    }

    void note_output_flat() noexcept {
      ++counters_.output_flat;
    }

    // A flat output drawn while the frame's own depth was still pending after a missed poll.
    void note_output_flat_pending_miss() noexcept {
      ++counters_.output_flat_pending_miss;
    }

    void note_output_p010_y_mrt() noexcept {
      ++counters_.output_p010_y_mrt;
    }

    // A frame was submitted and polled for its own depth within the same conversion.
    void note_same_frame_submission() noexcept {
      ++counters_.same_frame_poll_submissions;
    }

    // Readiness queries that poll issued.
    void note_same_frame_queries(std::uint64_t query_count) noexcept {
      counters_.same_frame_poll_queries += query_count;
    }

    // The poll had a repeated-wait plan with this budget.
    void note_same_frame_plan(double budget_ms) noexcept {
      ++counters_.same_frame_poll_plans;
      counters_.same_frame_poll_budget_sum_ms += budget_ms;
      counters_.same_frame_poll_budget_max_ms = std::max(counters_.same_frame_poll_budget_max_ms, budget_ms);
    }

    // The poll waited this long.
    void note_same_frame_wait(double waited_ms) noexcept {
      ++counters_.same_frame_poll_attempts;
      counters_.same_frame_poll_wait_sum_ms += waited_ms;
      counters_.same_frame_poll_wait_max_ms = std::max(counters_.same_frame_poll_wait_max_ms, waited_ms);
    }

    // The poll's outcome: exactly one of the following, a wait hit also naming its bucket.
    void note_same_frame_immediate_hit() noexcept {
      ++counters_.same_frame_immediate_hits;
    }

    void note_same_frame_wait_hit() noexcept {
      ++counters_.same_frame_poll_hits;
    }

    void note_same_frame_wait_hit_within_2_ms() noexcept {
      ++counters_.same_frame_poll_hits_le_2_ms;
    }

    void note_same_frame_wait_hit_between_2_and_2_5_ms() noexcept {
      ++counters_.same_frame_poll_hits_2_to_2_5_ms;
    }

    void note_same_frame_wait_hit_between_2_5_and_3_ms() noexcept {
      ++counters_.same_frame_poll_hits_2_5_to_3_ms;
    }

    void note_same_frame_wait_hit_over_3_ms() noexcept {
      ++counters_.same_frame_poll_hits_over_3_ms;
    }

    void note_same_frame_cadence_ineligible_busy() noexcept {
      ++counters_.same_frame_poll_cadence_ineligible_busy;
    }

    // An eligible wait ran out; `limited_by_hard_cap` names which limit its plan had.
    void note_same_frame_timeout(bool limited_by_hard_cap) noexcept {
      ++counters_.same_frame_poll_timeouts;
      if (limited_by_hard_cap) {
        ++counters_.same_frame_poll_hard_cap_timeouts;
      } else {
        ++counters_.same_frame_poll_cadence_timeouts;
      }
    }

    void note_same_frame_ready_failure() noexcept {
      ++counters_.same_frame_poll_failures;
    }

    void note_same_frame_wait_unavailable_busy() noexcept {
      ++counters_.same_frame_poll_wait_unavailable_busy;
    }

    // A publication receipt arrived after its frame's conversion.
    void note_publication_late_ready() noexcept {
      ++counters_.publication_late_ready;
    }

    // A forced inference was submitted without a known publication.
    void note_force_missing_publication() noexcept {
      ++counters_.force_missing_publication;
    }

    // A poll of the publication receipts reported a failure.
    void note_publication_failure_poll() noexcept {
      ++counters_.publication_failure_polls;
    }

#ifdef SUNSHINE_TESTS
    [[nodiscard]] unsigned output_flat() const noexcept {
      return counters_.output_flat;
    }

    [[nodiscard]] unsigned output_warped_new() const noexcept {
      return counters_.output_warped_new;
    }

    [[nodiscard]] unsigned output_packed_repeat() const noexcept {
      return counters_.output_packed_repeat;
    }
#endif

    // Writes the interval's "SBS cadence:" line, without a line end.
    friend std::ostream &operator<<(std::ostream &out, const host_sbs_cadence_stats_t &stats) {
      using namespace std::literals;
      const auto &c = stats.counters_;
      const double avg_age_ms = c.completions ?
                                  c.age_sum_ms / c.completions :
                                  0.0;
      const double repeat_pct = c.calls ?
                                  100.0 * c.repeats / c.calls :
                                  0.0;
      const double content_skip_pct = c.calls ?
                                        100.0 * c.content_skips /
                                          c.calls :
                                        0.0;
      const double content_reuse_pct = c.calls ?
                                         100.0 * c.content_reuses /
                                           c.calls :
                                         0.0;
      const double damage_skip_pct = c.calls ?
                                       100.0 * c.damage_skips /
                                         c.calls :
                                       0.0;
      const double damage_reuse_pct = c.calls ?
                                        100.0 * c.damage_reuses /
                                          c.calls :
                                        0.0;
      const double video_roi_pct = c.calls ?
                                     100.0 * c.video_roi_route_outputs /
                                       c.calls :
                                     0.0;
      const double same_frame_poll_wait_avg_ms =
        c.same_frame_poll_attempts ?
          c.same_frame_poll_wait_sum_ms /
            c.same_frame_poll_attempts :
          0.0;
      const double same_frame_poll_budget_avg_ms =
        c.same_frame_poll_plans ?
          c.same_frame_poll_budget_sum_ms /
            c.same_frame_poll_plans :
          0.0;
      out << "SBS cadence: conversions="sv << c.calls
          << " completed="sv << c.completions
          << " repeats="sv << c.repeats
          << " ("sv << repeat_pct << "%) content_skips="sv
          << c.content_skips << " ("sv
          << content_skip_pct << "%) current_color_reuses="sv
          << c.content_reuses << " ("sv
          << content_reuse_pct << "%) damage_skips="sv
          << c.damage_skips << " ("sv
          << damage_skip_pct << "%) damage_reuses="sv
          << c.damage_reuses << " ("sv
          << damage_reuse_pct << "%) video_roi_route_outputs="sv
          << c.video_roi_route_outputs << " ("sv
          << video_roi_pct << "%) age_ms_avg/max="sv
          << avg_age_ms << '/' << c.age_max_ms
          << " roi_direct_inputs/dump_copies="sv
          << c.roi_direct_inputs << '/'
          << c.roi_dump_copies
          << " output_warped_new/packed_repeat/flat="sv
          << c.output_warped_new << '/'
          << c.output_packed_repeat << '/'
          << c.output_flat
          << " p010_y_mrt="sv
          << c.output_p010_y_mrt
          << " flat_pending_miss="sv
          << c.output_flat_pending_miss
          << " same_frame_repeated_wait_attempt/hit="sv
          << c.same_frame_poll_attempts << '/'
          << c.same_frame_poll_hits
          << " timeout/failure="sv
          << c.same_frame_poll_timeouts << '/'
          << c.same_frame_poll_failures
          << " immediate_hits="sv
          << c.same_frame_immediate_hits
          << " poll_queries="sv
          << c.same_frame_poll_queries
          << " same_frame_wait_hit_buckets_le2/2to2_5/2_5to3/over3="sv
          << c.same_frame_poll_hits_le_2_ms << '/'
          << c.same_frame_poll_hits_2_to_2_5_ms << '/'
          << c.same_frame_poll_hits_2_5_to_3_ms << '/'
          << c.same_frame_poll_hits_over_3_ms
          << " repeated_wait_ms_avg/max="sv
          << same_frame_poll_wait_avg_ms << '/'
          << c.same_frame_poll_wait_max_ms
          << " planned_budget_ms_avg/max="sv
          << same_frame_poll_budget_avg_ms << '/'
          << c.same_frame_poll_budget_max_ms
          << " hard_cap/cadence_timeouts="sv
          << c.same_frame_poll_hard_cap_timeouts << '/'
          << c.same_frame_poll_cadence_timeouts
          << " same_frame_outcomes="sv
          << "submissions/immediate_hit/wait_hit/cadence_ineligible_busy/"sv
          << "eligible_timeout/ready_failure/wait_unavailable_busy="sv
          << c.same_frame_poll_submissions << '/'
          << c.same_frame_immediate_hits << '/'
          << c.same_frame_poll_hits << '/'
          << c.same_frame_poll_cadence_ineligible_busy << '/'
          << c.same_frame_poll_timeouts << '/'
          << c.same_frame_poll_failures << '/'
          << c.same_frame_poll_wait_unavailable_busy
          << " publication_late_ready/force_missing_proof/failure_polls="sv
          << c.publication_late_ready << '/'
          << c.force_missing_publication << '/'
          << c.publication_failure_polls;
      return out;
    }

  private:
    struct counters_t {
      unsigned calls = 0;
      unsigned completions = 0;
      unsigned repeats = 0;
      unsigned content_skips = 0;
      unsigned content_reuses = 0;
      unsigned damage_skips = 0;
      unsigned damage_reuses = 0;
      unsigned video_roi_route_outputs = 0;
      unsigned roi_direct_inputs = 0;
      unsigned roi_dump_copies = 0;
      unsigned output_warped_new = 0;
      unsigned output_packed_repeat = 0;
      unsigned output_flat = 0;
      unsigned output_p010_y_mrt = 0;
      unsigned output_flat_pending_miss = 0;
      unsigned same_frame_poll_attempts = 0;
      unsigned same_frame_poll_hits = 0;
      unsigned same_frame_poll_timeouts = 0;
      unsigned same_frame_poll_submissions = 0;
      unsigned same_frame_poll_cadence_ineligible_busy = 0;
      unsigned same_frame_poll_wait_unavailable_busy = 0;
      unsigned publication_late_ready = 0;
      unsigned force_missing_publication = 0;
      unsigned publication_failure_polls = 0;
      unsigned same_frame_poll_plans = 0;
      unsigned same_frame_poll_hard_cap_timeouts = 0;
      unsigned same_frame_poll_cadence_timeouts = 0;
      unsigned same_frame_poll_failures = 0;
      unsigned same_frame_immediate_hits = 0;
      unsigned same_frame_poll_hits_le_2_ms = 0;
      unsigned same_frame_poll_hits_2_to_2_5_ms = 0;
      unsigned same_frame_poll_hits_2_5_to_3_ms = 0;
      unsigned same_frame_poll_hits_over_3_ms = 0;
      std::uint64_t same_frame_poll_queries = 0;
      double same_frame_poll_wait_sum_ms = 0.0;
      double same_frame_poll_wait_max_ms = 0.0;
      double same_frame_poll_budget_sum_ms = 0.0;
      double same_frame_poll_budget_max_ms = 0.0;
      double age_sum_ms = 0.0;
      double age_max_ms = 0.0;
    };

    clock::time_point started_ {};
    counters_t counters_;
  };

  // Limits the "completed unknown frame" error to one line per period. It is not a statistic of
  // the cadence line: it works with diagnostics disabled and is reset with the converter's output.
  class host_sbs_unknown_frame_error_throttle_t {
  public:
    using clock = std::chrono::steady_clock;

    static constexpr std::chrono::seconds period {30};

    void reset() noexcept {
      last_ = {};
      suppressed_ = 0;
    }

    // One occurrence at `now`. Returns the number of occurrences suppressed since the last
    // reported one when this one is to be reported, and nothing when it is suppressed.
    [[nodiscard]] std::optional<unsigned> note(clock::time_point now) noexcept {
      if (last_.time_since_epoch().count() == 0 || now - last_ >= period) {
        last_ = now;
        return std::exchange(suppressed_, 0u);
      }
      ++suppressed_;
      return std::nullopt;
    }

  private:
    clock::time_point last_ {};
    unsigned suppressed_ = 0;
  };
}  // namespace models
