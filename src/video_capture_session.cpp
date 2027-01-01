/**
 * @file src/video_capture_session.cpp
 * @brief The capture session's worker thread: opening, capturing and reinitializing its display.
 */
// standard includes
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// local includes
#include "capture_display_retirement.h"
#include "capture_image_pool.h"
#include "config.h"
#include "logging.h"
#include "platform/common.h"
#include "system_tray.h"
#include "sync.h"
#include "video.h"
#include "video_capture_generation.h"
#include "video_capture_test.h"
#include "video_internal.h"

#ifdef SUNSHINE_TESTS
  #include <stdexcept>
#endif

using namespace std::literals;

namespace video {

  namespace {
    // Construct these only inside the diagnostics gate: the existing logger owns strings and
    // its tracker reads the clock during construction as well as collection.
    struct capture_stage_diagnostics_t {
      detail::diagnostic_content_tracker_t content;
      logging::min_max_avg_periodic_logger<double> new_content_age {
        info,
        "Video capture: new content age at handoff",
        "ms",
      };
      logging::min_max_avg_periodic_logger<double> repeated_content_age {
        info,
        "Video capture: retained content age at handoff",
        "ms",
      };

      void record(platf::img_t &img) {
        const auto ready = detail::diagnostic_clock_t::now();
        // An image whose pixels capture skipped is not the encoded content: it has neither a
        // content age nor a handoff to conversion (detail::diagnostic_captured_content_timestamp).
        img.diagnostic_capture_ready_timestamp = img.pixels_skipped ? detail::diagnostic_timestamp_t {} : ready;
        const auto timestamp = detail::diagnostic_captured_content_timestamp(img);
        const auto kind = content.observe(timestamp);
        if (kind != detail::diagnostic_content_e::unknown) {
          log_diagnostic_elapsed(
            kind == detail::diagnostic_content_e::new_content ? new_content_age : repeated_content_age,
            timestamp,
            ready
          );
        }
      }
    };
  }  // namespace

#ifdef SUNSHINE_TESTS
  namespace detail {
    capture_worker_test_context_t::capture_worker_test_context_t(
      const config_t &config,
      const img_event_t &images,
      void *cancel_state,
      bool (*running)(const void *) noexcept,
      bool (*wait_for_cancel)(void *, std::chrono::milliseconds) noexcept
    ):
        config(config),
        images(images),
        cancel_state_(cancel_state),
        running_(running),
        wait_for_cancel_(wait_for_cancel) {
    }

    bool capture_worker_test_context_t::running() const noexcept {
      return running_(cancel_state_);
    }

    bool capture_worker_test_context_t::wait_for_cancel(std::chrono::milliseconds timeout) const noexcept {
      return wait_for_cancel_(cancel_state_, timeout);
    }

    struct capture_worker_test_access {
      static void invoke(
        const config_t &config,
        const img_event_t &images,
        safe::signal_t &run_control,
        capture_worker_test_callback_t callback,
        void *state
      ) noexcept {
        const capture_worker_test_context_t borrowed {
          config,
          images,
          &run_control,
          [](const void *cancel_state) noexcept {
            return static_cast<const safe::signal_t *>(cancel_state)->running();
          },
          [](void *cancel_state, std::chrono::milliseconds timeout) noexcept {
            auto &run_control = *static_cast<safe::signal_t *>(cancel_state);
            (void) run_control.pop(timeout);
            return !run_control.running();
          },
        };
        callback(state, borrowed);
      }
    };
  }  // namespace detail
#endif

  void capture_session_t::run() {
    auto &images = images_;
    auto &config = config_;
    auto &run_control = run_control_;
    auto &live_video_mode = live_video_mode_;

    auto fg = util::fail_guard([&]() {
      run_control.stop();
      images->stop();
      generations_.stop();
    });

#ifdef SUNSHINE_TESTS
    if (test_before_admission_) {
      detail::capture_worker_test_access::invoke(config, images, run_control, test_before_admission_, test_state_);
    }
#endif

    // The old initial-context pop rejected a stop that won before worker admission.
    if (!run_control.running()) {
      return;
    }

#ifdef SUNSHINE_TESTS
    if (test_callback_) {
      detail::capture_worker_test_access::invoke(config, images, run_control, test_callback_, test_state_);
      return;
    }
#endif

    std::vector<std::string> display_names;
    int display_p = -1;
    std::shared_ptr<platf::display_t> disp;
    auto generation = generations_.begin();
    if (!generation) {
      return;
    }
    // The capture thread detaches on every exit. A final owner arriving later deletes normally;
    // a display already returned to this thread is destroyed here, outside admission/slot locks.
    auto detach_generation = util::fail_guard([&]() {
      (void) generations_.revoke(generation);
      auto returned = generation->retirement()->detach();
    });
    capture_backend_failover_t capture_failover;
    // Display-change evidence starts before a duplication opens: a change after open invalidates it.
    auto display_epoch_at_open = platform_.display_change_epoch();
    std::string active_display_name;
    const auto initial_display_name = platform_.preferred_display_name();
    if (!initial_display_name.empty()) {
      active_display_name = initial_display_name;
      disp = platform_.open_initial_display(initial_display_name, config, capture_failover.preferred_backend(), generation->retirement());
      if (disp) {
        capture_failover.note_backend_opened(disp->capture_backend(), display_epoch_at_open);
      }
    }
    if (!disp && detail::capture_display_release_wait_cancelled(run_control.running(), images->running())) {
      return;
    }
    if (!disp) {
      // Get all the monitor names now, rather than at boot, to
      // get the most up-to-date list available monitors
      platform_.refresh_displays(display_names, display_p, {});
      if (active_display_name != display_names[display_p]) {
        capture_failover.reset();
        active_display_name = display_names[display_p];
      }
      disp = platform_.open_initial_display(active_display_name, config, capture_failover.preferred_backend(), generation->retirement());
      if (disp) {
        capture_failover.note_backend_opened(disp->capture_backend(), display_epoch_at_open);
        platform_.set_display_name(active_display_name);
      } else {
        return;
      }
    }

    if (!generations_.publish(generation, disp)) {
      return;
    }

    detail::capture_image_pool_t<12> image_pool {detail::capture_image_retention_e::reclaim_idle};
    auto pull_free_image_callback = [&](std::shared_ptr<platf::img_t> &img_out) -> bool {
      img_out.reset();
      while (run_control.running()) {
        img_out = image_pool.try_acquire([&] {
          return disp->alloc_img();
        });
        if (img_out) {
          return true;
        }
        std::this_thread::sleep_for(1ms);
      }
      return false;
    };

    // Capture takes place on this thread
    platform_.adjust_thread_priority();

    bool capture_cursor = true;
    auto capture_diagnostics = detail::make_diagnostic_state<capture_stage_diagnostics_t>(
      config::sunshine.diagnostics_enabled
    );
    while (run_control.running()) {
      std::uint64_t captured_frames = 0;
      const auto backend = disp->capture_backend();
      // WGC does not restart on every display change, so a stand-in attempt is ended here.
      const bool wgc_stands_in = backend == platf::capture_backend_e::wgc;
      bool ddup_retry_requested = false;
      auto push_captured_image_callback = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        if (!run_control.running() || !images->running()) {
          return false;
        }
        if (wgc_stands_in && capture_failover.ddup_retry_due(platform_.display_change_epoch())) {
          ddup_retry_requested = true;
          return false;
        }

        if (frame_captured) {
          if (capture_diagnostics && img) {
            capture_diagnostics->record(*img);
          }
          ++captured_frames;
          images->raise(std::move(img));
        }

        return true;
      };

      const auto capture_started = std::chrono::steady_clock::now();
      auto status = disp->capture(push_captured_image_callback, pull_free_image_callback, &capture_cursor);
      if (ddup_retry_requested && run_control.running() && images->running()) {
        status = platf::capture_e::reinit;
      }
      if (capture_failover.note_capture_result({
            backend,
            status,
            captured_frames,
            std::chrono::steady_clock::now() - capture_started,
            display_epoch_at_open,
            platform_.display_change_epoch(),
            platform_.time_since_display_change ? platform_.time_since_display_change() : std::nullopt,
          })) {
        BOOST_LOG(warning) << "Desktop Duplication failed repeatedly before stable capture without a "sv
                              "display-mode change; using Windows.Graphics.Capture until the display changes."sv;
        system_tray::update_tray_notice(
          "Screen capture changed",
          "Desktop Duplication kept failing, so Windows.Graphics.Capture is used until the display changes."
        );
      } else if (backend == platf::capture_backend_e::wgc && capture_failover.preferred_backend() == platf::capture_backend_e::ddup) {
        BOOST_LOG(info) << "The display changed while Windows.Graphics.Capture stood in; trying Desktop Duplication again."sv;
      }

      switch (status) {
        case platf::capture_e::error:
          BOOST_LOG(warning) << "Display capture failed; rebuilding the automatic capture backend."sv;
          [[fallthrough]];
        case platf::capture_e::reinit:
          {
            (void) generations_.revoke(generation);
            // End the idle wait so the encode loop can release the revoked display now.
            if (config.encode_wake) {
              config.encode_wake->wake();
            }

            // Some classes of images contain references to the display --> display won't delete unless img is deleted
            image_pool.clear();

            // Revoke admission before dropping capture's strong reference. The original control
            // block includes ordinary borrowers, partial/retiring encoders and shared_from_this.
            disp.reset();
            std::unique_ptr<platf::display_t> returned_display;
            while (!(returned_display = generation->retirement()->wait_for(0ms))) {
              // Preserve the old wait's drain, including a retained source returned by encode_run.
              while (images->try_pop()) {
              }

              if (platform_.waited_for_display_release) {
                platform_.waited_for_display_release();
              }

              if (detail::capture_display_release_wait_cancelled(run_control.running(), images->running())) {
                return;
              }
              returned_display = generation->retirement()->wait_for(20ms);
              if (returned_display) {
                break;
              }
            }
            // Normal reinitialization deletes on the capture thread, before topology or reopen.
            returned_display.reset();
            // A plain Windows image does not retain display_t. Always discard it after final
            // display release, even when no encoder ever acquired this generation.
            while (images->try_pop()) {
            }

            // The old DDUP/NVENC references are gone. Complete the owned topology
            // repair before probing outputs, rather than racing a game-exit repair
            // on the session-monitor worker and then opening a transient display.
            if (!platform_.reconcile_topology([&]() {
                  return run_control.running() && images->running();
                })) {
              return;
            }
            auto next_generation = generations_.begin();
            if (!next_generation) {
              return;
            }
            generation = std::move(next_generation);
            display_epoch_at_open = platform_.display_change_epoch();
            // Windows can revoke duplication before the live mode is verified and published.
            // Read the latest tuple after topology repair and display lookup, immediately before
            // each open. Never hold the mode lock over a display operation or driver retry.
            const auto adopt_live_mode = [&] {
              auto lg = live_video_mode.lock();
              if (*live_video_mode) {
                const auto &mode = **live_video_mode;
                config.width = mode.width;
                config.height = mode.height;
                config.framerate = mode.framerate;
                config.framerateX100 = mode.framerateX100;
                config.encodingFramerate = mode.encodingFramerate;
                config.bitrate = mode.bitrate;
              }
            };
            // Reopen the display this session was already capturing before looking for another
            // one, as the first open of the session does. Enumerating the outputs probes every
            // adapter and output while the viewer waits, and is only needed when that display is
            // gone or cannot be opened.
            {
              const auto session_display_name = platform_.preferred_display_name();
              if (!session_display_name.empty() && session_display_name == active_display_name) {
                adopt_live_mode();
                disp = platform_.open_display(active_display_name, config, capture_failover.preferred_backend(), generation->retirement());
                if (disp) {
                  capture_failover.note_backend_opened(disp->capture_backend(), display_epoch_at_open);
                }
              }
            }
            while (!disp && run_control.running()) {
              // Release the display before reenumerating displays, since some capture backends
              // only support a single display session per device/application.
              disp.reset();

              // Refresh display names since a display removal might have caused the reinitialization
              const auto preferred_display_name = platform_.preferred_display_name();
              platform_.refresh_displays(display_names, display_p, preferred_display_name);

              if (active_display_name != display_names[display_p]) {
                capture_failover.reset();
                active_display_name = display_names[display_p];
              }

              // The production reopen sleeps between its retries.
              adopt_live_mode();
              disp = platform_.reopen_display(active_display_name, config, capture_failover.preferred_backend(), generation->retirement());
              if (disp) {
                capture_failover.note_backend_opened(disp->capture_backend(), display_epoch_at_open);
                platform_.set_display_name(active_display_name);
                break;
              }
            }
            if (!disp) {
              return;
            }

            // Driver open can straddle publication of a verified refresh change.
            // Do this before exposing the display to the encode thread, which
            // owns all later cadence changes. Do not reopen or change geometry.
            const auto opened_rate = config.framerate;
            const auto opened_rate_x100 = config.framerateX100;
            adopt_live_mode();
            if (config.framerate != opened_rate || config.framerateX100 != opened_rate_x100) {
              disp->set_client_frame_rate(config.framerate, config.framerateX100);
            }
            if (!generations_.publish(generation, disp)) {
              return;
            }
            continue;
          }
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted:
          return;
        default:
          BOOST_LOG(error) << "Unrecognized capture status ["sv << (int) status << ']';
          return;
      }
    }
  }

#ifdef SUNSHINE_TESTS
  namespace detail {
    struct capture_worker_test_t::impl_t {
      capture_session_t capture;

      impl_t(
        config_t config,
        img_event_t images,
        capture_worker_test_callback_t callback,
        void *state,
        capture_worker_test_callback_t before_admission
      ):
          capture(std::move(images), config, callback, state, before_admission) {
      }
    };

    capture_worker_test_t::capture_worker_test_t(
      config_t config,
      img_event_t images,
      capture_worker_test_callback_t callback,
      void *state,
      capture_worker_test_callback_t before_admission
    ) {
      if (!images || !callback) {
        throw std::invalid_argument("The inert capture worker requires images and a callback");
      }
      impl_ = std::make_unique<impl_t>(std::move(config), std::move(images), callback, state, before_admission);
    }

    capture_worker_test_t::~capture_worker_test_t() = default;

    void capture_worker_test_t::stop() {
      impl_->capture.stop();
    }

    bool capture_worker_test_t::running() const {
      return impl_->capture.running();
    }

    void capture_worker_test_t::set_live_video_mode(std::optional<video_mode_change_t> mode) {
      impl_->capture.set_live_video_mode(std::move(mode));
    }

    std::optional<video_mode_change_t> capture_worker_test_t::live_video_mode() const {
      return impl_->capture.live_video_mode();
    }

    struct capture_reinit_test_t::impl_t {
      capture_session_t capture;

      // A test opens and reopens through the same operation, and its repair takes no argument.
      static capture_platform_t platform_of(capture_reinit_test_hooks_t hooks) {
        capture_platform_t platform;
        platform.preferred_display_name = std::move(hooks.preferred_display_name);
        platform.set_display_name = std::move(hooks.set_display_name);
        platform.refresh_displays = std::move(hooks.refresh_displays);
        platform.open_initial_display = hooks.open_display;
        platform.reopen_display = hooks.open_display;
        platform.open_display = std::move(hooks.open_display);
        platform.adjust_thread_priority = std::move(hooks.adjust_thread_priority);
        platform.display_change_epoch = std::move(hooks.display_change_epoch);
        platform.reconcile_topology = [reconcile = std::move(hooks.reconcile_topology)](const std::function<bool()> &) {
          return reconcile();
        };
        platform.waited_for_display_release = std::move(hooks.waited_for_display_release);
        return platform;
      }

      impl_t(config_t config, img_event_t images, capture_reinit_test_hooks_t hooks):
          capture(std::move(images), config, nullptr, nullptr, nullptr, platform_of(std::move(hooks))) {
      }
    };

    capture_reinit_test_t::capture_reinit_test_t(config_t config, img_event_t images, capture_reinit_test_hooks_t hooks) {
      if (!images || !hooks.preferred_display_name || !hooks.set_display_name || !hooks.refresh_displays || !hooks.open_display || !hooks.adjust_thread_priority || !hooks.display_change_epoch || !hooks.reconcile_topology) {
        throw std::invalid_argument("The full inert capture worker requires every physical operation");
      }
      impl_ = std::make_unique<impl_t>(std::move(config), std::move(images), std::move(hooks));
    }

    capture_reinit_test_t::~capture_reinit_test_t() = default;

    void capture_reinit_test_t::stop() {
      impl_->capture.stop();
    }

    bool capture_reinit_test_t::running() const {
      return impl_->capture.running();
    }

    bool capture_reinit_test_t::reinit_pending() const {
      return impl_->capture.reinit_pending();
    }

    std::shared_ptr<platf::display_t> capture_reinit_test_t::current_display() {
      return impl_->capture.try_acquire_display().display();
    }

    void capture_reinit_test_t::set_live_video_mode(std::optional<video_mode_change_t> mode) {
      impl_->capture.set_live_video_mode(std::move(mode));
    }
  }  // namespace detail
#endif

}  // namespace video
