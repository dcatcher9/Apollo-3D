/**
 * @file src/stream.h
 * @brief Declarations for the streaming protocols.
 */
#pragma once

// standard includes
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

// lib includes
#include <boost/asio.hpp>

// local includes
#include "audio.h"
#include "crypto.h"
#include "stereo_depth.h"
#include "video.h"

namespace rtsp_stream {
  struct launch_session_t;
}

namespace proc {
  // Opaque declaration so the acknowledgement mapping can be declared here without pulling
  // Boost.Process into every consumer of stream.h. The underlying type must match process.h.
  enum class live_video_mode_result_e : int;
}  // namespace proc

namespace stream {
  constexpr auto VIDEO_STREAM_PORT = 9;
  constexpr auto CONTROL_PORT = 10;
  constexpr auto AUDIO_STREAM_PORT = 11;
  constexpr auto MICROPHONE_STREAM_PORT = 12;

  // The upper bound keeps a maximum-size encrypted IPv4 UDP datagram legal:
  // 65507 bytes - 16 bytes maximum RTP header - 32 bytes encryption prefix.
  constexpr int VIDEO_PACKET_SIZE_MIN = 200;
  constexpr int VIDEO_PACKET_SIZE_MAX = 65459;

  // The sender advertises floor(100 * parity / data) in an 8-bit field. With
  // a one-shard data block, the current planner can safely represent at most
  // two minimum parity shards.
  constexpr int MIN_REQUIRED_FEC_PACKETS_MAX = 2;
  // ANNOUNCE validation normally guarantees a positive encoder bitrate. Keep a modest fallback
  // for defensive callers without forcing valid low-bitrate streams up to a large fixed rate.
  constexpr std::uint64_t VIDEO_PACING_FALLBACK_ENCODED_BPS = 10'000'000;
  constexpr std::uint64_t VIDEO_PACING_MAX_WIRE_BPS = 800'000'000;
  constexpr std::int64_t VIDEO_PACING_QUANTUM_NS = 1'000'000;
  constexpr std::int64_t VIDEO_PACING_MAX_CATCHUP_NS = VIDEO_PACING_QUANTUM_NS;
  constexpr std::int64_t VIDEO_BACKLOG_MIN_MAX_AGE_NS = 50'000'000;
  // ENet has no cross-thread wake primitive. Keep its blocking service interval short so
  // host-originated rumble, HDR, depth, telemetry, and acknowledgement queues are observed
  // promptly without moving ENet or cipher ownership off the control thread.
  constexpr std::chrono::milliseconds CONTROL_OUTGOING_MAX_WAIT {10};
  constexpr std::uint32_t CLIENT_FEATURE_SOURCE_FRAME_ID_V1 = 0x10;

  /** Send-channel identity for a proven retained encoder input, never a content-age heuristic. */
  class source_frame_id_t {
  public:
    [[nodiscard]] constexpr std::uint16_t next_frame(
      const bool negotiated,
      const std::uint32_t frame_index,
      const bool encoder_input_retained,
      const bool idr,
      const bool reference_invalidated
    ) noexcept {
      if (!negotiated) {
        return 0;
      }
      const bool contiguous = last_frame_index_ && frame_index == *last_frame_index_ + 1u;
      if (token_ == 0 || !contiguous || !encoder_input_retained || idr || reference_invalidated) {
        token_ = token_ == std::numeric_limits<std::uint16_t>::max() ? 1 : token_ + 1;
      }
      last_frame_index_ = frame_index;
      return token_;
    }

  private:
    std::optional<std::uint32_t> last_frame_index_;
    std::uint16_t token_ = 0;
  };

  constexpr std::size_t CONTROL_HEADER_V2_SIZE = 2 * sizeof(std::uint16_t);
  constexpr std::size_t CONTROL_GCM_TAG_SIZE = 16;
  constexpr std::size_t CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE = sizeof(std::uint16_t);
  constexpr std::size_t CONTROL_ENCRYPTED_SEQUENCE_SIZE = sizeof(std::uint32_t);
  constexpr std::size_t CONTROL_ENCRYPTED_MIN_LENGTH =
    CONTROL_ENCRYPTED_SEQUENCE_SIZE + CONTROL_GCM_TAG_SIZE + CONTROL_HEADER_V2_SIZE;
  constexpr std::size_t CONTROL_PACKET_SIZE_MAX =
    std::numeric_limits<std::uint16_t>::max() + CONTROL_HEADER_V2_SIZE;

  [[nodiscard]] constexpr bool is_valid_video_packet_size(int packet_size) {
    return packet_size >= VIDEO_PACKET_SIZE_MIN && packet_size <= VIDEO_PACKET_SIZE_MAX;
  }

  [[nodiscard]] constexpr bool is_valid_video_transport_config(int packet_size, int min_required_fec_packets) {
    return is_valid_video_packet_size(packet_size) &&
           min_required_fec_packets >= 0 &&
           min_required_fec_packets <= MIN_REQUIRED_FEC_PACKETS_MAX;
  }

  [[nodiscard]] constexpr std::uint64_t ceil_div_u64(std::uint64_t numerator, std::uint64_t denominator) {
    return denominator == 0 ? 0 : numerator / denominator + (numerator % denominator != 0);
  }

  [[nodiscard]] constexpr std::int64_t video_frame_interval_ns(int framerate_millihz) {
    return framerate_millihz > 0 ? static_cast<std::int64_t>(1'000'000'000'000ULL / framerate_millihz) :
                                   0;
  }

  [[nodiscard]] constexpr std::int64_t video_packet_max_queue_age_ns(int framerate_millihz) {
    const auto frame_interval_ns = video_frame_interval_ns(framerate_millihz);
    return frame_interval_ns > 0 ?
             std::max(VIDEO_BACKLOG_MIN_MAX_AGE_NS, frame_interval_ns * 3) :
             VIDEO_BACKLOG_MIN_MAX_AGE_NS;
  }

  struct video_pacing_plan_t {
    std::uint64_t target_wire_bps;
    std::uint64_t packets_per_second;
    std::size_t packets_per_quantum;
    std::int64_t frame_interval_ns;
    std::int64_t max_frame_span_ns;
  };

  /**
   * Build a bounded pacing plan from the encoded-data rate and this frame's expected wire size.
   *
   * The nominal rate accounts for the actual data/parity shard ratio and per-packet transport
   * overhead. A frame-size-derived lower bound keeps every frame within half of one frame
   * interval, reducing decode readiness latency while retaining bitrate-aware anti-burst pacing.
   * The ceiling is a safety limit for
   * pathological frames, not the ordinary pacing rate.
   */
  [[nodiscard]] constexpr video_pacing_plan_t make_video_pacing_plan(
    int encoded_bitrate_kbps,
    int framerate_millihz,
    std::size_t estimated_data_packets,
    std::size_t estimated_wire_packets,
    std::size_t encoded_payload_packet_bytes,
    std::size_t wire_packet_bytes
  ) {
    const auto safe_data_packets = std::max<std::size_t>(1, estimated_data_packets);
    const auto safe_wire_packets = std::max(safe_data_packets, estimated_wire_packets);
    const auto safe_payload_bytes = std::max<std::size_t>(1, encoded_payload_packet_bytes);
    const auto safe_wire_bytes = std::max<std::size_t>(1, wire_packet_bytes);
    const auto encoded_bps = encoded_bitrate_kbps > 0 ?
                               static_cast<std::uint64_t>(encoded_bitrate_kbps) * 1000 :
                               VIDEO_PACING_FALLBACK_ENCODED_BPS;
    const auto nominal_fec_bps = std::min(
      VIDEO_PACING_MAX_WIRE_BPS,
      ceil_div_u64(
        encoded_bps * static_cast<std::uint64_t>(safe_wire_packets),
        static_cast<std::uint64_t>(safe_data_packets)
      )
    );
    const auto nominal_wire_bps = std::min(
      VIDEO_PACING_MAX_WIRE_BPS,
      ceil_div_u64(
        nominal_fec_bps * safe_wire_bytes,
        safe_payload_bytes
      )
    );

    auto frame_interval_ns = video_frame_interval_ns(framerate_millihz);
    if (frame_interval_ns <= 0) {
      frame_interval_ns = video_frame_interval_ns(60'000);
    }
    const auto max_frame_span_ns = std::max<std::int64_t>(1, frame_interval_ns / 2);
    const auto estimated_wire_bits =
      static_cast<std::uint64_t>(safe_wire_packets) *
      safe_wire_bytes * 8;
    const auto cadence_wire_bps = ceil_div_u64(
      estimated_wire_bits * 1'000'000'000ULL,
      static_cast<std::uint64_t>(max_frame_span_ns)
    );
    const auto target_wire_bps = std::min(
      VIDEO_PACING_MAX_WIRE_BPS,
      std::max(nominal_wire_bps, cadence_wire_bps)
    );
    const auto packets_per_second = std::max<std::uint64_t>(
      1,
      ceil_div_u64(target_wire_bps, safe_wire_bytes * 8)
    );
    const auto packets_per_quantum = static_cast<std::size_t>(
      std::max<std::uint64_t>(
        1,
        ceil_div_u64(
          packets_per_second * static_cast<std::uint64_t>(VIDEO_PACING_QUANTUM_NS),
          1'000'000'000ULL
        )
      )
    );

    return {
      target_wire_bps,
      packets_per_second,
      packets_per_quantum,
      frame_interval_ns,
      max_frame_span_ns,
    };
  }

  /**
   * Move a late pacing schedule forward while retaining at most one quantum of catch-up credit.
   * This avoids turning a delayed timer callback into an unbounded run of immediate send batches.
   */
  [[nodiscard]] constexpr std::int64_t video_pacing_rebase_ns(
    std::int64_t scheduled_ns,
    std::int64_t now_ns,
    std::int64_t max_catchup_ns = VIDEO_PACING_MAX_CATCHUP_NS
  ) {
    if (now_ns <= scheduled_ns) {
      return 0;
    }

    const auto overdue_ns = now_ns - scheduled_ns;
    return std::max<std::int64_t>(0, overdue_ns - std::max<std::int64_t>(0, max_catchup_ns));
  }

  [[nodiscard]] constexpr std::chrono::nanoseconds video_pacing_offset(
    std::size_t packets_sent,
    std::uint64_t packets_per_second
  ) {
    return std::chrono::nanoseconds {
      static_cast<std::int64_t>(
        ceil_div_u64(
          static_cast<std::uint64_t>(packets_sent) * 1'000'000'000ULL,
          std::max<std::uint64_t>(1, packets_per_second)
        )
      )
    };
  }

  [[nodiscard]] constexpr bool is_valid_control_packet_size(std::size_t packet_size) {
    return packet_size >= sizeof(std::uint16_t) && packet_size <= CONTROL_PACKET_SIZE_MAX;
  }

  // The ENet payload excludes the two-byte packet type, but still contains the
  // encrypted length field followed by exactly `encrypted_length` bytes.
  [[nodiscard]] constexpr bool is_valid_encrypted_control_payload(
    std::size_t payload_size,
    std::uint16_t encrypted_length
  ) {
    return encrypted_length >= CONTROL_ENCRYPTED_MIN_LENGTH &&
           payload_size >= CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE &&
           encrypted_length == payload_size - CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE;
  }

  [[nodiscard]] constexpr bool is_valid_decrypted_control_payload(
    std::size_t plaintext_size,
    std::uint16_t declared_payload_size
  ) {
    return plaintext_size >= CONTROL_HEADER_V2_SIZE &&
           declared_payload_size == plaintext_size - CONTROL_HEADER_V2_SIZE;
  }

  // Sunshine's encrypted Gen-7 protocol uses 0x5502 in both directions for unrelated messages:
  // controller RGB feedback is host->client, while this fixed-size per-frame FEC report is
  // client->host. Keeping the inbound body's size explicit prevents it from falling through as an
  // "unknown control message" and prevents a malformed RGB-sized body from being accepted as FEC.
  constexpr std::size_t FRAME_FEC_STATUS_PAYLOAD_SIZE = 21;

  [[nodiscard]] constexpr bool is_valid_frame_fec_status_payload_size(
    std::size_t payload_size
  ) {
    return payload_size == FRAME_FEC_STATUS_PAYLOAD_SIZE;
  }

  // Bounds for a live 0x3007 stream geometry/rate change. Dimensions must be even because the
  // whole encode path is 4:2:0 subsampled, and the frame rate travels in hundredths of a hertz so
  // fractional rates (23.976, 29.97) survive the wire.
  //
  // The encoder's own maximum width is deliberately NOT part of this check: the encode loop owns
  // the codec capability snapshot and clamps an oversized request the same way it already caps an
  // SBS packed width. Clamping there always succeeds, whereas rejecting a creatable mode here
  // would deny a mode the host could actually deliver.
  constexpr int LIVE_VIDEO_MODE_DIMENSION_MIN = 2;
  constexpr int LIVE_VIDEO_MODE_DIMENSION_MAX = 16384;
  constexpr int LIVE_VIDEO_MODE_FRAMERATE_X100_MIN = 100;
  // Atomic presentation v2 carries cadence in a u32 but retains a defensive 1000 Hz ceiling.
  constexpr int LIVE_VIDEO_MODE_FRAMERATE_X100_MAX = 100'000;

  [[nodiscard]] constexpr bool is_valid_live_video_mode_dimension(int dimension) {
    return dimension >= LIVE_VIDEO_MODE_DIMENSION_MIN &&
           dimension <= LIVE_VIDEO_MODE_DIMENSION_MAX &&
           (dimension & 1) == 0;
  }

  [[nodiscard]] constexpr bool is_valid_live_video_mode_framerate_x100(std::int64_t framerate_x100) {
    return framerate_x100 >= LIVE_VIDEO_MODE_FRAMERATE_X100_MIN &&
           framerate_x100 <= LIVE_VIDEO_MODE_FRAMERATE_X100_MAX;
  }

  // 0x3007 accepts only the atomic v2 body. The desired Host-SBS state is part of the same
  // immutable presentation transaction as source geometry, cadence, and bitrate.
  constexpr std::uint8_t ATOMIC_PRESENTATION_VERSION = 2;
  constexpr std::size_t ATOMIC_PRESENTATION_V2_REQUEST_PAYLOAD_SIZE = 20;
  constexpr std::uint16_t ATOMIC_PRESENTATION_V2_REQUEST_FLAGS_KNOWN = 0;
  constexpr std::uint8_t CLIENT_FEATURE_ATOMIC_PRESENTATION_V2 = 0x08;
  constexpr std::uint8_t CLIENT_FEATURE_GAME_PROVIDER_V1 = 0x80;
  constexpr std::uint8_t GAME_SOURCE_STATUS_VERSION = 1;
  constexpr std::size_t GAME_SOURCE_STATUS_PAYLOAD_SIZE = 20;

  // Encrypted stream gamma v1: client request 0x300C and reliable host ACK 0x300D.
  constexpr std::uint8_t STREAM_GAMMA_VERSION = 1;
  constexpr std::size_t STREAM_GAMMA_REQUEST_PAYLOAD_SIZE = 8;
  constexpr std::size_t STREAM_GAMMA_ACK_PAYLOAD_SIZE = 16;
  constexpr std::uint32_t STREAM_GAMMA_QUEUE_LIMIT = video::stream_gamma_queue_limit;

  // Encrypted 3D depth of the client's screen: client request 0x300E. The client keeps the depths of
  // Host AI 3D and Game 3D and sends each when a stream starts and at every change.
  constexpr std::uint8_t HOST_SBS_DEPTH_VERSION = 4;
  constexpr std::size_t HOST_SBS_DEPTH_PAYLOAD_SIZE = 6;
  /** The session description announces the request above under this number. Released clients take no
   * other one, so it stays and what they do not know is announced beside it. */
  constexpr int HOST_SBS_DEPTH_LAYOUT_VERSION = 1;
  /** Announced beside it: how far both depths go together, in the request's own unit. A client ends
   * there, because a request beyond it is dropped without an answer, and at 80 without this number. */
  constexpr int HOST_SBS_DEPTH_TOTAL_MAX = static_cast<int>(stereo_depth::total_maximum * 10.0 + 0.5);
  /** Announced as well: there are clients that offer Focus only when they see it. The 0x300E
   * requests they send have an earlier version and are ignored. */
  constexpr int HOST_SBS_STRENGTH_VERSION = 1;

  enum class host_sbs_depth_decode_e {
    ok,
    ignored,  ///< An earlier version. It sets other values than this host has.
    invalid,
  };

  struct host_sbs_depth_request_t {
    stereo_depth::mode_e mode;
    stereo_depth::setting_t depth;
  };

  /** Read a 0x300E body: the version, the mode whose depth it is and two little-endian u16, which are
   * the depth in front of the screen and behind it in tenths of a percent. Only ok changes `request`. */
  [[nodiscard]] host_sbs_depth_decode_e decode_host_sbs_depth_payload(std::string_view payload, host_sbs_depth_request_t &request) noexcept;

  /** Reliable encrypted 0x300F, version 1, mode (0 off, 1 background blur), two reserved zeros. */
  [[nodiscard]] inline std::optional<std::uint8_t> decode_focus_payload(std::string_view body) noexcept {
    if (body.size() != 4 || body[0] != 1 || std::uint8_t(body[1]) > 1 || body[2] || body[3]) {
      return std::nullopt;
    }
    return std::uint8_t(body[1]);
  }

  // Focus v2 reserves mode 2 for a status subscription without changing the request.
  struct focus_request_t {
    std::uint8_t mode;
    std::uint16_t sequence;
  };
  inline std::optional<focus_request_t> decode_focus_v2(std::string_view body) noexcept {
    if (body.size() != 4 || body[0] != 2 || std::uint8_t(body[1]) > 2) return std::nullopt;
    const auto sequence = std::uint16_t(std::uint8_t(body[2]) | (std::uint8_t(body[3]) << 8));
    if (!sequence) return std::nullopt;
    return focus_request_t {std::uint8_t(body[1]), sequence};
  }

  enum class stream_gamma_request_decode_e {
    ok,
    invalid,
    unsupported_version,
  };

  [[nodiscard]] stream_gamma_request_decode_e decode_stream_gamma_request_payload(
    std::string_view payload,
    video::stream_gamma_request_t &request
  ) noexcept;

  [[nodiscard]] bool encode_stream_gamma_ack_payload(
    const video::stream_gamma_ack_t &ack,
    std::uint8_t (&out)[STREAM_GAMMA_ACK_PAYLOAD_SIZE]
  ) noexcept;

  [[nodiscard]] constexpr bool is_valid_live_video_sbs_mode(int mode, bool game_provider_negotiated) noexcept {
    return mode == video::SBS_OFF || mode == video::SBS_AI ||
           (game_provider_negotiated && video::is_game_mode(mode));
  }

  /** Only a coherent provider observation for the current Game presentation may reach a client. */
  [[nodiscard]] bool game_source_status_matches_mode(
    const video::game_source_state_t &state,
    const video::effective_video_mode_t &mode
  ) noexcept;

  [[nodiscard]] bool encode_game_source_status_payload(
    const video::game_source_state_t &state,
    std::uint8_t (&out)[GAME_SOURCE_STATUS_PAYLOAD_SIZE]
  ) noexcept;

  enum class live_video_mode_request_decode_e {
    v2,
    invalid,
    unsupported_version,
  };

  struct live_video_mode_wire_request_t {
    std::uint8_t protocol_version = 0;
    std::uint8_t desired_sbs_mode = video::SBS_OFF;
    std::uint16_t flags = 0;
    std::uint32_t request_id = 0;
    std::uint16_t source_width = 0;
    std::uint16_t source_height = 0;
    std::uint32_t framerate_x100 = 0;
    std::uint32_t bitrate_kbps = 0;
  };

  /** Decode only the exact 20-byte v2 body; semantic validation follows. */
  [[nodiscard]] live_video_mode_request_decode_e decode_live_video_mode_request_payload(
    std::string_view payload,
    live_video_mode_wire_request_t &request
  ) noexcept;

  namespace detail {
    /** A restore retry belongs only to the disconnected process and its current grace timer. */
    struct primary_display_restore_retry_t {
      enum class action_e {
        stop,
        wait,
        restore,
      };

      std::uint64_t generation;
      std::uint64_t host_session_id;

      [[nodiscard]] action_e next_action(
        std::uint64_t current_generation,
        std::uint64_t current_host_session_id,
        std::optional<std::uint64_t> retained_host_session_id,
        bool remote_session_active,
        bool launch_pending,
        bool grace_timer_active
      ) const noexcept {
        if (generation != current_generation || host_session_id == 0 || host_session_id != current_host_session_id || retained_host_session_id != host_session_id || remote_session_active || !grace_timer_active) {
          return action_e::stop;
        }
        // A failed worker start can retain the RTSP claim until its rollback returns.
        // Keep retry ownership until that claim clears without changing its display.
        return launch_pending ? action_e::wait : action_e::restore;
      }
    };

  }  // namespace detail

  /**
   * Host->client outcome of a live 0x3007 video-mode request, carried by the 0x3008
   * acknowledgement. Exactly one acknowledgement is produced per accepted control message, so a
   * client never has to distinguish "host refused" from "host is slow" by timing out.
   *
   * WIRE-VISIBLE VALUES. These travel on the control stream and must match the
   * LIVE_VIDEO_MODE_ACK_* constants in the client's moonlight-common-c Limelight.h. Treat the
   * numbering as append-only; never renumber or reuse a value.
   */
  enum class live_video_mode_ack_e : std::uint8_t {
    applied = 0,  ///< The requested mode is live on the stream.
    rejected_invalid = 1,  ///< Failed validation. The client must not retry the same request.
    rejected_needs_reconnect = 2,  ///< Reconnect is authoritative; live state may be unproven.
    failed = 3,  ///< Transient failure; the change was rolled back and the client may retry.
  };

  /** Map a virtual-display transition outcome onto its wire acknowledgement status. */
  [[nodiscard]] live_video_mode_ack_e live_video_mode_ack_status(proc::live_video_mode_result_e result);

  constexpr std::size_t ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE = 28;

  // A client cannot have many requests outstanding, and the control thread drains this every
  // iteration. The bound only exists so a pathological client cannot grow the queue without limit.
  constexpr std::uint32_t LIVE_VIDEO_MODE_ACK_QUEUE_LIMIT = 8;

  /**
   * One acknowledgement, queued by whichever component decided the outcome and sent by the control
   * thread under the delivery rule of proof_deferred_acks_t.
   *
   * `request_id` is the client's opaque correlation token, echoed verbatim. The applied fields
   * always come from the last encoder-proven mode, never the unproven request:
   *  - on `applied`, that is the running encode session after every host-side transformation, so a
   *    width capped to the codec ceiling reports the capped value and its aspect-scaled height.
   *    Source geometry and exact encoded geometry are reported separately, and
   *    `applied_bitrate_kbps` is the derived encoder budget rather than the requested wire budget.
   *  - on `rejected_invalid` or `failed`, that proven mode remains in effect and can resynchronize
   *    the client instead of handing its own rejected request back;
   *  - on `rejected_needs_reconnect`, the same fields are only the last proven recovery target.
   *    A failed desktop rollback can make the live source unknowable, so the client must reconnect
   *    and must not adopt those fields as a statement of current presentation state.
   */
  struct live_video_mode_ack_t {
    std::int64_t request_id;
    live_video_mode_ack_e status;
    int applied_framerate_x100;
    std::int64_t applied_bitrate_kbps;
    int applied_sbs_mode = video::SBS_OFF;
    int applied_source_width = 0;
    int applied_source_height = 0;
    int applied_encoded_width = 0;
    int applied_encoded_height = 0;
    std::uint32_t applied_generation = 0;
  };

  /** Build an atomic v2 ACK from one coherent encoder-published state snapshot. */
  [[nodiscard]] live_video_mode_ack_t make_live_video_mode_ack(
    std::uint32_t request_id,
    live_video_mode_ack_e status,
    const video::effective_video_mode_t &mode
  ) noexcept;

  /**
   * Serialize an acknowledgement body in wire order. No control header is written.
   *
   * @return `false` when a field does not fit its wire width, in which case @p out is untouched.
   * Every reachable acknowledgement carries an id decoded from the request and a mode the encoder
   * actually ran, so a rejection here means the caller invented a value.
   */
  /** Serialize the exact 28-byte atomic-presentation v2 applied-state body. */
  [[nodiscard]] bool encode_atomic_presentation_ack_payload(
    const live_video_mode_ack_t &ack,
    std::uint8_t (&out)[ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE]
  );

  /**
   * What one message type that is answered only with encoder proof needs from the shared delivery
   * rule in proof_deferred_acks_t: where an acknowledgement carries its proof, how a waiting one
   * takes on a later proof, its session bounds and its log lines. Both live video-mode (0x3008)
   * and stream gamma (0x300D) acknowledgements report a generation that only the encoder assigns,
   * zero meaning "nothing proven yet".
   */
  struct live_video_mode_ack_kind_t {
    using ack_t = live_video_mode_ack_t;
    using proof_t = video::effective_video_mode_t;

    static constexpr std::size_t pre_proof_limit = LIVE_VIDEO_MODE_ACK_QUEUE_LIMIT;
    // Not counted: the presentation worker holds one active and one pending request and answers a
    // superseded one at once, so live requests never queue up behind encoder proof.
    static constexpr std::uint32_t owed_request_limit = 0;

    static constexpr std::string_view applied_without_proof_log =
      "An APPLIED atomic-presentation ACK reached the control thread without a proven generation; closing the session";
    static constexpr std::string_view pre_proof_overflow_log =
      "Atomic-presentation pre-proof ACK queue exceeded its session bound; closing the session";
    static constexpr std::string_view unencodable_log =
      "Refusing to send an atomic-presentation acknowledgement that does not fit the v2 wire format";

    [[nodiscard]] static std::uint32_t generation(const ack_t &ack) noexcept {
      return ack.applied_generation;
    }

    [[nodiscard]] static bool applied(const ack_t &ack) noexcept {
      return ack.status == live_video_mode_ack_e::applied;
    }

    [[nodiscard]] static std::uint32_t proof_generation(const proof_t &proof) noexcept {
      return proof.generation;
    }

    /** Keep the correlation and outcome; report every applied field from @p proof. */
    [[nodiscard]] static ack_t with_proof(const ack_t &ack, const proof_t &proof) noexcept {
      return make_live_video_mode_ack(static_cast<std::uint32_t>(ack.request_id), ack.status, proof);
    }
  };

  struct stream_gamma_ack_kind_t {
    using ack_t = video::stream_gamma_ack_t;
    using proof_t = video::stream_gamma_snapshot_t;

    static constexpr std::size_t pre_proof_limit = STREAM_GAMMA_QUEUE_LIMIT;
    // Counted: the encoder takes one request at a time and holds it until a converted and encoded
    // frame proves it, which a static desktop may not produce for a long time. Every later request
    // waits in a mail queue that discards everything it holds on overflow, so the 0x300C handler
    // admits only this many unanswered requests and closes the session on the next one.
    static constexpr std::uint32_t owed_request_limit = STREAM_GAMMA_QUEUE_LIMIT;

    static constexpr std::string_view applied_without_proof_log =
      "An applied stream gamma acknowledgement has no encoder proof";
    static constexpr std::string_view pre_proof_overflow_log =
      "Stream gamma acknowledgements waiting for encoder proof exceeded their session bound; closing the session";
    static constexpr std::string_view unencodable_log = "Refusing unproven stream gamma acknowledgement";

    [[nodiscard]] static std::uint32_t generation(const ack_t &ack) noexcept {
      return ack.applied.generation;
    }

    [[nodiscard]] static bool applied(const ack_t &ack) noexcept {
      return ack.status == video::stream_gamma_status_e::applied;
    }

    [[nodiscard]] static std::uint32_t proof_generation(const proof_t &proof) noexcept {
      return proof.generation;
    }

    /** Keep the correlation, outcome and requested mode; report the applied state from @p proof. */
    [[nodiscard]] static ack_t with_proof(const ack_t &ack, const proof_t &proof) noexcept {
      auto proven = ack;
      proven.applied = proof;
      return proven;
    }

    /** Request ID zero announces encoder state; it answers no request. */
    [[nodiscard]] static bool answers_request(const ack_t &ack) noexcept {
      return ack.request_id != 0;
    }
  };

  enum class proof_deferred_ack_delivery_e {
    send,
    defer_until_initial_proof,
    fail_closed,
  };

  /** Generation zero is deferrable only for a refusal, never for an applied acknowledgement. */
  template<class Kind>
  [[nodiscard]] proof_deferred_ack_delivery_e classify_proof_deferred_ack(
    const typename Kind::ack_t &ack
  ) noexcept {
    if (Kind::generation(ack) != 0) {
      return proof_deferred_ack_delivery_e::send;
    }
    return Kind::applied(ack) ?
             proof_deferred_ack_delivery_e::fail_closed :
             proof_deferred_ack_delivery_e::defer_until_initial_proof;
  }

  /**
   * One session's delivery of acknowledgements that are owed exactly once and may only report
   * encoder-proven state: live video mode (0x3008) and stream gamma (0x300D) share this rule.
   *
   * The control thread drains a type's queue every iteration:
   *  - an acknowledgement that carries proof is sent as it is, in queue order;
   *  - a refusal decided before the encoder's first proof waits, at most `Kind::pre_proof_limit`
   *    of them, until a proof exists. They are then answered once, in arrival order, with that
   *    type's current proof in place of the missing one. This happens after the queue drain, so a
   *    waiting refusal never reports an older generation than an acknowledgement sent before it;
   *  - an applied acknowledgement without proof, a waiting refusal past the bound, or an
   *    acknowledgement that does not fit its wire format closes the session. Nothing more of that
   *    type is sent: the disconnect ends every outstanding request at once, and reconnect is
   *    authoritative.
   * A type whose requests can wait for proof without being coalesced also counts its unanswered
   * requests (`Kind::owed_request_limit`, zero for an uncounted type). Teardown answers nothing.
   */
  template<class Kind>
  class proof_deferred_acks_t {
  public:
    using ack_t = typename Kind::ack_t;
    using proof_t = typename Kind::proof_t;

    /**
     * Admit one client request that this type will answer.
     * @return `false`, admitting nothing, when the session's unanswered-request bound is reached.
     */
    [[nodiscard]] bool admit_request() noexcept {
      static_assert(Kind::owed_request_limit != 0, "this acknowledgement type does not count requests");
      if (owed_requests_ >= Kind::owed_request_limit) {
        return false;
      }
      ++owed_requests_;
      return true;
    }

    /**
     * Deliver this type's queued acknowledgements under the rule above.
     *
     * @param next Returns the next queued acknowledgement, or an empty optional when none is left.
     * @param current_proof Returns the type's current proven state (generation zero before proof).
     *                      A caller that cannot deliver now, with no client connected, returns
     *                      generation zero too, so the waiting refusals keep waiting.
     * @param send Puts one acknowledgement on the wire. Returns `false` only when it does not fit
     *             the wire format; a lost transport is the connection's business.
     * @param close Logs the given reason and closes the session.
     * @return `false` when this drain closed the session.
     */
    template<class Next, class CurrentProof, class Send, class Close>
    bool drain(Next &&next, CurrentProof &&current_proof, Send &&send, Close &&close) {
      while (auto ack = next()) {
        switch (classify_proof_deferred_ack<Kind>(*ack)) {
          case proof_deferred_ack_delivery_e::send:
            if (!answer(*ack, send, close)) {
              return false;
            }
            break;
          case proof_deferred_ack_delivery_e::defer_until_initial_proof:
            if (waiting_.size() >= Kind::pre_proof_limit) {
              close(Kind::pre_proof_overflow_log);
              return false;
            }
            waiting_.push_back(*ack);
            break;
          case proof_deferred_ack_delivery_e::fail_closed:
            close(Kind::applied_without_proof_log);
            return false;
        }
      }
      if (waiting_.empty()) {
        return true;
      }
      const proof_t proof = current_proof();
      if (Kind::proof_generation(proof) == 0) {
        return true;
      }
      auto waiting = std::move(waiting_);
      waiting_.clear();
      for (const auto &deferred : waiting) {
        if (!answer(Kind::with_proof(deferred, proof), send, close)) {
          return false;
        }
      }
      return true;
    }

    /** Number of refusals still waiting for the encoder's first proof. */
    [[nodiscard]] std::size_t waiting() const noexcept {
      return waiting_.size();
    }

    /** Teardown: forget waiting refusals and admitted requests without answering them. */
    void clear() noexcept {
      waiting_.clear();
      owed_requests_ = 0;
    }

  private:
    template<class Send, class Close>
    bool answer(const ack_t &ack, Send &send, Close &close) {
      const bool fits = send(ack);
      if constexpr (Kind::owed_request_limit != 0) {
        if (Kind::answers_request(ack) && owed_requests_ > 0) {
          --owed_requests_;
        }
      }
      if (!fits) {
        close(Kind::unencodable_log);
        return false;
      }
      return true;
    }

    std::vector<ack_t> waiting_;
    std::uint32_t owed_requests_ = 0;
  };

  // Artemis host-SBS telemetry control extension:
  //   0x3009 client -> host subscription (8-byte body)
  //   0x300A host -> client state        (240-byte body)
  //
  // All values below are wire-visible. Keep their numbering and sizes append-only and in sync
  // with moonlight-common-c's Limelight.h.
  constexpr std::uint8_t SBS_TELEMETRY_VERSION = 2;
  constexpr std::size_t SBS_TELEMETRY_SUBSCRIPTION_PAYLOAD_SIZE = 8;
  constexpr std::size_t SBS_TELEMETRY_STATE_PAYLOAD_SIZE = 240;
  constexpr std::uint16_t SBS_TELEMETRY_INTERVAL_MIN_MS = 100;
  constexpr std::uint16_t SBS_TELEMETRY_INTERVAL_MAX_MS = 2000;
  constexpr std::uint16_t SBS_TELEMETRY_INTERVAL_BACKGROUND_MS = 500;
  constexpr std::uint16_t SBS_TELEMETRY_INTERVAL_FOCUSED_MS = 100;
  constexpr std::uint8_t SBS_TELEMETRY_SUBSCRIBE_ENABLED = 1u << 0;
  constexpr std::uint8_t SBS_TELEMETRY_SUBSCRIBE_FOCUSED = 1u << 1;
  constexpr std::uint32_t CLIENT_FEATURE_SBS_TELEMETRY = 0x04;

  enum class sbs_telemetry_status_e : std::uint8_t {
    ok = 0,
    unavailable = 1,
    unsupported_version = 2,
    failed = 3,
  };

  enum class sbs_telemetry_subscription_decode_e {
    ok,
    unsupported_version,
    invalid,
  };

  struct sbs_telemetry_subscription_request_t {
    std::uint8_t flags = 0;
    std::uint16_t request_id = 0;
    std::uint16_t interval_ms = 0;

    [[nodiscard]] bool enabled() const noexcept {
      return (flags & SBS_TELEMETRY_SUBSCRIBE_ENABLED) != 0;
    }

    [[nodiscard]] bool focused() const noexcept {
      return (flags & SBS_TELEMETRY_SUBSCRIBE_FOCUSED) != 0;
    }
  };

  /**
   * Decode an exact subscription body. An exact-size unsupported-version body still exposes its
   * request id so the caller can return status 2; other malformed inputs return `invalid`.
   */
  [[nodiscard]] sbs_telemetry_subscription_decode_e decode_sbs_telemetry_subscription_payload(
    std::string_view payload,
    sbs_telemetry_subscription_request_t &request
  );

  /** Resolve interval 0 to the focused/background default and clamp every enabled cadence. */
  [[nodiscard]] std::uint16_t effective_sbs_telemetry_interval_ms(
    const sbs_telemetry_subscription_request_t &request
  ) noexcept;

  /** Explicitly bridge the private renderer state enum to the fixed public wire enum. */
  [[nodiscard]] sbs_telemetry_status_e sbs_telemetry_wire_status(
    video::sbs_telemetry_sample_status_e status
  ) noexcept;

  /**
   * Truthful pre-render fallback. Until the renderer publishes an authoritative snapshot, no
   * generation or configuration field is valid.
   */
  [[nodiscard]] video::sbs_telemetry_snapshot_t unavailable_sbs_telemetry_snapshot() noexcept;

  /** Manual Dump 3D requires Host AI or Game provider ownership, independently of diagnostics. */
  [[nodiscard]] bool sbs_debug_dump_request_allowed(
    int requested_sbs_mode,
    bool has_session_request_latch
  ) noexcept;

  struct sbs_telemetry_state_t {
    sbs_telemetry_status_e status = sbs_telemetry_status_e::unavailable;
    std::uint16_t request_id = 0;
    video::sbs_telemetry_snapshot_t snapshot;
  };

  /** Serialize the exact 240-byte little-endian state body; rejects non-finite float fields. */
  [[nodiscard]] bool encode_sbs_telemetry_state_payload(
    const sbs_telemetry_state_t &state,
    std::uint8_t (&out)[SBS_TELEMETRY_STATE_PAYLOAD_SIZE]
  );

  struct session_t;

  struct config_t {
    audio::config_t audio;
    video::config_t monitor;

    int packetsize;
    int minRequiredFecPackets;
    int audioQosType;
    int videoQosType;
    bool client_supports_sbs_telemetry = false;
    bool client_supports_atomic_presentation_v2 = false;
    bool client_supports_game_provider_v1 = false;
    bool client_supports_source_frame_id_v1 = false;
    bool client_supports_authored_pcm = false;
  };

  namespace session {
    class platform_launch_guard_t {
    public:
      platform_launch_guard_t(platform_launch_guard_t &&) noexcept;
      platform_launch_guard_t &operator=(platform_launch_guard_t &&) noexcept;
      ~platform_launch_guard_t();

      platform_launch_guard_t(const platform_launch_guard_t &) = delete;
      platform_launch_guard_t &operator=(const platform_launch_guard_t &) = delete;

      /** Whether no streaming session was active when this guarded launch began. */
      [[nodiscard]] bool idle() const;

      /** Publish a validated RTSP launch and renew the retained platform deadline. */
      void commit();

      /** Roll back primary-display promotion, retrying within the existing grace deadline. */
      bool restore_primary_display();

      /** End an idle retained session before an authorized fresh launch; never replace active/pending work. */
      bool prepare_new_session();

    private:
      struct impl_t;
      explicit platform_launch_guard_t(std::unique_ptr<impl_t> impl);

      std::unique_ptr<impl_t> _impl;

      friend platform_launch_guard_t guard_platform_launch();
    };

    /**
     * Serialize validated launch preparation with sole-session startup and grace expiry.
     * Reaps an exited app only while idle. Otherwise an uncommitted guard preserves its grace.
     */
    platform_launch_guard_t guard_platform_launch();

    enum class local_session_admission_e {
      ready,
      remote_busy,
      retry,
    };

    /** Only a fresh wear/USB request may replace remote grace; polling never steals it. */
    local_session_admission_e prepare_local_ar_session(bool replace_retained = false);

    enum class state_e : int {
      STOPPED,  ///< The session is stopped
      STOPPING,  ///< The session is stopping
      RUNNING,  ///< The session is running
    };

    enum class client_policy_result_e {
      ignored,
      updated,
      disconnect,
    };

    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session);
    std::string uuid(const session_t &session);
    int depth_phase(const session_t &session);
    bool uuid_match(const session_t &session, const std::string_view &uuid);
    std::string client_name(const session_t &session);
    crypto::PERM permissions(const session_t &session);
    client_policy_result_e update_client_policy(
      session_t &session,
      std::uint64_t generation,
      std::string_view name,
      crypto::PERM new_permissions,
      bool revoked
    );
    int start(session_t &session);
    void stop(session_t &session);
    void graceful_stop(session_t &session);
    bool stop_if_client_policy_current(session_t &session, std::uint64_t generation, bool graceful);
    void join(session_t &session);

    /**
     * Stop any process-wide streaming state retained for fast session resume.
     * Called during host shutdown before the global task pool is stopped.
     */
    void flush_platform_state();

    state_e state(session_t &session);

    /** Take a depth of the client's screen from a 0x300E body. The stream's 3D follows it at once. */
    void receive_host_sbs_depth(session_t &session, std::string_view payload);
#ifdef SUNSHINE_TESTS
    video::config_t &monitor_config_for_test(session_t &session);
    /** Observe lock availability from another thread without mutating platform lifecycle state. */
    bool platform_lifecycle_lock_available_for_test();
    void set_state_for_test(session_t &session, state_e state);
    bool claim_active_slot_for_test();
    void release_active_slot_for_test();
    void retain_or_stop_session_for_test(bool platform_warm);
    std::uint64_t platform_lifecycle_generation_for_test();
    std::optional<std::chrono::steady_clock::time_point> platform_stop_deadline_for_test();
    void check_platform_stop_for_test(std::optional<std::uint64_t> dispatched_generation = std::nullopt);
    bool worker_start_rollback_for_test(std::size_t fail_before_worker = 1);

    struct control_registration_test_result_t {
      bool workers_prepared = false;
      bool expired_before_publication = false;
      std::chrono::steady_clock::duration remaining_ping_budget {};
      int clock_samples = 0;
      int ready_workers = 0;
    };

    control_registration_test_result_t control_registration_after_preparation_for_test(
      std::chrono::milliseconds preparation,
      std::chrono::milliseconds ping_timeout
    );
#endif
  }  // namespace session
}  // namespace stream
