/**
 * @file src/platform/windows/capture_timing.h
 * @brief Pure timing and retry policies for Windows capture and the local presenter.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

namespace platf::dxgi::detail {

  // During a secure desktop switch, DDup can reject the capture device
  // before the capture thread can rejoin the input desktop. Retrying the
  // display open preserves the normal backend preference for this session.
  [[nodiscard]] constexpr bool retry_desktop_open(bool synchronized, bool access_denied) noexcept {
    return !synchronized && access_denied;
  }

  // What the display open does after such a refusal. A caller that retries by itself gets no
  // display and keeps its backend. Any other caller has only this open: it waits out a short
  // switch, and then takes the other backend so that it still gets a display.
  enum class denied_desktop_step_e {
    defer,
    wait,
    fall_back,
  };
  inline constexpr int denied_desktop_waits = 2;

  [[nodiscard]] constexpr denied_desktop_step_e denied_desktop_step(bool caller_retries, int waits_done) noexcept {
    if (caller_retries) {
      return denied_desktop_step_e::defer;
    }
    return waits_done < denied_desktop_waits ? denied_desktop_step_e::wait : denied_desktop_step_e::fall_back;
  }

  struct ddup_acquisition_counts_t {
    std::uint64_t pictures {}, accumulated_extra {}, pointer_only {}, timed_out {};

    void acquired(bool desktop_present, std::uint32_t accumulated, bool pointer_update) noexcept {
      if (desktop_present) {
        ++pictures;
        if (accumulated > 1u) {
          accumulated_extra += accumulated - 1u;
        }
      } else if (pointer_update) {
        ++pointer_only;
      }
    }
  };

  // Windows.Foundation.TimeSpan uses 100 ns ticks independently of the QPC frequency.
  using wgc_timestamp_t = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;

  inline std::chrono::nanoseconds wgc_frame_age(
    const std::int64_t current_qpc,
    const std::int64_t qpc_frequency,
    const wgc_timestamp_t frame_time
  ) noexcept {
    if (qpc_frequency <= 0) {
      return {};
    }
    const auto current_time = std::chrono::duration<long double> {
      static_cast<long double>(current_qpc) / qpc_frequency,
    };
    const auto frame_seconds = std::chrono::duration<long double> {frame_time};
    return std::chrono::duration_cast<std::chrono::nanoseconds>(current_time - frame_seconds);
  }

  /** Budget one local draw from its DXGI presentation-slot admission, not a free-running grid.
   * Call begin_frame only after acquiring the latency handle. A new admitted frame gets one
   * refresh interval for its work; this is a bounded render deadline, not a predicted vblank.
   * A busy output keeps that deadline even when a newer source replaces its pixels.
   */
  class local_presenter_schedule_t {
  public:
    explicit local_presenter_schedule_t(int refresh_millihz):
        interval_(std::chrono::nanoseconds {1'000'000'000'000LL / std::max(1000, refresh_millihz)}) {
    }

    std::chrono::steady_clock::time_point begin_frame(std::chrono::steady_clock::time_point now) {
      if (!active_target_) {
        // DXGI admission is the pacing authority. An unrelated clock phase can otherwise give
        // an admitted frame only the scraps of the previous frame's budget, repeatedly forcing
        // old packed output even though depth would complete well within one refresh interval.
        active_target_ = now + interval_;
      }
      return *active_target_;
    }

    void record_presented() noexcept {
      active_target_.reset();
    }

  private:
    std::chrono::steady_clock::duration interval_;
    std::optional<std::chrono::steady_clock::time_point> active_target_;
  };

  /** Retain and retry the newest local-presenter source without imposing a minimum-FPS loop.
   *
   * Source conversion and swapchain presentation are separate ownership steps: a busy latency
   * wait leaves conversion pending, while a busy Present leaves only the already-converted
   * backbuffer pending. This prevents both losing the final output and reconverting/re-enqueuing
   * the same pixels merely to retry Present.
   */
  class local_presenter_retry_state_t {
  public:
    constexpr void observe_source() noexcept {
      phase_ = phase_e::conversion_pending;
    }

    /** A conversion triggered by an asynchronous pipeline notification can happen after the
     * source was already presented once. Re-arm the output before Present so swapchain
     * backpressure cannot discard that newly rendered result. */
    constexpr void record_converted() noexcept {
      phase_ = phase_e::presentation_pending;
    }

    [[nodiscard]] constexpr bool should_process(
      const bool has_retained_source,
      const bool depth_pipeline_ready,
      const bool conversion_poll_pending
    ) const noexcept {
      return has_retained_source &&
             (phase_ != phase_e::idle || depth_pipeline_ready ||
              conversion_poll_pending);
    }

    [[nodiscard]] constexpr bool should_convert(
      const bool has_retained_source,
      const bool depth_pipeline_ready,
      const bool conversion_poll_pending
    ) const noexcept {
      return has_retained_source && phase_ != phase_e::presentation_pending &&
             (phase_ == phase_e::conversion_pending || depth_pipeline_ready ||
              conversion_poll_pending);
    }

    [[nodiscard]] constexpr bool needs_presentation_slot() const noexcept {
      return !slot_acquired_;
    }

    constexpr void record_slot_acquired() noexcept {
      slot_acquired_ = true;
    }

    constexpr void record_presented() noexcept {
      phase_ = phase_e::idle;
      slot_acquired_ = false;
    }

    [[nodiscard]] constexpr bool presentation_pending() const noexcept {
      return phase_ == phase_e::presentation_pending;
    }

    [[nodiscard]] constexpr bool conversion_pending() const noexcept {
      return phase_ == phase_e::conversion_pending;
    }

  private:
    enum class phase_e {
      idle,
      conversion_pending,
      presentation_pending,
    };

    phase_e phase_ = phase_e::idle;
    bool slot_acquired_ = false;
  };

  struct capture_wait_policy_t {
    bool pending_local_work = false;

    [[nodiscard]] constexpr std::chrono::milliseconds source_timeout() const noexcept {
      return std::chrono::milliseconds {pending_local_work ? 5 : 200};
    }

    [[nodiscard]] constexpr std::chrono::milliseconds idle_backoff() const noexcept {
      // Yield the capture-device lock even during local retries. Remote capture retains its
      // established starvation protection when no local completion needs servicing.
      return std::chrono::milliseconds {pending_local_work ? 1 : 10};
    }

    [[nodiscard]] constexpr std::chrono::steady_clock::duration pacing_sleep(
      const std::chrono::steady_clock::duration requested
    ) const noexcept {
      return pending_local_work ?
               std::min(requested, std::chrono::steady_clock::duration {source_timeout()}) :
               requested;
    }

    [[nodiscard]] constexpr bool rebase_after_pacing_snapshot(
      const std::chrono::steady_clock::duration requested
    ) const noexcept {
      // A successful early source probe is not a complete nominal frame interval. Counting it
      // against the old group would accumulate future pacing debt while the cursor is moving.
      return pacing_sleep(requested) < requested;
    }

    [[nodiscard]] constexpr bool retry_after_pacing_timeout() const noexcept {
      // A pending presenter must receive the timeout callback immediately after this short
      // snapshot; entering the ordinary idle snapshot here hid the final result for 210 ms.
      return !pending_local_work;
    }

    /** Whether a snapshot that timed out waited a whole source timeout, the shortest being 5 ms.
     *
     * Only then has the source stayed idle. A pacing probe waits 2 ms or less for a frame that is
     * due now, and a present arriving a little later is ordinary, so its timeout must not start
     * recovery meant for an idle source.
     */
    [[nodiscard]] static constexpr bool waited_for_source(const std::chrono::milliseconds timeout) noexcept {
      return timeout >= capture_wait_policy_t {true}.source_timeout();
    }
  };

  /**
   * How a paced capture keeps in step with the pictures it captures.
   *
   * Inside a pacing group the capture thread wakes shortly before each picture is due and takes
   * one capture for the interval. A pointer update is a capture too. One that was waiting at
   * the wake used to take the interval and leave the picture, presented a moment later, until
   * the next wake: most of a frame interval late, and every picture after it as late until the
   * source skipped a frame. These rules keep the interval for the picture.
   */
  struct capture_picture_pacing_t {
    using time_point_t = std::chrono::steady_clock::time_point;
    using optional_time_t = std::optional<time_point_t>;

    /** How long past the moment a picture is due a capture that has only a pointer update keeps looking for it. */
    static constexpr std::chrono::milliseconds grace {1};
    /** How far before the expected moment a picture may have been presented while the group keeps its step. */
    static constexpr std::chrono::milliseconds step_tolerance {1};

    /**
     * Whether an image carries a desktop picture newer than the last one delivered. A capture
     * that only moves the pointer keeps the content time of the picture before it. A backend
     * that does not tell the two apart leaves the content time empty: each of its images is a
     * picture.
     */
    [[nodiscard]] static constexpr bool new_picture(const optional_time_t content, const optional_time_t delivered) noexcept {
      return !content || !delivered || *content != *delivered;
    }

    /** Whether a capture that has only a pointer update keeps looking for the picture due at `due`. */
    [[nodiscard]] static constexpr bool keep_looking(const time_point_t now, const time_point_t due) noexcept {
      return now < due + grace;
    }

    /**
     * Whether the group starts again from this picture. It was presented more than the tolerance
     * before the group expected it, so it was already waiting at the wake, and every later
     * picture would wait as long. Only where captures are paced at the display's own rate: a
     * faster display always has a picture waiting, and following it would capture more often
     * than the client asked for.
     */
    [[nodiscard]] static constexpr bool restart_from(
      const optional_time_t presented,
      const time_point_t expected,
      const bool at_display_rate
    ) noexcept {
      return at_display_rate && presented && *presented + step_tolerance < expected;
    }

    /** Whether a capture rate is the display's refresh rate, within one percent. */
    [[nodiscard]] static constexpr bool at_display_rate(
      const std::uint32_t capture_numerator,
      const std::uint32_t capture_denominator,
      const std::uint32_t display_numerator,
      const std::uint32_t display_denominator
    ) noexcept {
      if (capture_numerator == 0u || capture_denominator == 0u || display_numerator == 0u || display_denominator == 0u) {
        return false;
      }
      const auto capture = static_cast<std::uint64_t>(capture_numerator) * display_denominator;
      const auto display = static_cast<std::uint64_t>(display_numerator) * capture_denominator;
      return (capture > display ? capture - display : display - capture) * 100u <= display;
    }
  };

}  // namespace platf::dxgi::detail
