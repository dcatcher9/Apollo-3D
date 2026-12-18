/**
 * @file src/video.h
 * @brief Declarations for video.
 */
#pragma once

// standard includes
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <vector>

// local includes
#include "config.h"
#include "game_stereo.h"
#include "host_sbs/telemetry_perf.h"
#include "input.h"
#include "platform/common.h"
#include "stream_gamma.h"
#include "thread_safe.h"
#include "video_colorspace.h"
#include "video_encode_pacing.h"
#include "video_format.h"
#include "video_frame_diagnostics.h"

namespace stream::detail {
  class atomic_presentation_t;
}

namespace video {
  // The broadcast worker should never be allowed to accumulate hundreds of milliseconds of
  // already encoded video. Three frames absorb ordinary encoder/network scheduling jitter while
  // keeping recovery bounded when the sender cannot keep up.
  constexpr std::uint32_t ENCODED_PACKET_QUEUE_LIMIT = 3;
  constexpr std::size_t ENCODED_FRAME_BUFFER_POOL_LIMIT =
    ENCODED_PACKET_QUEUE_LIMIT + 1;
  constexpr std::size_t ENCODED_FRAME_BUFFER_RETAIN_LIMIT = 16 * 1024 * 1024;

  /** Hand driver-sensitive destruction to the process-lifetime tracked worker service. */
  void launch_async_teardown_worker(std::packaged_task<void()> task);

  /** Seal and join tracked GPU/driver workers before task-pool and process-global teardown. */
  void drain_async_teardown_workers() noexcept;

  namespace detail {
    using frame_time_point_t = std::chrono::steady_clock::time_point;
    using optional_frame_time_point_t = std::optional<frame_time_point_t>;

    /** Select the timestamp of the pixels a conversion actually rendered.
     *
     * `presentation_timestamp` remains a separate encode/RTP cadence identity. Host SBS may
     * instead render a matched buffered source or repeat an already packed output; capture
     * backends may also report a cursor-only presentation over retained desktop content.
     */
    constexpr optional_frame_time_point_t select_rendered_content_timestamp(
      bool repeats_prior_output,
      optional_frame_time_point_t prior_output_content_timestamp,
      bool renders_matched_source,
      optional_frame_time_point_t matched_content_timestamp,
      optional_frame_time_point_t matched_presentation_timestamp,
      optional_frame_time_point_t current_content_timestamp,
      optional_frame_time_point_t current_presentation_timestamp
    ) noexcept {
      if (repeats_prior_output) {
        return prior_output_content_timestamp;
      }

      if (renders_matched_source) {
        return matched_content_timestamp ?
                 matched_content_timestamp :
                 matched_presentation_timestamp;
      }

      return current_content_timestamp ?
               current_content_timestamp :
               current_presentation_timestamp;
    }

    /** Select the actual pixel age for content diagnostics, never processing elapsed or RTP. */
    constexpr optional_frame_time_point_t select_content_timestamp(
      optional_frame_time_point_t rendered_content_timestamp,
      optional_frame_time_point_t presentation_timestamp
    ) noexcept {
      return rendered_content_timestamp ?
               rendered_content_timestamp :
               presentation_timestamp;
    }

    /** The captured pixels' timestamp that the capture and conversion diagnostics age an image by,
     *  or none for an image whose pixels capture skipped. While an external export (Game 3D) owns
     *  the stream such an image carries the last copied desktop's timestamps, but the encoder
     *  converts the export: its age describes nothing encoded and grew without bound (live 10-07,
     *  115 s). The export's age is the output stage's, from its rendered content timestamp. */
    inline optional_frame_time_point_t diagnostic_captured_content_timestamp(const platf::img_t &img) noexcept {
      return img.pixels_skipped ? std::nullopt : select_content_timestamp(img.content_timestamp, img.frame_timestamp);
    }

    /** The first output of a replacement encoder has no preceding input-image proof. */
    [[nodiscard]] constexpr bool encoder_input_was_retained(
      const bool first_encoder_output,
      const bool converted_frame
    ) noexcept {
      return !first_encoder_output && !converted_frame;
    }

    /** Wire latency is current conversion-to-send work; retained inputs have no new sample. */
    [[nodiscard]] constexpr std::uint16_t frame_processing_latency_tenths_ms(
      optional_frame_time_point_t processing_started,
      const frame_time_point_t sent_at
    ) noexcept {
      if (!processing_started || sent_at < *processing_started) {
        return 0;
      }
      const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                sent_at - *processing_started
      )
                                .count();
      return static_cast<std::uint16_t>(std::min<std::int64_t>(
        (elapsed_us + 50) / 100,
        std::numeric_limits<std::uint16_t>::max()
      ));
    }

    /** A capture reinit wait must yield to either side of its shutdown handoff. */
    constexpr bool capture_display_release_wait_cancelled(
      bool capture_queue_running,
      bool image_queue_running
    ) noexcept {
      return !capture_queue_running || !image_queue_running;
    }

    struct encode_frame_schedule_t {
      frame_time_point_t presentation_timestamp {};
      frame_time_point_t next_encode_target {};
    };

    /** Resolve the same cadence rebase that historically ran immediately after convert().
     *
     * The returned next target is scheduler state, not a source/content timestamp. Computing it
     * before conversion lets a converter use remaining cadence slack without changing the RTP
     * presentation timestamp or the first-frame/discontinuity behavior.
     */
    constexpr encode_frame_schedule_t select_encode_frame_schedule(
      const frame_time_point_t source_presentation_timestamp,
      const frame_time_point_t current_encode_target,
      const std::chrono::steady_clock::duration frame_interval,
      const std::chrono::steady_clock::duration variation_threshold
    ) noexcept {
      const auto presentation_timestamp =
        source_presentation_timestamp - current_encode_target < variation_threshold ?
          current_encode_target :
          source_presentation_timestamp;
      return {
        presentation_timestamp,
        presentation_timestamp + frame_interval,
      };
    }
  }  // namespace detail

  /* Host-side SBS 3D mode selected at launch or by atomic-presentation v2.
     Must match the SBS_MODE_* wire values in the client's moonlight-common-c Limelight.h. */
  enum sbs_mode_e : int {
    SBS_OFF = 0,  ///< No host depth; encoder emits a plain W x H frame.
    SBS_AI = 1,  ///< Sunshine AI pipeline; encoder emits 2W x H.
    SBS_GAME_MONO = 2,  ///< Discover an external game provider while encoding ordinary W x H.
    SBS_GAME_SBS = 3,  ///< External authored SBS, or duplicate-eye fallback, encoded at exact 2W x H.
  };

  /**
   * Host SBS telemetry is sampled only while a negotiated client subscription is enabled.
   * The control thread updates this shared latch; the render thread only performs atomic reads.
   */
  class sbs_telemetry_subscription_t {
  public:
    void update(bool enabled, bool focused, std::uint16_t interval_ms) noexcept {
      _focused.store(focused, std::memory_order_relaxed);
      _interval_ms.store(interval_ms, std::memory_order_relaxed);
      _enabled.store(enabled, std::memory_order_release);
    }

    [[nodiscard]] bool enabled() const noexcept {
      return _enabled.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool focused() const noexcept {
      return _focused.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint16_t interval_ms() const noexcept {
      return _interval_ms.load(std::memory_order_relaxed);
    }

  private:
    std::atomic_bool _enabled {false};
    std::atomic_bool _focused {false};
    std::atomic_uint16_t _interval_ms {500};
  };

  enum class sbs_telemetry_sample_status_e : std::uint8_t {
    unavailable,
    ready,
    failed,
  };

  namespace sbs_telemetry_valid_field {
    constexpr std::uint32_t config = 1u << 0;
    constexpr std::uint32_t effective_pop = 1u << 1;
    constexpr std::uint32_t edge = 1u << 2;
    constexpr std::uint32_t anchor = 1u << 4;
    constexpr std::uint32_t subject = 1u << 5;
    constexpr std::uint32_t valid_fraction = 1u << 6;
    constexpr std::uint32_t range = 1u << 7;
    constexpr std::uint32_t faults = 1u << 10;
    /** Wire bits 3, 8 and 9 that protocol 13 clients parse and the host never sets. */
    constexpr std::uint32_t reserved = (1u << 3) | (1u << 8) | (1u << 9);
  }  // namespace sbs_telemetry_valid_field

  namespace sbs_telemetry_runtime_flag {
    constexpr std::uint32_t profile_initialized = 1u << 0;
    constexpr std::uint32_t adaptive_enabled = 1u << 1;
    constexpr std::uint32_t pop_classified = 1u << 2;
    constexpr std::uint32_t anchor_valid = 1u << 3;
    constexpr std::uint32_t range_collapsed = 1u << 6;
    constexpr std::uint32_t depth_ready = 1u << 7;
    /** Wire bits 4, 5 and 8 that protocol 13 clients parse and the host never sets. */
    constexpr std::uint32_t reserved = (1u << 4) | (1u << 5) | (1u << 8);
  }  // namespace sbs_telemetry_runtime_flag

  /**
   * One renderer-produced Host SBS telemetry sample. This is an internal native structure, not a
   * wire layout; stream_wire.cpp serializes it field-by-field into the fixed 240-byte protocol body.
   */
  struct sbs_telemetry_snapshot_t {
    sbs_telemetry_sample_status_e status = sbs_telemetry_sample_status_e::unavailable;
    std::uint32_t generation = 0;
    std::uint32_t sequence = 0;
    std::uint32_t valid_fields = 0;
    std::uint32_t runtime_flags = 0;
    std::uint16_t depth_width = 0;
    std::uint16_t depth_height = 0;
    std::uint8_t zero_plane_mode = 0;
    float pop_floor = 0.0f;
    float pop_ceiling = 0.0f;
    float effective_pop = 0.0f;
    float edge_fraction = -1.0f;
    float zero_anchor_shift_px = 0.0f;
    float subject_depth = 0.0f;
    float valid_depth_fraction = 0.0f;
    float effective_range_width = 0.0f;
    std::uint32_t empty_raw_count = 0;
    std::uint32_t collapsed_raw_count = 0;
    std::uint32_t sampled_frame_id = 0;
    std::shared_ptr<models::host_sbs_telemetry::collector> performance;
  };

  /** Apply the configured fields shared by unavailable, ready, and failed telemetry snapshots. V2
   * has fixed pop and no legacy zero-plane/adaptive-pop authority; telemetry receives a stable
   * neutral plane placeholder because VALID_CONFIG requires a nonzero configuration mode.
   */
  void apply_sbs_telemetry_config(
    sbs_telemetry_snapshot_t &snapshot,
    const config::video_t::sbs_t &settings
  ) noexcept;

  /** Allocate a nonzero renderer generation. Called for every encode-device rebuild/reset. */
  std::uint32_t next_sbs_telemetry_generation() noexcept;

  /* Atomic live presentation change requested by the client via the v2 0x3007 control message.
     Resolution, frame rate, and Host SBS mode form one immutable transaction. A strictly
     bitrate-only NVENC change may reconfigure the proven live session; unsupported or failed
     reconfiguration falls back to the same rebuild path.

     These are post-validation encoder values, not the client's raw request. The control handler
     applies the same clamp and FEC/audio wire-budget deduction that RTSP ANNOUNCE applies, so a
     live change and a fresh launch produce an identical encoder budget for the same request. */
  struct video_mode_change_t {
    int width;  // Base (per-eye) width; SBS doubling is applied on top of this.
    int height;
    int framerate;  // Whole frames per second, used for per-frame bitrate budgeting.
    int framerateX100;  // Exact rate in hundredths of a hertz; preserves 23.976/29.97.
    int encodingFramerate;  // Requested display framerate in millihertz.
    int bitrate;  // Encoder budget in kbps, after the wire-budget transformation.
    // Opaque client-generated correlation token. The host never interprets or validates it and
    // never assumes an ordering from it; it exists only to be echoed back in the acknowledgement.
    std::uint32_t request_id;
    // Host-generated transaction identity. Client request ids are opaque and may be duplicated,
    // so end-to-end serialization must never use them to match an encoder completion.
    std::uint64_t transaction_id = 0;
    // Atomic presentation binds the desired Host SBS mode to this immutable request.
    int requested_sbs_mode = SBS_OFF;
  };

  namespace detail {
    /**
     * Admit only a live request whose complete geometry and cadence already match the running
     * encoder. The bitrate and opaque request identities are intentionally excluded. A Host SBS
     * mode difference owns a geometry transition and therefore fails this fast path closed.
     */
    constexpr bool is_nvenc_bitrate_only_reconfigure_candidate(
      const video_mode_change_t &active,
      const video_mode_change_t &requested
    ) noexcept {
      return requested.bitrate > 0 &&
             requested.requested_sbs_mode == active.requested_sbs_mode &&
             requested.width == active.width &&
             requested.height == active.height &&
             requested.framerate == active.framerate &&
             requested.framerateX100 == active.framerateX100 &&
             requested.encodingFramerate == active.encodingFramerate;
    }
  }  // namespace detail

  /**
   * What an encode session is actually running, as opposed to what the client asked for.
   *
   * The two can legitimately differ: an oversized width is capped to the codec ceiling with the
   * height scaled to preserve aspect, and the bitrate is the post-budget encoder value rather than
   * the requested wire budget. `width`/`height` are the BASE (per-eye) values, i.e. before any SBS
   * doubling, so they remain directly comparable to what the client requested.
   */
  struct effective_video_mode_t {
    int width;
    int height;
    int framerateX100;
    int bitrate;
    // Complete applied-presentation state used by atomic-presentation v2. The original four
    // fields stay first for source compatibility with legacy aggregate initializers.
    int source_width = 0;
    int source_height = 0;
    int encoded_width = 0;
    int encoded_height = 0;
    int sbs_mode = SBS_OFF;
    std::uint32_t generation = 0;
  };

  /** Advance a per-session applied-state generation, reserving zero for "not proven yet". */
  [[nodiscard]] constexpr std::uint32_t next_effective_video_mode_generation(
    std::uint32_t current
  ) noexcept {
    const auto next = current + 1;
    return next == 0 ? 1 : next;
  }

  /** Coherent bitrate/cadence pair consumed by the packet sender. */
  struct effective_video_pacing_t {
    int bitrate;
    int framerate_millihz;
  };

  /**
   * Latest effective mode, published by the encode loop and readable by any thread.
   *
   * A client that is told its request was refused still needs to know what is running, so this is
   * seeded with the launch mode and is never empty.
   */
  class effective_video_mode_publisher_t {
  public:
    explicit effective_video_mode_publisher_t(const effective_video_mode_t &initial):
        _mode {initial},
        _pacing {pack_pacing(initial)} {
    }

    void publish(const effective_video_mode_t &mode) {
      std::lock_guard lock {_mutex};
      _mode = mode;
      // Publish the pair only after `_mode` has been replaced, while retaining the mutex through
      // the release store. A refusal can therefore never observe a new effective mode paired with
      // the previous send cadence.
      _pacing.store(pack_pacing(mode), std::memory_order_release);
    }

    [[nodiscard]] effective_video_mode_t current() const {
      std::lock_guard lock {_mutex};
      return _mode;
    }

    [[nodiscard]] effective_video_pacing_t pacing() const noexcept {
      const auto packed = _pacing.load(std::memory_order_acquire);
      return {
        static_cast<int>(static_cast<std::uint32_t>(packed >> 32)),
        static_cast<int>(static_cast<std::uint32_t>(packed)),
      };
    }

  private:
    [[nodiscard]] static std::uint64_t pack_pacing(
      const effective_video_mode_t &mode
    ) noexcept {
      const auto bitrate = static_cast<std::uint32_t>(std::max(0, mode.bitrate));
      const auto framerate_millihz = static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(
          static_cast<std::int64_t>(mode.framerateX100) * 10,
          0,
          std::numeric_limits<std::uint32_t>::max()
        )
      );
      return (static_cast<std::uint64_t>(bitrate) << 32) | framerate_millihz;
    }

    mutable std::mutex _mutex;
    effective_video_mode_t _mode;
    std::atomic<std::uint64_t> _pacing;
  };

  /**
   * Ends the session encode loop's current wait so it services a control request promptly.
   *
   * The control stream raises IDR, reference-invalidation, stream-gamma, video-mode and shutdown
   * requests on the session's mail, and capture raises a display reinitialization, without
   * signalling the image wait. The active remote encode loop installs its image wait's wake here
   * so requests can be serviced during a static desktop or provider frame. The owner clears the
   * wake on exit.
   */
  class encode_wake_t {
  public:
    void install(std::function<void()> wake) {
      std::lock_guard lock {_mutex};
      _wake = std::move(wake);
    }

    /** Call after raising the request, from any thread. */
    void wake() const {
      std::function<void()> wake;
      {
        std::lock_guard lock {_mutex};
        wake = _wake;
      }
      if (wake) {
        wake();
      }
    }

  private:
    mutable std::mutex _mutex;
    std::function<void()> _wake;
  };

  struct video_mode_request_ref_t {
    std::uint32_t request_id;
    std::uint64_t transaction_id;
  };

  /** Base desktop geometry/cadence that must accompany an effective encoder mode. */
  struct desktop_video_mode_t {
    int width;
    int height;
    int framerate_millihz;
  };

  /**
   * Outcome of installing a live video mode, reported by the encode loop once an encode session
   * has actually been created. Only this loop knows the geometry that was really installed, so it
   * is the only place that can answer a 0x3007 request truthfully.
   */
  struct video_mode_applied_t {
    // Every request this encode session answers. More than one when a client's requests were
    // collapsed: the newest is honoured and the rest are reported as not applied.
    std::vector<video_mode_request_ref_t> requests;
    // False when the requests were superseded, or when the mode had to be rolled back because the
    // encoder refused it. `mode` then describes what is running instead.
    bool applied;
    effective_video_mode_t mode;
    // The encode loop can clamp an output independently of the virtual desktop, so this records
    // the last proven base desktop contract. A failed geometry transaction restores this exact
    // mode before the stream worker admits another request.
    desktop_video_mode_t desktop_mode;
  };

  /* Encoding configuration requested by remote client */
  struct config_t {
    // DO NOT CHANGE ORDER OR ADD FIELDS IN THE MIDDLE!!!!!
    // ONLY APPEND NEW FIELD AFTERWARDS!!!!!!!!!
    // BIG F WORD to Sunshine!!!!!!!!!
    int width;  // Video width in pixels
    int height;  // Video height in pixels
    int framerate;  // Requested framerate, used in individual frame bitrate budget calculation
    int bitrate;  // Video bitrate in kilobits (1000 bits) for requested framerate
    int slicesPerFrame;  // Number of slices per frame
    int numRefFrames;  // Max number of reference frames

    /* Requested color range and SDR encoding colorspace, HDR encoding colorspace is always BT.2020+ST2084
       Color range (encoderCscMode & 0x1) : 0 - limited, 1 - full
       SDR encoding colorspace (encoderCscMode >> 1) : 0 - BT.601, 1 - BT.709, 2 - BT.2020 */
    int encoderCscMode;

    int videoFormat;  ///< One of the `video_format_*` codec numbers.

    /* Encoding color depth (bit depth): 0 - 8-bit, 1 - 10-bit
       HDR encoding activates when color depth is higher than 8-bit and the display which is being captured is operating in HDR mode */
    int dynamicRange;

    int encodingFramerate;  // Requested display framerate

    // APPEND-ONLY (see warning above). Host-side SBS mode (sbs_mode_e). It is selected during
    // launch/resume and may also be changed by an atomic-presentation v2 transaction.
    // Only is_packed_mode() doubles the encoded width; Game mono retains the ordinary raster.
    int sbs_mode = SBS_OFF;

    // APPEND-ONLY. Immutable snapshot selected for this encode device. Keeping the complete
    // startup configuration here prevents a config reload from mixing parameters mid-frame.
    config::video_t::sbs_t sbs_config {};

    // APPEND-ONLY. Session-local depth status channel:
    // 0 idle/failure, 1 engine loading/building, 2 ready, 3 device-pipeline initialization.
    safe::mail_raw_t::event_t<int> sbs_depth_status_event;

    // APPEND-ONLY. Optional exact client refresh rate in hundredths of a hertz. This is accepted
    // only when it agrees with the requested stream rate, so a device's unrelated panel refresh
    // cannot silently override the stream cadence.
    int framerateX100 = 0;

    // APPEND-ONLY. Encode-session-local completion signal for the per-stream Host SBS GPU
    // pipeline. The background initializer raises it after its future becomes ready so the
    // encoder can reconvert the last captured image even when the desktop is otherwise static.
    std::shared_ptr<safe::event_t<bool>> sbs_depth_pipeline_ready_event;

    // APPEND-ONLY. Session-shared view of the mode the encode loop is actually running. The
    // control stream reads it to tell a client what is in effect when its live request is refused.
    std::shared_ptr<effective_video_mode_publisher_t> effective_mode;

    // APPEND-ONLY. Coalesced render-thread -> control-thread Host SBS telemetry publication.
    safe::mail_raw_t::event_t<sbs_telemetry_snapshot_t> sbs_telemetry_event;

    // APPEND-ONLY. Subscription latch shared by the control and active render threads. Disabled by
    // default, so ordinary Host SBS pays no staging-copy/query/readback cost.
    std::shared_ptr<sbs_telemetry_subscription_t> sbs_telemetry_subscription;

    // APPEND-ONLY. Changes on every active encoder/renderer rebuild so the client can reset stale
    // histories even when the stream geometry and all sampled values happen to be identical.
    std::uint32_t sbs_telemetry_generation = 0;

    // APPEND-ONLY. Session-owned request latch for the explicit Dump 3D control message. Keeping
    // this out of process-global state prevents a request from a 2D/retiring session being
    // consumed by a different AI or Game encoder. Only the active provider owns the latch.
    std::shared_ptr<std::atomic<bool>> sbs_debug_dump_pending;

    // APPEND-ONLY. Session-shared Host SBS mode used by control-side diagnostics while the encode
    // loop owns authoritative application and rollback of atomic-presentation v2 transactions.
    std::shared_ptr<std::atomic<int>> requested_sbs_mode;
    std::shared_ptr<models::host_sbs_telemetry::collector> sbs_telemetry_performance;

    // APPEND-ONLY. Game provider status belongs to this source/encoder owner. The converter
    // reads effective_mode to bind notifications to the actual applied presentation generation.
    safe::mail_raw_t::event_t<game_source_state_t> game_source_status_event;
    bool game_source_transport_supported = false;
    int game_source_width = 0;
    int game_source_height = 0;
    // APPEND-ONLY. Selection is local to this stream and applied at the final GPU conversion.
    stream_gamma_mode_e stream_gamma = stream_gamma_mode_e::windows_default;
    std::shared_ptr<stream_gamma_publisher_t> stream_gamma_state;
    bool stream_gamma_supported = false;
    // APPEND-ONLY. Shared with the control stream, which wakes the encode loop after each request.
    std::shared_ptr<encode_wake_t> encode_wake;
    // APPEND-ONLY. Direct plain completion of this session's serialized presentation request.
    // The endpoint owns neither the session nor its worker thread.
    std::shared_ptr<stream::detail::atomic_presentation_t> atomic_presentation;
  };

  /** Game 3D converts an independent provider's frames as they finish rather than at stream
   *  cadence (encode_run()). */
  inline bool converts_independent_provider(const config_t &config) noexcept {
    return is_game_mode(config.sbs_mode);
  }

  /** NVENC pictures that may be in flight at once. An independent provider's next frame, and desktop
   *  Host SBS's next capture (AI depth and warp, then a 2W x H picture), convert and start encoding
   *  while the previous picture still encodes. Plain desktop encodes one picture at a time, as
   *  before: its picture fits the stream interval, so a second input would add a copy and memory for
   *  nothing. Local AR presents without NVENC. Pacing is unchanged: desktop Host SBS still converts
   *  at capture cadence (converts_independent_provider() is false). */
  inline unsigned nvenc_pipeline_depth(const config_t &config) noexcept {
    return converts_independent_provider(config) || config.sbs_mode == SBS_AI ? 2u : 1u;
  }

  // Preserve standard NTSC rates instead of approximating them as finite decimal fractions.
  struct rational_t {
    int num;
    int den;
  };

  inline rational_t framerate_x100_to_rational(int framerate_x100) {
    if (framerate_x100 % 2997 == 0) {
      return {(framerate_x100 / 2997) * 30000, 1001};
    }

    if (framerate_x100 == 2397 || framerate_x100 == 2398) {
      return {24000, 1001};
    }

    const auto divisor = std::gcd(framerate_x100, 100);
    return {framerate_x100 / divisor, 100 / divisor};
  }

  /** HTTP hdrMode and RTSP dynamicRange must describe the same selected SDR/HDR format. */
  bool hdr_stream_negotiation_is_coherent(bool launch_hdr, int dynamic_range) noexcept;

  struct sbs_output_dimensions_t {
    int width;
    int height;
  };

  /** One finished capture attempt and the display-change evidence that brackets it. */
  struct capture_attempt_t {
    platf::capture_backend_e backend;
    platf::capture_e result;
    std::uint64_t captured_frames;
    std::chrono::steady_clock::duration lifetime;
    /** platf::display_change_epoch() sampled before the capture display was opened. */
    std::uint64_t display_epoch_at_open;
    /** platf::display_change_epoch() sampled after capture returned. */
    std::uint64_t display_epoch_at_end;
    /** platf::time_since_display_change() sampled after capture returned. */
    std::optional<std::chrono::steady_clock::duration> since_display_change = std::nullopt;
  };

  /**
   * Keep DDUP as the fast path, but latch WGC after two consecutive early DDUP failures that no
   * display-mode change explains. A mode change invalidates every duplication by design, so a
   * change observed while an attempt was open explains its restart. Windows may report the change
   * after DDUP has already failed; a change observed before the next attempt ends therefore also
   * explains the earlier failure. One change can invalidate several duplications in a row while
   * the desktop settles, after its only notification, so a change within display_settle_time of
   * an attempt's end explains that attempt too. A stable tenure clears the evidence.
   *
   * WGC carries no content time or cursor, so the latch is not for the whole session: a display
   * change after the latch means the desktop that defeated DDUP is gone, and the next open tries
   * DDUP again. The capture loop asks ddup_retry_due() while WGC stands in, because WGC itself
   * does not restart on every change. A DDUP open that fails on a display DDUP has captured
   * before is the same kind of latch. A display that never opened as DDUP is left alone. This
   * state belongs to one capture session.
   */
  class capture_backend_failover_t {
  public:
    [[nodiscard]] platf::capture_backend_e preferred_backend() const noexcept;
    void reset() noexcept;
    /** @param display_epoch platf::display_change_epoch() sampled before the display was opened. */
    void note_backend_opened(platf::capture_backend_e backend, std::uint64_t display_epoch) noexcept;
    /** @return True while WGC stands in for DDUP and the display has changed since it began to. */
    [[nodiscard]] bool ddup_retry_due(std::uint64_t display_epoch) const noexcept;
    /** @return True when this attempt latched Windows.Graphics.Capture. */
    bool note_capture_result(const capture_attempt_t &attempt) noexcept;

    /** How long after a display change an early DDUP failure is still that change's doing. */
    static constexpr std::chrono::seconds display_settle_time {3};

  private:
    platf::capture_backend_e preferred_backend_ = platf::capture_backend_e::ddup;
    // Set while repeated DDUP failures, not the display's own backend, chose WGC.
    bool latched_by_failures_ = false;
    // Display epoch when that choice was made; a different epoch ends it.
    std::uint64_t latch_epoch_ = 0;
    // DDUP has captured this display, so a WGC open in its place is a failure, not the display's kind.
    bool ddup_opened_ = false;
    // Display epoch at the end of an early DDUP failure that no mode change has explained yet.
    std::optional<std::uint64_t> unexplained_failure_epoch_;
  };

  /**
   * Fit the negotiated per-eye frame to codec caps. Packed width is divisible by four and
   * height is even, so each eye owns whole 4:2:0 chroma cells. Unusable caps return {0, 0}.
   */
  sbs_output_dimensions_t host_sbs_output_dimensions(
    int base_width,
    int base_height,
    int video_format,
    int configured_max_width,
    int runtime_max_width = 0,
    int runtime_max_height = 0
  );

  /**
   * Clamp a requested encode size to what the codec can actually encode, scaling both axes to
   * preserve the aspect ratio. A live 0x3007 mode change is deliberately not capability-checked on the
   * control thread, because a rejected-but-creatable mode is worse than a capped one: a failed
   * non-SBS encoder creation tears the whole session down, while capping cannot fail.
   */
  sbs_output_dimensions_t clamp_encode_dimensions(
    int width,
    int height,
    int video_format,
    int runtime_max_width = 0,
    int runtime_max_height = 0
  );

  /** Return the single model identity authenticated by the Host SBS contract. */
  config::depth_model_info host_sbs_v2_depth_model();
  using img_event_t = std::shared_ptr<safe::event_t<std::shared_ptr<platf::img_t>>>;

  class encoded_frame_buffer_pool_t {
  public:
    std::vector<std::uint8_t> acquire() {
      std::lock_guard lock(mutex_);
      if (buffers_.empty()) {
        return {};
      }

      auto buffer = std::move(buffers_.back());
      buffers_.pop_back();
      return buffer;
    }

    void recycle(std::vector<std::uint8_t> &&buffer) {
      if (buffer.capacity() > ENCODED_FRAME_BUFFER_RETAIN_LIMIT) {
        return;
      }

      buffer.clear();
      std::lock_guard lock(mutex_);
      if (buffers_.size() < ENCODED_FRAME_BUFFER_POOL_LIMIT) {
        buffers_.push_back(std::move(buffer));
      }
    }

  private:
    std::mutex mutex_;
    std::vector<std::vector<std::uint8_t>> buffers_;
  };

  struct encoded_packet_t {
    encoded_packet_t(
      std::vector<uint8_t> &&frame_data,
      int64_t frame_index,
      bool idr,
      std::shared_ptr<encoded_frame_buffer_pool_t> frame_buffer_pool = {}
    ):
        frame_data {std::move(frame_data)},
        index {frame_index},
        idr {idr},
        frame_buffer_pool {std::move(frame_buffer_pool)} {
    }

    ~encoded_packet_t() {
      if (frame_buffer_pool) {
        frame_buffer_pool->recycle(std::move(frame_data));
      }
    }

    bool is_idr() {
      return idr;
    }

    int64_t frame_index() {
      return index;
    }

    uint8_t *data() {
      return frame_data.data();
    }

    size_t data_size() {
      return frame_data.size();
    }

    bool after_ref_frame_invalidation = false;
    // Presentation/cadence time. This is the only timestamp used to derive the monotonic RTP PTS.
    std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
    // Actual desktop/content pixels rendered into this packet. This may predate frame_timestamp
    // for cursor-only capture updates, matched Host SBS output, and repeated encoder input.
    std::optional<std::chrono::steady_clock::time_point> content_timestamp;
    // Current conversion-pass start, independent of old source pixels and encode/RTP cadence.
    // Empty when this packet repeats the retained encoder input without a conversion.
    detail::optional_frame_time_point_t processing_started;
    // Conservative exact encoder-input proof. Every conversion and encoder replacement clears
    // this, including cursor-only updates and conversions that ultimately render cached pixels.
    bool encoder_input_retained = false;
    // Filled only by diagnostic runs; the broadcast worker must preserve the encoder's output
    // classification instead of inferring freshness from packet delivery order or cadence.
    detail::diagnostic_content_e diagnostic_content = detail::diagnostic_content_e::unknown;
    std::shared_ptr<models::host_sbs_telemetry::collector> sbs_telemetry_performance;
    // Timestamp after encoding, used independently from the capture timestamp to bound only
    // host-side encoded-packet backlog.
    std::chrono::steady_clock::time_point encoded_timestamp = std::chrono::steady_clock::now();

    std::vector<uint8_t> frame_data;
    int64_t index;
    bool idr;
    std::shared_ptr<encoded_frame_buffer_pool_t> frame_buffer_pool;
  };

  using packet_t = std::unique_ptr<encoded_packet_t>;
  using packet_queue_t = std::shared_ptr<safe::queue_t<packet_t>>;

  struct hdr_info_raw_t {
    explicit hdr_info_raw_t(bool enabled):
        enabled {enabled},
        metadata {} {};
    explicit hdr_info_raw_t(bool enabled, const SS_HDR_METADATA &metadata):
        enabled {enabled},
        metadata {metadata} {};

    bool enabled;
    SS_HDR_METADATA metadata;
  };

  using hdr_info_t = std::unique_ptr<hdr_info_raw_t>;

  struct nvenc_capabilities_t {
    bool hevc;
    bool hevc_hdr;
    bool av1;
    bool av1_hdr;
  };

  /** Return one coherent snapshot of the probed native-NVENC 4:2:0 capabilities. */
  nvenc_capabilities_t nvenc_capabilities_snapshot() noexcept;
  bool encoder_ready() noexcept;

  void capture(
    safe::mail_t mail,
    config_t config,
    packet_queue_t packets
  );

  /**
   * @brief Check if we can allow probing for the encoders.
   * @return True if there should be no issues with the probing, false if we should prevent it.
   */
  bool allow_encoder_probing();

  /**
   * @brief Probe encoders and select the preferred encoder.
   * This is called once at startup and each time a stream is launched to
   * ensure the best encoder is selected. Encoder availability can change
   * at runtime due to all sorts of things from driver updates to eGPUs.
   *
   * @warning This is only safe to call when there is no client actively streaming.
   */
  int probe_encoders();
}  // namespace video
