/**
 * @file src/video_internal.h
 * @brief Declarations shared by the video encode loop and the capture session sources.
 */
#pragma once

// standard includes
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// local includes
#include "capture_display_retirement.h"
#include "logging.h"
#include "platform/common.h"
#include "sync.h"
#include "thread_safe.h"
#include "video.h"
#include "video_capture_generation.h"
#include "video_capture_test.h"
#include "video_frame_diagnostics.h"

namespace video {
  // Defined in video.cpp: one stage's elapsed time, collected when both of its ends are known.
  void log_diagnostic_elapsed(
    logging::min_max_avg_periodic_logger<double> &logger,
    const detail::diagnostic_timestamp_t &started,
    detail::diagnostic_clock_t::time_point ended
  );

  namespace detail {
    /**
     * What the capture worker asks of the machine: which display the session wants, opening
     * it, and the topology around it. Production uses real_capture_platform(); a test runs
     * the same worker against inert operations (capture_reinit_test_t).
     */
    struct capture_platform_t {
      using open_display_t = std::function<std::shared_ptr<platf::display_t>(
        const std::string &, const config_t &, platf::capture_backend_e, std::weak_ptr<platf::capture_display_retirement_t>
      )>;

      std::function<std::string()> preferred_display_name;
      std::function<void(const std::string &)> set_display_name;
      /// Re-enumerate the displays, keeping the index on the preferred (or else the current) one.
      std::function<void(std::vector<std::string> &, int &, const std::string &)> refresh_displays;
      /// Open for a session that has no display yet. Nothing retries this open, so a desktop
      /// that refuses Desktop Duplication ends in the other capture backend.
      open_display_t open_initial_display;
      /// Open again inside the reinitialization, whose loop retries a failure.
      open_display_t open_display;
      /// Open after a reinitialization, where a first failure is retried.
      open_display_t reopen_display;
      std::function<void()> adjust_thread_priority;
      std::function<std::uint64_t()> display_change_epoch;
      /// Optional: how recent the newest display change is. Unset reads as no recent change.
      std::function<std::optional<std::chrono::steady_clock::duration>()> time_since_display_change;
      /// Complete an owned topology repair before outputs are probed. The argument tells whether
      /// the worker is still wanted; false ends the worker.
      std::function<bool(const std::function<bool()> &)> reconcile_topology;
      /// Optional: called on each pass of the wait for the previous display's release.
      std::function<void()> waited_for_display_release;
    };
  }  // namespace detail

  // Defined in video.cpp.
  detail::capture_platform_t real_capture_platform();

  class capture_session_t {
  public:
    capture_session_t(
      img_event_t images,
      const config_t &config
#ifdef SUNSHINE_TESTS
      ,
      detail::capture_worker_test_callback_t test_callback = nullptr,
      void *test_state = nullptr,
      detail::capture_worker_test_callback_t test_before_admission = nullptr,
      std::optional<detail::capture_platform_t> test_platform = std::nullopt
#endif
    ):
        images_(std::move(images)),
        config_(config),
        platform_(
#ifdef SUNSHINE_TESTS
          test_platform ? std::move(*test_platform) :
#endif
                          real_capture_platform()
        )
#ifdef SUNSHINE_TESTS
        ,
        test_callback_(test_callback),
        test_state_(test_state),
        test_before_admission_(test_before_admission)
#endif
        ,
        thread_(&capture_session_t::run, this) {
    }

    ~capture_session_t() {
      stop();
    }

    capture_session_t(const capture_session_t &) = delete;
    capture_session_t &operator=(const capture_session_t &) = delete;
    capture_session_t(capture_session_t &&) = delete;
    capture_session_t &operator=(capture_session_t &&) = delete;

    void stop() {
      // A tracked native teardown may still retain the old display. End the image wait before
      // cancellation and join so the capture worker can leave its display-reference drain.
      images_->stop();
      run_control_.stop();
      generations_.stop();
      if (thread_.joinable()) {
        thread_.join();
      }
    }

    bool running() const {
      return run_control_.running();
    }

    detail::capture_generation_handoff_t::display_lease_t try_acquire_display() {
      return generations_.acquire();
    }

    bool reinit_pending() const {
      return generations_.reinit_pending();
    }

    void set_live_video_mode(std::optional<video_mode_change_t> mode) {
      live_video_mode_ = std::move(mode);
    }

#ifdef SUNSHINE_TESTS
    std::optional<video_mode_change_t> live_video_mode() {
      auto lock = live_video_mode_.lock();
      return *live_video_mode_;
    }
#endif

  private:
    void run();

    img_event_t images_;
    config_t config_;
    safe::signal_t run_control_;
    detail::capture_generation_handoff_t generations_;

    // Latest live video mode (0x3007) applied by the encode thread. run() folds it into
    // its own capture config so a *later* display reinitialization rebuilds at the current mode
    // instead of reverting to the mode negotiated at launch. The in-flight capture session is
    // retuned through display_t::set_client_frame_rate() rather than through this copy.
    sync_util::sync_t<std::optional<video_mode_change_t>> live_video_mode_;

    const detail::capture_platform_t platform_;

#ifdef SUNSHINE_TESTS
    detail::capture_worker_test_callback_t test_callback_;
    void *test_state_;
    detail::capture_worker_test_callback_t test_before_admission_;
#endif

    std::thread thread_;  ///< Last: run() starts only after all referenced state exists.
  };
}  // namespace video
