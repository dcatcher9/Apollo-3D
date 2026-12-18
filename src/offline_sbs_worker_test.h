/**
 * @file src/offline_sbs_worker_test.h
 * @brief Test-only access to the offline worker's probe parsing and encode planning.
 */
#pragma once

#ifdef SUNSHINE_TESTS
  #include "offline_sbs_worker.h"

namespace offline_sbs {
  /**
   * Parse an already-materialized FFprobe stream/frame document (tests only).
   *
   * This is intentionally strict.  Rotation, transformed dimensions, dynamic HDR,
   * Dolby Vision, ambiguous high-bit-depth SDR, and missing/inconsistent HDR metadata are
   * rejected before either decoder or TensorRT starts. Production probing applies the same
   * builder incrementally so its full per-frame JSON never becomes a resident DOM.
   */
  media_contract_t parse_ffprobe_contract(
    const nlohmann::json &value,
    bool require_source_packet_durations = true
  );

  /**
   * Verify that a decoded/encoded presentation timeline covers the source without drift
   * (tests only). `actual` may use a different time base. Every absolute PTS, duration, and
   * the total presentation duration must remain within one `actual` time-base tick.
   */
  void validate_timeline_equivalence(
    const media_contract_t &source,
    const media_contract_t &actual
  );

  std::pair<std::string, std::vector<std::string>> whole_clip_encode_plan_for_test(
    const worker_spec_t &spec,
    const media_contract_t &media,
    std::uint32_t width,
    std::uint32_t height
  );

  bool native_stdout_pipe_error_is_eof_for_test(
    std::uint32_t error
  ) noexcept;
  std::uint64_t retained_timing_frame_limit_for_test();
  bool can_retain_timing_frame_for_test(std::uint64_t retained_frames);
  std::uintmax_t stream_inventory_probe_byte_limit_for_test();
  std::uintmax_t packet_probe_byte_limit_for_test();
  std::uint64_t auxiliary_packet_limit_for_test();
  std::uint64_t retained_packet_payload_limit_for_test();
  std::size_t child_process_log_byte_limit_for_test();
  std::string bound_child_process_log_for_test(std::string_view bytes);
  std::size_t offline_source_pipeline_capacity_for_test();
  std::size_t offline_encoder_pipeline_capacity_for_test();
  bool can_retain_auxiliary_packets_for_test(
    std::uint64_t retained_packets,
    std::uint64_t additional_packets
  );
  bool can_consume_packet_probe_bytes_for_test(
    std::uintmax_t consumed_bytes,
    std::uintmax_t additional_bytes
  );
  std::vector<std::string> build_mux_command_for_test(
    const worker_spec_t &spec,
    const media_contract_t &media,
    const nlohmann::json &source_inventory,
    const std::filesystem::path &encoded_video
  );

  struct streaming_probe_test_result_t {
    media_contract_t media;
    std::size_t peak_retained_frame_descriptors = 0;
    std::uintmax_t probe_bytes = 0;
    std::size_t compact_contract_bytes = 0;
  };

  struct streaming_packet_probe_test_result_t {
    std::uint64_t packet_count = 0;
    std::size_t peak_retained_packet_descriptors = 0;
    std::uintmax_t probe_bytes = 0;
  };

  /**
   * Exercise the production incremental FFprobe frame parser without launching FFprobe.
   *
   * `stream` is the already bounded `-show_streams` descriptor and `frames_path` is a
   * `-show_frames -of json=compact=1` document. The production helper consumes and removes
   * the frame document on both success and failure.
   */
  streaming_probe_test_result_t
  parse_and_remove_ffprobe_frames_for_test(
    const nlohmann::json &stream,
    const std::filesystem::path &frames_path,
    bool require_source_packet_durations = true
  );

  /**
   * Exercise the production bounded SAX parser for `-show_packets` output.
   *
   * No packet JSON DOM or raw probe file survives the call. `max_packets` may be lowered
   * by tests to exercise the same fail-closed count boundary without constructing a
   * two-million-record fixture.
   */
  streaming_packet_probe_test_result_t
  parse_and_remove_ffprobe_packets_for_test(
    const std::filesystem::path &packets_path,
    std::uint64_t max_packets
  );

  void validate_windows_command_line_capacity_for_test(
    const std::vector<std::string> &arguments
  );
}  // namespace offline_sbs
#endif
