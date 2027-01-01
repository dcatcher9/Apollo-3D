/** @file src/video_encode_pacing.h
 *  @brief Encoder-owner image waits, including retained-source depth completion.
 */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <ratio>
#include <type_traits>
#include <utility>

// local includes
#include "thread_safe.h"

namespace video::detail {
  /** One encoder-owned source, retained until a newer capture replaces it.
   *
   * Receipt and conversion are separate: rejecting an early presentation must not discard the
   * only copy of the final changed image. This state never changes source timestamps or invents
   * content equality. A successful conversion retires pending work but keeps the image for
   * ordinary retained-source completion and same-display encoder rebuilds.
   */
  template<class Image>
  class latest_encode_source_t {
  public:
    /** Retain the newest capture. One that carries nothing new for the converter (metadata for
     * pixels an external provider owns, with an unchanged cursor) replaces the retained image but
     * neither schedules a conversion nor cancels one still owed for an earlier capture.
     */
    void observe(Image image, bool new_content = true) {
      latest_ = std::move(image);
      pending_ = static_cast<bool>(latest_) && (pending_ || new_content);
    }

    [[nodiscard]] const Image &latest() const noexcept {
      return latest_;
    }

    [[nodiscard]] bool pending() const noexcept {
      return pending_;
    }

    void converted() noexcept {
      pending_ = false;
    }

    [[nodiscard]] Image release() noexcept {
      pending_ = false;
      return std::exchange(latest_, Image {});
    }

    /** Return real content to a same-display replacement after either failure or a mode change.
     * A capture already waiting in the mailbox is newer and must win. Display reinitialization
     * owns disposal of old-device images, so never hand one back across that boundary. An image
     * without pixels (metadata for pixels an external provider owned) is never handed back
     * either: the replacement could only keep its black startup input for it.
     */
    template<class ImageEvent>
    void return_for_rebuild(ImageEvent &images, bool shutting_down, bool display_reinit_pending, bool holds_pixels = true) {
      if (latest_ && holds_pixels && !shutting_down && images.running() && !display_reinit_pending) {
        images.try_raise(release());
      }
    }

    [[nodiscard]] bool due(
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::time_point encode_target,
      bool force_idr = false,
      bool independent_conversion_pending = false
    ) const noexcept {
      return (pending_ || (latest_ && independent_conversion_pending)) &&
             (force_idr || now >= encode_target);
    }

    [[nodiscard]] std::optional<std::chrono::nanoseconds> remaining_wait(
      std::chrono::steady_clock::time_point now,
      std::chrono::steady_clock::time_point encode_target,
      bool independent_conversion_pending = false
    ) const noexcept {
      // An external provider can publish new pixels independently of desktop capture. Its
      // retained-source polls share the presentation deadline instead of adding a full frame
      // wait after the preceding conversion/encode. Ordinary depth-completion polls keep their
      // existing cadence-sized wait by leaving this opt-in false.
      if (!pending_ && !(latest_ && independent_conversion_pending)) {
        return std::nullopt;
      }
      return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::max(encode_target - now, std::chrono::steady_clock::duration::zero())
      );
    }

  private:
    Image latest_ {};
    bool pending_ = false;
  };

  /** A replacement cannot inherit a real image across capture generations.
   *
   * Compare the actual leases when starting the replacement. Capture may revoke its display
   * and drain the returned image after the previous encode loop has already exited. A weak
   * owner preserves identity across address reuse without delaying display retirement.
   * Frame one keeps the client's original startup handshake, even during a display restart.
   */
  template<class Display>
  [[nodiscard]] bool display_rebuild_needs_startup_hold(
    const std::weak_ptr<Display> &previous,
    const std::shared_ptr<Display> &current,
    int next_frame_nr
  ) noexcept {
    return next_frame_nr > 1 && (previous.owner_before(current) || current.owner_before(previous));
  }

  /** Longest wait for capture to deliver the desktop to a replacement encoder.
   *
   * After a live export releases the pixels, capture retries after one idle source wait and its
   * idle backoff (200 ms + 10 ms in platf::dxgi::detail::capture_wait_policy_t). Use the same
   * bound after a display restart, where the time of the next desktop update is unknown.
   */
  inline constexpr std::chrono::milliseconds desktop_after_export_wait {210};

  /** Holds back the black startup input of a replacement waiting for fresh pixels.
   *
   * Such an encoder starts with only its black startup input while capture re-reads the whole
   * desktop. Encoding that input, for the minimum-FPS keepalive or a recovery request, would flash
   * black (as an IDR, for a recovery). Until a conversion replaces it, or desktop_after_export_wait
   * has passed, the encode loop encodes nothing and waits only for capture: no keepalive or poll
   * deadline shortens that wait, so it cannot spin. An IDR requested meanwhile stays latched for
   * the first real frame.
   */
  class startup_input_hold_t {
  public:
    startup_input_hold_t(std::chrono::steady_clock::time_point now, bool hold) noexcept {
      if (hold) {
        deadline_ = now + desktop_after_export_wait;
      }
    }

    /** Whether the startup input is still held at `now`; the hold ends at its deadline. */
    [[nodiscard]] bool active(std::chrono::steady_clock::time_point now) noexcept {
      if (deadline_ && now >= *deadline_) {
        deadline_.reset();
      }
      return deadline_.has_value();
    }

    /** A conversion replaced the startup input. */
    void replaced() noexcept {
      deadline_.reset();
    }

    /** The image wait while held: the idle interval, cut at the deadline. */
    template<class Duration>
    [[nodiscard]] Duration wait(std::chrono::steady_clock::time_point now, Duration idle_interval) const noexcept {
      if (!deadline_) {
        return idle_interval;
      }
      const auto left = std::max(*deadline_ - now, std::chrono::steady_clock::duration::zero());
      return std::min(idle_interval, std::chrono::duration_cast<Duration>(left));
    }

  private:
    std::optional<std::chrono::steady_clock::time_point> deadline_;
  };

  /** The minimum-FPS keepalive target in milli-fps (`encoding_framerate`'s unit).
   *
   * The configured target `minimum_fps` (FPS; 0 picks a fifth of the stream rate, at least 10 FPS),
   * never above the stream rate. A desktop image wait that runs to this keepalive with nothing
   * pending encodes a repeat, and an independent provider's keepalive repeats its export, so a
   * faster target would send more pictures than the client asked for. A scheduler tick capped
   * those repeats at about 64/s while image waits ended there; on the deadline waiter they keep it.
   */
  [[nodiscard]] inline double minimum_fps_target(double minimum_fps, int encoding_framerate) noexcept {
    const double target = minimum_fps > 0.0 ? minimum_fps * 1000 : std::max(encoding_framerate / 5, 10000);
    return std::min(target, static_cast<double>(encoding_framerate));
  }

  /** Time left until the minimum-FPS keepalive is due.
   *
   * Capture and control wakes can end the image wait without submitting a picture. Measure
   * from the last submission so those wakes preserve the keepalive deadline.
   */
  [[nodiscard]] inline std::chrono::nanoseconds encode_keepalive_wait(
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point last_encode,
    std::chrono::nanoseconds keepalive_interval
  ) noexcept {
    return std::max(
      std::chrono::duration_cast<std::chrono::nanoseconds>(last_encode + keepalive_interval - now),
      std::chrono::nanoseconds::zero()
    );
  }

  /** Exact sleep before an independent provider converts its pending frame.
   *
   * A pending frame (a completed export, a capture, or another reason to poll the provider) that
   * is not yet due converts at its poll target, so `pending_wait` is the time left until then. An
   * image wait without a deadline waiter cannot end there: with this toolchain a condition-variable
   * wait that nothing notifies ends only at the next Windows scheduler tick (15.625 ms; see
   * safe::no_wait()). The Game 3D loop then claimed about 60 new frames/s of a 90 fps stream while
   * the game offered more. The loop instead sleeps this long on a high-resolution timer and then
   * takes, without waiting, whatever arrived meanwhile: a capture that arrives before the target is
   * early too and would convert at the same target, and a newer export frame replaces the pending
   * one, so neither needs to end the hold. Nothing is
   * held when the frame is already due or the keepalive comes first. One hold is at most a frame
   * interval and a control wake does not end it: a control request that arrives during a hold waits
   * at most the rest of it. The loop then re-checks for an IDR or reference invalidation, which
   * makes the pending frame the recovery frame instead of following it.
   */
  [[nodiscard]] inline std::optional<std::chrono::nanoseconds> provider_hold(
    std::optional<std::chrono::nanoseconds> pending_wait,
    std::chrono::nanoseconds keepalive_wait,
    std::chrono::nanoseconds frame_interval
  ) noexcept {
    if (!pending_wait || *pending_wait <= std::chrono::nanoseconds::zero() || *pending_wait > keepalive_wait) {
      return std::nullopt;
    }
    // Whole 100 ns timer units, rounded up so the timer never ends before the target.
    using timer_unit_t = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::ceil<timer_unit_t>(std::min(*pending_wait, frame_interval))
    );
  }

  /** How long before the next capture is expected the encode loop stops advancing pending
   * conversion work, so that a capture arriving on time is taken at once.
   */
  inline constexpr std::chrono::milliseconds pending_conversion_advance_margin {1};

  // A slider wake just ahead of a capture would otherwise run a retained conversion,
  // leaving too little time for the actual picture. Give that picture one period and
  // a little handoff jitter. No timer is restarted by subsequent control messages.
  [[nodiscard]] constexpr std::chrono::nanoseconds depth_edit_wait(
    std::chrono::steady_clock::time_point now,
    std::optional<std::chrono::steady_clock::time_point> last_picture,
    std::chrono::nanoseconds frame_interval
  ) noexcept {
    using namespace std::chrono_literals;
    if (!last_picture || *last_picture > now || frame_interval <= 0ns) {
      return 0ns;
    }
    const auto window = std::min(frame_interval + 2ms, std::chrono::nanoseconds {16ms});
    return std::max(window - (now - *last_picture), 0ns);
  }

  // A 60 fps player on a 90 Hz desktop alternates gaps of two and one
  // refreshes. After observing that pair, a slider wake in the second
  // refresh would otherwise start a retained conversion in front of the
  // next picture. Only real captures can establish or move this deadline.
  struct depth_edit_cadence_t {
    using clock = std::chrono::steady_clock;
    std::optional<clock::time_point> previous;
    bool two_ticks = false;
    bool expect_two_ticks = false;

    void captured(clock::time_point at, std::chrono::nanoseconds interval) noexcept {
      using namespace std::chrono_literals;
      const auto gap = previous ? at - *previous : clock::duration::zero();
      previous = at;
      expect_two_ticks = two_ticks && gap >= interval - 2ms && gap <= interval + 2ms;
      two_ticks = interval >= 11ms && interval <= 11200us &&
                  gap >= 2 * interval - 2ms && gap <= 2 * interval + 2ms;
    }

    std::chrono::nanoseconds wait(clock::time_point now, std::optional<clock::time_point> delivered,
                                  std::chrono::nanoseconds interval) const noexcept {
      using namespace std::chrono_literals;
      if (expect_two_ticks && previous && delivered && now >= *previous && now >= *delivered) {
        const auto window = std::min(2 * interval + 2ms, std::chrono::nanoseconds {24ms});
        return std::max(window - (now - *previous), 0ns);
      }
      return depth_edit_wait(now, delivered, interval);
    }
  };

  /** The bound of the encode loop's image wait, without hiding pending conversion behind the idle
   * heartbeat.
   *
   * The caller still converts/encodes on its normal owner. A pending conversion gets one
   * cadence-sized wait, not a zero-timeout spin or a faster stream of repeated encoded frames.
   * An unconverted capture can shorten that wait further to its presentation deadline; zero is
   * valid only when the caller can immediately retire that pending source on the encode owner.
   * Before the first real capture, there is no retained source to service on a timeout.
   */
  template<class Rep, class Period>
  auto encode_image_wait(
    std::chrono::duration<Rep, Period> idle_interval,
    std::chrono::nanoseconds frame_interval,
    bool has_retained_source,
    bool depth_pipeline_ready,
    bool conversion_poll_pending,
    std::optional<std::chrono::nanoseconds> pending_source_wait = std::nullopt
  ) {
    using namespace std::chrono_literals;
    using wait_duration_t = std::common_type_t<decltype(idle_interval), std::chrono::nanoseconds>;
    wait_duration_t wait = idle_interval;
    if (has_retained_source) {
      if (depth_pipeline_ready) {
        wait = 0ns;
      } else if (conversion_poll_pending) {
        wait = std::min(wait, wait_duration_t {std::max(frame_interval, std::chrono::nanoseconds {1ms})});
      }
      if (pending_source_wait) {
        wait = std::min(wait, wait_duration_t {std::max(*pending_source_wait, 0ns)});
      }
    }
    return wait;
  }

  /** The encode loop's image wait: it ends at a capture, a wake, the event's stop or `wait`,
   * whichever comes first. With `deadline_waiter` (platf::create_deadline_waiter()) a bound that
   * nothing ends earlier ends within that timer's precision, well under a millisecond, instead of
   * at the next scheduler tick up to 15.6 ms late (safe::deadline_waiter_t), which delayed a
   * pending capture past its presentation target, Host SBS's pending-inference re-poll and the
   * minimum-FPS keepalive. The loop's decisions are unchanged: a wait that reaches its bound still
   * returns no image, so whatever a timeout converted or encoded before it still does, only on time.
   */
  template<class ImageEvent, class Duration>
  auto pop_encode_image(ImageEvent &images, Duration wait, safe::deadline_waiter_t *deadline_waiter) {
    return deadline_waiter ? images.pop(wait, *deadline_waiter) : images.pop(wait);
  }

  /** Wait for a new capture for at most encode_image_wait(). */
  template<class ImageEvent, class Rep, class Period>
  auto wait_for_encode_image(
    ImageEvent &images,
    std::chrono::duration<Rep, Period> idle_interval,
    std::chrono::nanoseconds frame_interval,
    bool has_retained_source,
    bool depth_pipeline_ready,
    bool conversion_poll_pending,
    std::optional<std::chrono::nanoseconds> pending_source_wait = std::nullopt
  ) {
    return images.pop(encode_image_wait(idle_interval, frame_interval, has_retained_source, depth_pipeline_ready, conversion_poll_pending, pending_source_wait));
  }
}  // namespace video::detail
