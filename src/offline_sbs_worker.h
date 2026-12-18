/**
 * @file src/offline_sbs_worker.h
 * @brief Native causal offline SBS conversion worker.
 *
 * The long-lived Sunshine process launches this entry point as a separate process.  The
 * worker deliberately has no Python dependency: FFprobe establishes an exact source
 * contract, FFmpeg supplies the primary bounded streaming decoder, and the native SBS harness runs
 * the same causal estimator and renderer used online in one unpaced source-order pass.
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace offline_sbs {
  enum class media_color_e {
    sdr,
    hdr_pq,
    hdr_hlg,
  };

  struct rational_t {
    std::int64_t numerator = 0;
    std::int64_t denominator = 1;

    [[nodiscard]] double seconds(std::int64_t ticks) const;
  };

  struct frame_timing_t {
    std::uint64_t sequence = 0;
    std::int64_t pts = 0;
    std::int64_t duration = 0;
  };

  struct media_contract_t {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string codec_name;
    std::string pixel_format;
    std::string color_range;
    std::string color_space;
    std::string color_transfer;
    std::string color_primaries;
    media_color_e color = media_color_e::sdr;
    rational_t time_base;
    std::vector<frame_timing_t> frames;
    nlohmann::json mastering_display;
    nlohmann::json content_light_level;
    std::vector<std::string> static_side_data_types;
    std::vector<std::string> dropped_nonsemantic_side_data_types;

    [[nodiscard]] std::int64_t first_pts() const;
    [[nodiscard]] std::int64_t end_pts_exclusive() const;
    [[nodiscard]] double duration_seconds() const;
    [[nodiscard]] bool variable_frame_rate() const;
  };

  struct worker_spec_t {
    std::string job_id;
    std::string operation;
    std::filesystem::path input_path;
    std::filesystem::path job_directory;
    std::filesystem::path result_directory;
    std::filesystem::path progress_path;
    std::filesystem::path result_path;
    std::optional<std::filesystem::path> staging_output;
    std::filesystem::path sunshine_executable;
    std::filesystem::path sunshine_config;
    std::filesystem::path ffmpeg_executable;
    std::filesystem::path ffprobe_executable;
    std::string codec;
    // Set only by read_authenticated_worker_spec(). It is the digest supplied on the
    // trusted parent command line, not a field trusted from the JSON document.
    std::string authenticated_spec_sha256;
    std::uint64_t transient_raster_hard_cap_bytes = 0;
  };

  /**
   * Parse and validate a job-manager-owned worker specification.
   *
   * Paths must be absolute.  Only the two NVENC codecs exposed by the Web UI are accepted.
   */
  worker_spec_t parse_worker_spec(const nlohmann::json &value);

  /**
   * Bounded-read a worker specification, authenticate its exact bytes with SHA-256,
   * then parse it. Authentication deliberately precedes JSON parsing and path use.
   */
  worker_spec_t read_authenticated_worker_spec(
    const std::filesystem::path &path,
    std::string_view expected_sha256
  );

  /**
   * Verify an intermediate encoded stream exactly against the source timeline, without
   * decoding it, from FFprobe `-show_entries packet=pts,duration -of csv=p=0` lines in
   * `time_base` ticks. B-frames are disabled, so packet order is presentation order. Fields
   * after a line's first two are ignored.
   */
  void validate_encoded_packet_timeline(
    const media_contract_t &source,
    rational_t time_base,
    std::istream &packets
  );

  /**
   * Reject timelines whose generated AVExpr would require inexact integer intermediates.
   */
  void validate_avexpr_timeline_exactness(const media_contract_t &media);

  /**
   * Select the lowest defined AV1 level that can represent NVENC's aligned packed
   * SBS coded raster and the fastest exact frame interval in `media`.
   *
   * NVENC's automatic mode can emit reserved 7.x level indices that common AV1
   * decoders reject.  Keeping this calculation native and deterministic both avoids
   * that driver-dependent result and prevents small clips from being over-declared as
   * level 6.x.
   */
  std::string select_av1_level(
    const media_contract_t &media,
    std::uint32_t encoded_width,
    std::uint32_t encoded_height
  );

  /**
   * Build the deterministic encoder-specific FFmpeg arguments used by conversion.
   * Exposed as a pure function so codec/profile/level contracts can be unit tested
   * without starting FFmpeg or the GPU pipeline.
   */
  std::vector<std::string> build_codec_arguments(
    const worker_spec_t &spec,
    const media_contract_t &media,
    bool hdr,
    std::uint32_t encoded_width,
    std::uint32_t encoded_height
  );

  std::vector<std::string> build_ffprobe_command(
    const worker_spec_t &spec,
    const std::filesystem::path &media_path,
    bool include_decode_packets = false
  );

  std::vector<std::string> build_decoder_command(
    const worker_spec_t &spec,
    const media_contract_t &media
  );

  /**
   * Sunshine command-mode entry point. `argv[0]` is the worker-spec path and
   * `argv[1]` is the manager-computed SHA-256 of its exact bytes.
   */
  int run(int argc, char **argv);
}  // namespace offline_sbs
