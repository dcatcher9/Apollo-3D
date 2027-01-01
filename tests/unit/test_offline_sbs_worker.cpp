/**
 * @file tests/unit/test_offline_sbs_worker.cpp
 * @brief Pure media-contract/command/timeline tests for the native offline worker.
 */

#include "src/offline_sbs_worker.h"
#include "src/offline_sbs_worker_test.h"
#include "src/offline_sbs_worker_ffmpeg.h"
#include "src/offline_sbs_worker_io.h"
#include "src/offline_sbs_worker_probe.h"
#include "src/utility.h"
#include "src/crypto.h"
#include "src/offline_sbs_contract.h"
#include "src/host_sbs/v2_geometry.h"
#include "src/host_sbs/observation_timeline.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

namespace {
  namespace fs = std::filesystem;

  std::string sha256_hex(const std::string_view bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    const auto digest = crypto::hash(bytes);
    std::string result(digest.size() * 2, '\0');
    for (std::size_t index = 0; index < digest.size(); ++index) {
      result[index * 2] = digits[digest[index] >> 4u];
      result[index * 2 + 1] = digits[digest[index] & 0x0fu];
    }
    return result;
  }

  bool contains_argument_pair(
    const std::vector<std::string> &arguments,
    const std::string_view first,
    const std::string_view second
  ) {
    for (std::size_t index = 1; index < arguments.size(); ++index) {
      if (arguments[index - 1] == first && arguments[index] == second) {
        return true;
      }
    }
    return false;
  }

  std::string read_source_text(const fs::path &relative) {
    std::ifstream stream(fs::path(SUNSHINE_SOURCE_DIR) / relative, std::ios::binary);
    if (!stream) {
      return {};
    }
    std::string source {std::istreambuf_iterator<char> {stream},
                        std::istreambuf_iterator<char> {}};
    source.erase(std::remove(source.begin(), source.end(), '\r'), source.end());
    return source;
  }

  // Every source file of the worker process, for assertions about the worker as a whole.
  std::string read_worker_sources_text() {
    std::string sources;
    for (const auto *relative : {
           "src/offline_sbs_worker.cpp",
           "src/offline_sbs_worker_ffmpeg.cpp",
           "src/offline_sbs_worker_ffmpeg.h",
           "src/offline_sbs_worker_io.cpp",
           "src/offline_sbs_worker_io.h",
           "src/offline_sbs_worker_probe.cpp",
           "src/offline_sbs_worker_probe.h",
         }) {
      const auto source = read_source_text(relative);
      if (source.empty()) {
        return {};
      }
      sources += source;
    }
    return sources;
  }

  std::string_view source_section(const std::string &source,
                                  const std::string_view begin_marker,
                                  const std::string_view end_marker) {
    const auto begin = source.find(begin_marker);
    const auto end = begin == std::string::npos ?
                       std::string::npos : source.find(end_marker, begin);
    return begin == std::string::npos || end == std::string::npos || end <= begin ?
             std::string_view {} : std::string_view {source}.substr(begin, end - begin);
  }

  std::size_t count_text(const std::string_view text,
                         const std::string_view needle) {
    std::size_t count = 0;
    for (std::size_t offset = 0;
         (offset = text.find(needle, offset)) != std::string_view::npos;
         offset += needle.size()) {
      ++count;
    }
    return count;
  }

  nlohmann::json worker_spec_json() {
    return {
      {"schema", 3},
      {"job_id", "11111111-2222-3333-4444-555555555555"},
      {"operation", "convert"},
      {"input_path", "C:/media/source.mkv"},
      {"job_directory", "C:/state/jobs/one"},
      {"result_directory", "C:/state/jobs/one/result"},
      {"progress_path", "C:/state/jobs/one/progress.json"},
      {"result_path", "C:/state/jobs/one/result.json"},
      {"staging_output", "C:/exports/video.part.mkv"},
      {"sunshine", {
                     {"executable", "C:/Program Files/Sunshine 3D/sunshine.exe"},
                     {"config", "C:/ProgramData/Sunshine 3D/sunshine.conf"},
                   }},
      {"ffmpeg", {
                   {"path", "C:/Program Files/Sunshine 3D/tools/ffmpeg.exe"},
                   {"version", "ffmpeg 7"},
                 }},
      {"ffprobe", {
                    {"path", "C:/Program Files/Sunshine 3D/tools/ffprobe.exe"},
                    {"version", "ffprobe 7"},
                  }},
      {"transient_raster", {
                             {"hard_cap_bytes", 4ull * 1024ull * 1024ull * 1024ull},
                           }},
      {"codec", "hevc_nvenc"},
      {"pipeline", {
                      {"implementation", "native-causal-single-pass"},
                      {"lookahead", false},
                    }},
      {"python_dependency", false},
    };
  }

  nlohmann::json sdr_probe() {
    return {
      {"streams", nlohmann::json::array({
                    {
                      {"codec_name", "h264"},
                      {"width", 1920},
                      {"height", 1080},
                      {"pix_fmt", "yuv420p"},
                      {"color_range", "tv"},
                      {"color_space", "bt709"},
                      {"color_transfer", "bt709"},
                      {"color_primaries", "bt709"},
                      {"time_base", "1/1000"},
                    },
                  })},
      {"frames", nlohmann::json::array({
                   {
                     {"pts", 100},
                     {"duration", 40},
                     {"width", 1920},
                     {"height", 1080},
                     {"pix_fmt", "yuv420p"},
                     {"color_range", "tv"},
                     {"color_space", "bt709"},
                     {"color_transfer", "bt709"},
                     {"color_primaries", "bt709"},
                   },
                   {
                     {"pts", 140},
                     {"duration", 55},
                     {"width", 1920},
                     {"height", 1080},
                   },
                   {
                     {"pts", 195},
                     {"duration", 45},
                     {"width", 1920},
                     {"height", 1080},
                   },
                 })},
      {"format", {
                   {"format_name", "matroska"},
                 }},
    };
  }

  nlohmann::json pq_probe() {
    auto value = sdr_probe();
    auto &stream = value["streams"][0];
    stream["codec_name"] = "hevc";
    stream["pix_fmt"] = "yuv420p10le";
    stream["color_space"] = "bt2020nc";
    stream["color_transfer"] = "smpte2084";
    stream["color_primaries"] = "bt2020";
    stream["side_data_list"] = nlohmann::json::array({
      {
        {"side_data_type", "Mastering display metadata"},
        {"red_x", "34000/50000"},
        {"max_luminance", "10000000/10000"},
      },
      {
        {"side_data_type", "Content light level metadata"},
        {"max_content", 1000},
        {"max_average", 400},
      },
    });
    auto &first = value["frames"][0];
    first["pix_fmt"] = "yuv420p10le";
    first["color_space"] = "bt2020nc";
    first["color_transfer"] = "smpte2084";
    first["color_primaries"] = "bt2020";
    return value;
  }

  nlohmann::json hlg_probe() {
    auto value = pq_probe();
    value["streams"][0]["color_transfer"] = "arib-std-b67";
    value["frames"][0]["color_transfer"] = "arib-std-b67";
    return value;
  }
}  // namespace

TEST(OfflineSbsWorker, SharesBoundedWorkerResultContract) {
  EXPECT_EQ(offline_sbs::worker_result_max_bytes, 16ull * 1024ull * 1024ull);
}

TEST(OfflineSbsWorker, ObservationTimelineRoundTripsAndRejectsRegression) {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = fs::temp_directory_path() /
                    ("sunshine-observation-timeline-" + std::to_string(nonce));
  fs::create_directories(root);
  const auto path = root / "timeline.sbsotl";
  const std::array<std::uint64_t, 4> expected {1u, 16667u, 33334u, 50001u};
  std::string error;
  ASSERT_TRUE(models::host_sbs_observation_timeline::write(path, expected, error)) << error;
  EXPECT_EQ(fs::file_size(path), 24u + expected.size() * sizeof(std::uint64_t));
  std::vector<std::uint64_t> actual;
  ASSERT_TRUE(models::host_sbs_observation_timeline::read(path, actual, error)) << error;
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(), actual.begin(), actual.end()));

  const std::array<std::uint64_t, 2> regressed {2u, 1u};
  EXPECT_FALSE(models::host_sbs_observation_timeline::write(path, regressed, error));

  // A forged count must be rejected from the fixed header before the reader sizes its output
  // vector. A failed read also clears caller-owned data instead of leaving stale timestamps that
  // could be mistaken for the rejected sidecar.
  std::array<std::uint8_t, models::host_sbs_observation_timeline::header_bytes> header {};
  std::copy(
    models::host_sbs_observation_timeline::magic.begin(),
    models::host_sbs_observation_timeline::magic.end(),
    header.begin()
  );
  models::host_sbs_observation_timeline::write_u32_le(
    header.data() + 8u,
    models::host_sbs_observation_timeline::schema
  );
  models::host_sbs_observation_timeline::write_u32_le(
    header.data() + 12u,
    models::host_sbs_observation_timeline::header_bytes
  );
  models::host_sbs_observation_timeline::write_u64_le(
    header.data() + 16u,
    models::host_sbs_observation_timeline::max_timestamp_count + 1u
  );
  {
    std::ofstream forged(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(forged);
    forged.write(
      reinterpret_cast<const char *>(header.data()),
      static_cast<std::streamsize>(header.size())
    );
    ASSERT_TRUE(forged.good());
  }
  actual.assign({7u, 8u});
  EXPECT_FALSE(models::host_sbs_observation_timeline::read(path, actual, error));
  EXPECT_TRUE(actual.empty());
  EXPECT_NE(error.find("length is invalid"), std::string::npos) << error;
  std::error_code ec;
  fs::remove_all(root, ec);
}

TEST(OfflineSbsWorker, ChildWaitsRoundUpWithoutEverBecomingInfinite) {
  using namespace std::chrono_literals;
  using offline_sbs::worker_detail::bounded_wait_ms;
  EXPECT_EQ(bounded_wait_ms(-1ms), 0u);
  EXPECT_EQ(bounded_wait_ms(0ms), 0u);
  EXPECT_EQ(bounded_wait_ms(1us), 1u);
  EXPECT_EQ(bounded_wait_ms(1001us), 2u);
  EXPECT_EQ(bounded_wait_ms(12h), 43'200'000u);
  EXPECT_EQ(bounded_wait_ms(std::chrono::milliseconds {INFINITE}), INFINITE - 1);
  EXPECT_EQ(bounded_wait_ms(std::chrono::steady_clock::duration::max()), INFINITE - 1);
}

TEST(OfflineSbsWorker, TreatsClosedNativeStdoutPipeAsEofBeforeProcessSignals) {
  EXPECT_TRUE(offline_sbs::native_stdout_pipe_error_is_eof_for_test(
    ERROR_BROKEN_PIPE
  ));
  EXPECT_TRUE(offline_sbs::native_stdout_pipe_error_is_eof_for_test(
    ERROR_NO_DATA
  ));
  EXPECT_FALSE(offline_sbs::native_stdout_pipe_error_is_eof_for_test(
    ERROR_ACCESS_DENIED
  ));
}

TEST(OfflineSbsWorker, ConversionUsesOneDirectCausalPass) {
  std::ifstream stream(
    fs::path(SUNSHINE_SOURCE_DIR) / "src/offline_sbs_worker.cpp",
    std::ios::binary
  );
  ASSERT_TRUE(stream);
  const std::string source {
    std::istreambuf_iterator<char> {stream},
    std::istreambuf_iterator<char> {},
  };
  const auto pass_begin = source.find(
    "const auto analysis_input = work / \"analysis-input\";"
  );
  const auto pass_end = source.find(
    "wire::worker_result_contract_t result_contract",
    pass_begin
  );
  ASSERT_NE(pass_begin, std::string::npos);
  ASSERT_NE(pass_end, std::string::npos);
  const auto direct = source.substr(pass_begin, pass_end - pass_begin);

  EXPECT_NE(
    direct.find("native_pass_operation::convert : native_pass_operation::analyze"),
    std::string::npos
  );
  const auto completion = direct.find("transport.completion.receive_frame(");
  const auto validation = direct.find("completion.validate();", completion);
  const auto encoder_handoff = direct.find(
    "conversion_encoder->publish(timing.sequence, std::move(sbs))",
    validation
  );
  const auto source_ack = direct.find("transport.source.acknowledge(timing.sequence)", encoder_handoff);
  ASSERT_NE(completion, std::string::npos);
  ASSERT_NE(validation, std::string::npos);
  ASSERT_NE(encoder_handoff, std::string::npos);
  ASSERT_NE(source_ack, std::string::npos);
  EXPECT_LT(completion, validation);
  EXPECT_LT(validation, encoder_handoff);
  EXPECT_LT(encoder_handoff, source_ack);
  EXPECT_EQ(direct.find("scene-audit"), std::string::npos);
  EXPECT_EQ(
    direct.find("remove_transient_file_checked(sbs)"),
    std::string::npos
  ) << "The asynchronous encoder owns an enqueued SBS artifact";
  EXPECT_EQ(direct.find("\"replay\""), std::string::npos);
}

TEST(OfflineSbsWorker, OfflineOverlapHasFixedSmallCapacities) {
  EXPECT_EQ(offline_sbs::offline_source_pipeline_capacity_for_test(), 2u);
  EXPECT_EQ(offline_sbs::offline_encoder_pipeline_capacity_for_test(), 1u);
}

TEST(OfflineSbsWorker, LowCapFailsBeforeFirstSbsOutputSnapshot) {
  const auto worker = read_source_text("src/offline_sbs_worker.cpp");
  const auto harness = read_source_text("src/sbs_bench_harness.cpp");
  ASSERT_FALSE(worker.empty());
  ASSERT_FALSE(harness.empty());

  EXPECT_NE(
    worker.find("raw_frame_transport transport(spec.transient_raster_hard_cap_bytes)"),
    std::string::npos
  );
  EXPECT_NE(
    worker.find("conversion_single_slot_raster_bound"),
    std::string::npos
  );
  EXPECT_NE(
    worker.find("*conversion_single_slot_raster_bound;"),
    std::string::npos
  );

  const auto preflight = harness.find(
    "required_bytes = offline_sbs::raw_raster_byte_bound("
  );
  const auto first_inference = harness.find(
    "estimator->estimate_depth(",
    preflight
  );
  const auto first_output_snapshot = harness.find(
    "std::optional<post_render_frame_t> asynchronous_output;",
    preflight
  );
  ASSERT_NE(preflight, std::string::npos);
  ASSERT_NE(first_inference, std::string::npos);
  ASSERT_NE(first_output_snapshot, std::string::npos);
  EXPECT_LT(preflight, first_inference);
  EXPECT_LT(preflight, first_output_snapshot);
  EXPECT_NE(
    harness.find("exceeding the ", preflight),
    std::string::npos
  );
  EXPECT_NE(
    harness.find("before the first SBS output snapshot", preflight),
    std::string::npos
  );
}

TEST(OfflineSbsWorker, UiProgressUsesTransientWritesAndHarnessFilesStayDurable) {
  const auto worker = read_worker_sources_text();
  const auto harness = read_source_text("src/sbs_bench_harness.cpp");
  ASSERT_FALSE(worker.empty());
  ASSERT_FALSE(harness.empty());

  // One shared publisher owns the write-through, flush and rename policy. Only the worker's live
  // UI progress handoff opts out of durability; every file the harness publishes is durable.
  EXPECT_EQ(count_text(worker, "publication_e::transient"), 1u);
  EXPECT_EQ(count_text(harness, "publication_e::transient"), 0u);
  EXPECT_EQ(count_text(harness, "publication_e::durable"), 2u);
  EXPECT_EQ(count_text(worker, "MoveFileExW"), 0u);
  EXPECT_EQ(count_text(harness, "MoveFileExW"), 0u);
}

TEST(OfflineSbsWorker, ReplayHashesTheExactSnapshotItDecodes) {
  const auto harness = read_source_text("src/sbs_bench_harness.cpp");
  ASSERT_FALSE(harness.empty());

  const auto exact_read = source_section(
    harness,
    "bool read_file_snapshot(",
    "uint16_t float_to_half("
  );
  ASSERT_FALSE(exact_read.empty());
  EXPECT_NE(exact_read.find("std::ios::binary | std::ios::ate"), std::string::npos);
  EXPECT_NE(exact_read.find("stream.read(&trailing, 1)"), std::string::npos);

  const auto frame_loop = source_section(
    harness,
    "for (size_t fi = 0;; fi++)",
    "// Input texture + SRV."
  );
  ASSERT_FALSE(frame_loop.empty());
  const auto read = frame_loop.find("read_file_snapshot(current_frame, exact_source_snapshot)");
  const auto png_parse = frame_loop.find("load_png(std::string_view(exact_source_snapshot)");
  const auto hash = frame_loop.find("sha256_hex(exact_source_snapshot)");
  ASSERT_NE(read, std::string::npos);
  ASSERT_NE(png_parse, std::string::npos);
  ASSERT_NE(hash, std::string::npos);
  EXPECT_LT(read, png_parse);
  EXPECT_LT(png_parse, hash);
  EXPECT_EQ(
    count_text(frame_loop, "load_png(std::string_view(exact_source_snapshot)"),
    1u
  );
}

TEST(OfflineSbsWorker, WholeClipReusesOneGpuInputTextureAndView) {
  const auto source = read_source_text("src/sbs_bench_harness.cpp");
  ASSERT_FALSE(source.empty());

  const auto resources = source_section(
    source,
    "ComPtr<ID3D11Texture2D> in_tex;",
    "for (size_t fi = 0;; fi++)"
  );
  const auto upload = source_section(
    source,
    "for (size_t fi = 0;; fi++)",
    "// First frame: size the SBS target."
  );
  ASSERT_FALSE(resources.empty());
  ASSERT_FALSE(upload.empty());
  EXPECT_NE(resources.find("ComPtr<ID3D11ShaderResourceView> in_srv;"), std::string::npos);
  EXPECT_NE(upload.find("if (!in_tex)"), std::string::npos);
  EXPECT_NE(upload.find("D3D11_USAGE_DEFAULT"), std::string::npos);
  EXPECT_NE(upload.find("CreateTexture2D(&id, nullptr, &in_tex)"), std::string::npos);
  EXPECT_NE(upload.find("CreateShaderResourceView(in_tex.Get(), nullptr, &in_srv)"), std::string::npos);
  EXPECT_NE(upload.find("UpdateSubresource(in_tex.Get()"), std::string::npos);
  EXPECT_EQ(upload.find("D3D11_USAGE_IMMUTABLE"), std::string::npos);
  EXPECT_EQ(upload.find("ComPtr<ID3D11Texture2D> in_tex;"), std::string::npos);
  EXPECT_EQ(upload.find("ComPtr<ID3D11ShaderResourceView> in_srv;"), std::string::npos);
}

TEST(OfflineSbsWorker, ConversionMapsAdaptiveStateBeforePostRenderHandoff) {
  const auto source = read_source_text("src/sbs_bench_harness.cpp");
  ASSERT_FALSE(source.empty());

  const auto frame_loop = source_section(
    source,
    "for (size_t fi = 0;; fi++)",
    "!est.completed_frame_valid || !est.gpu_trace_ring"
  );
  ASSERT_FALSE(frame_loop.empty());
  const auto tail_begin = frame_loop.find("if (defer_adaptive_state_readback) {");
  const auto tail_end = frame_loop.find("processed_frame_count = fi + 1u;", tail_begin);
  ASSERT_NE(tail_begin, std::string::npos);
  ASSERT_NE(tail_end, std::string::npos);
  const auto conversion_tail = frame_loop.substr(tail_begin, tail_end - tail_begin);
  const auto policy = frame_loop.find("defer_adaptive_state_readback = o.artifacts == artifact_mode_e::conversion");
  const auto queued = frame_loop.find("queue_adaptive_state_readback(", policy);
  const auto sbs_map = frame_loop.find("ctx->Map(sbs_stage.Get(), 0, D3D11_MAP_READ", queued);
  ASSERT_NE(policy, std::string::npos);
  ASSERT_NE(queued, std::string::npos);
  ASSERT_NE(sbs_map, std::string::npos);
  EXPECT_LT(policy, queued);
  EXPECT_LT(queued, sbs_map);
  const auto output_guard = conversion_tail.find("if (!output_completed)");
  const auto state_map = conversion_tail.find("map_adaptive_state_readback(");
  const auto attach_state = conversion_tail.find(
    "asynchronous_output->adaptive_state = words",
    state_map
  );
  const auto submit = conversion_tail.find(
    "post_render_pipeline->submit(",
    attach_state
  );
  ASSERT_NE(output_guard, std::string::npos);
  ASSERT_NE(state_map, std::string::npos);
  ASSERT_NE(attach_state, std::string::npos);
  ASSERT_NE(submit, std::string::npos);
  EXPECT_LT(output_guard, state_map);
  EXPECT_LT(state_map, attach_state);
  EXPECT_LT(attach_state, submit);
}

TEST(OfflineSbsWorker, SharedRendererGeometryAbiIsFullFrameOnly) {
  constexpr auto geometry =
    models::make_host_sbs_v2_full_frame_geometry(0.75f, 0.5f);
  static_assert(sizeof(geometry) == 64u);
  EXPECT_FLOAT_EQ(geometry.content_scale_x, 0.75f);
  EXPECT_FLOAT_EQ(geometry.content_scale_y, 0.5f);
  EXPECT_FLOAT_EQ(geometry.video_roi_active, 0.0f);
  EXPECT_FLOAT_EQ(geometry.video_roi_left, 0.0f);
  EXPECT_FLOAT_EQ(geometry.video_roi_top, 0.0f);
  EXPECT_FLOAT_EQ(geometry.video_roi_right, 1.0f);
  EXPECT_FLOAT_EQ(geometry.video_roi_bottom, 1.0f);
  EXPECT_EQ(geometry.tensor_content_left, 0u);
  EXPECT_EQ(geometry.tensor_content_top, 0u);
  EXPECT_EQ(geometry.tensor_content_right, 0u);
  EXPECT_EQ(geometry.tensor_content_bottom, 0u);
  EXPECT_FLOAT_EQ(geometry.picture_left, 0.0f);
  EXPECT_FLOAT_EQ(geometry.picture_top, 0.0f);
  EXPECT_FLOAT_EQ(geometry.picture_right, 0.0f);
  EXPECT_FLOAT_EQ(geometry.picture_bottom, 0.0f);
}

TEST(OfflineSbsWorker, ParsesNativeSpecAndNeverBuildsPythonCommands) {
  const auto spec = offline_sbs::parse_worker_spec(worker_spec_json());
  EXPECT_EQ(spec.operation, "convert");
  EXPECT_EQ(spec.codec, "hevc_nvenc");
  EXPECT_EQ(
    spec.transient_raster_hard_cap_bytes,
    4ull * 1024ull * 1024ull * 1024ull
  );

  const auto media = offline_sbs::parse_ffprobe_contract(sdr_probe());
  const auto probe = offline_sbs::build_ffprobe_command(
    spec,
    "C:/state/jobs/one/probe.json"
  );
  const auto decoder = offline_sbs::build_decoder_command(spec, media);
  const auto joined = [&] {
    std::string value;
    for (const auto &argument : probe) {
      value += argument + ' ';
    }
    for (const auto &argument : decoder) {
      value += argument + ' ';
    }
    return value;
  }();
  EXPECT_EQ(joined.find("python"), std::string::npos);
  EXPECT_NE(joined.find("-show_frames"), std::string::npos);
  EXPECT_NE(joined.find("frame_side_data="), std::string::npos);
  EXPECT_EQ(joined.find("frame_side_data "), std::string::npos);
  EXPECT_NE(joined.find("-noautorotate"), std::string::npos);
  EXPECT_NE(joined.find("rawvideo"), std::string::npos);
  EXPECT_EQ(probe.back(), "C:/state/jobs/one/probe.json");
  EXPECT_TRUE(contains_argument_pair(probe, "-protocol_whitelist", "file"));
  EXPECT_TRUE(contains_argument_pair(decoder, "-protocol_whitelist", "file"));
  EXPECT_FALSE(contains_argument_pair(
    probe,
    "-protocol_whitelist",
    "file,http,tcp"
  ));
  EXPECT_FALSE(contains_argument_pair(
    decoder,
    "-protocol_whitelist",
    "file,http,tcp"
  ));
}

TEST(OfflineSbsWorker, MatroskaOmitsOnlyAnUndeterminedTrackLanguage) {
  using offline_sbs::worker_detail::parse_stream_inventory;
  using offline_sbs::worker_detail::validate_stream_inventory;
  auto source = parse_stream_inventory(nlohmann::json::parse(R"({
    "streams":[
      {"index":0,"codec_type":"video","codec_name":"h264","tags":{"language":"und","handler_name":"VideoHandler"}},
      {"index":1,"codec_type":"audio","codec_name":"aac","tags":{"language":"eng"}}
    ],
    "format":{"format_name":"mov,mp4,m4a,3gp,3g2,mj2"}
  })"));
  auto output = parse_stream_inventory(nlohmann::json::parse(R"({
    "streams":[
      {"index":0,"codec_type":"video","codec_name":"hevc","tags":{"HANDLER_NAME":"VideoHandler"}},
      {"index":1,"codec_type":"audio","codec_name":"aac","tags":{"language":"eng"}}
    ],
    "format":{"format_name":"matroska,webm"}
  })"));
  EXPECT_NO_THROW(validate_stream_inventory(source, output, 1));
  output.matroska = false;
  EXPECT_THROW(validate_stream_inventory(source, output, 1), std::runtime_error);
  output.matroska = true;
  output.streams[0].tags["language"] = "eng";
  EXPECT_THROW(validate_stream_inventory(source, output, 1), std::runtime_error);
  output.streams[0].tags.erase("language");
  output.streams[1].tags.erase("language");
  EXPECT_THROW(validate_stream_inventory(source, output, 1), std::runtime_error);
  source.streams[1].tags["language"] = "und";
  EXPECT_NO_THROW(validate_stream_inventory(source, output, 1));
  output.streams[0].tags.erase("handler_name");
  EXPECT_THROW(validate_stream_inventory(source, output, 1), std::runtime_error);
}

TEST(OfflineSbsWorker, PreservesSubtitleStreamsButClearsTheirDispositions) {
  const auto spec = offline_sbs::parse_worker_spec(worker_spec_json());
  const auto media = offline_sbs::parse_ffprobe_contract(sdr_probe());
  const nlohmann::json inventory {
    {"streams", nlohmann::json::array({
                  {
                    {"index", 0},
                    {"codec_type", "video"},
                    {"codec_name", "h264"},
                    {"time_base", "1/1000"},
                    {"disposition", {{"default", 1}}},
                  },
                  {
                    {"index", 1},
                    {"codec_type", "subtitle"},
                    {"codec_name", "subrip"},
                    {"time_base", "1/1000"},
                    {"tags", {{"language", "eng"}}},
                    {"disposition", {{"default", 1}, {"forced", 1}}},
                  },
                })},
  };

  const auto command = offline_sbs::build_mux_command_for_test(
    spec,
    media,
    inventory,
    "C:/state/jobs/one/encoded-video.mp4"
  );

  EXPECT_TRUE(contains_argument_pair(command, "-map", "1:s?"));
  EXPECT_TRUE(contains_argument_pair(
    command,
    "-metadata:s:s:0",
    "language=eng"
  ));
  EXPECT_TRUE(contains_argument_pair(command, "-disposition:s", "0"));
  EXPECT_TRUE(contains_argument_pair(
    command,
    "-disposition:v:0",
    "default"
  ));
  EXPECT_EQ(
    std::find(command.begin(), command.end(), "-disposition:s:0"),
    command.end()
  );
}

TEST(OfflineSbsWorker, AuthenticatesExactSpecBytesBeforeParsing) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-worker-spec-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  const auto cleanup = [&]() {
    std::error_code ignored;
    fs::remove(path, ignored);
  };
  const auto bytes = worker_spec_json().dump(2) + "\n";
  {
    std::ofstream output(path, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }
  const auto digest = sha256_hex(bytes);
  const auto authenticated =
    offline_sbs::read_authenticated_worker_spec(path, digest);
  EXPECT_EQ(authenticated.job_id, "11111111-2222-3333-4444-555555555555");
  EXPECT_EQ(authenticated.authenticated_spec_sha256, digest);

  {
    std::ofstream output(path, std::ios::binary | std::ios::app);
    output << ' ';
  }
  EXPECT_THROW(
    offline_sbs::read_authenticated_worker_spec(path, digest),
    std::runtime_error
  );
  EXPECT_THROW(
    offline_sbs::read_authenticated_worker_spec(path, std::string(64, 'A')),
    std::runtime_error
  );
  cleanup();
}

TEST(OfflineSbsWorker, StreamsHighFrameCountProbeIntoCompactTimingAndRemovesRawJson) {
  constexpr std::size_t frame_count = 100000;
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-frame-probe-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  const auto cleanup = [&]() {
    std::error_code ignored;
    fs::remove(path, ignored);
  };
  cleanup();
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << "{\"frames\":[";
    for (std::size_t index = 0; index < frame_count; ++index) {
      if (index != 0) {
        output << ',';
      }
      output
        << "{\"pts\":" << index
        << ",\"duration\":1,\"width\":1920,\"height\":1080}";
    }
    output << "]}";
    ASSERT_TRUE(output);
  }

  auto stream = sdr_probe()["streams"][0];
  const auto result =
    offline_sbs::parse_and_remove_ffprobe_frames_for_test(
      stream,
      path
    );
  EXPECT_FALSE(fs::exists(path))
    << "Raw per-frame FFprobe JSON must not become a retained job artifact";
  ASSERT_EQ(result.media.frames.size(), frame_count);
  EXPECT_EQ(result.media.frames.front().sequence, 1u);
  EXPECT_EQ(result.media.frames.back().sequence, frame_count);
  EXPECT_EQ(result.media.frames.back().pts, frame_count - 1);
  EXPECT_EQ(result.media.frames.back().duration, 1);
  EXPECT_EQ(result.peak_retained_frame_descriptors, 1u)
    << "The incremental parser must discard each frame object before reading the next";
  EXPECT_GT(result.probe_bytes, 4ull * 1024ull * 1024ull);
  EXPECT_LT(result.compact_contract_bytes, 4096u)
    << "The durable normalized contract must not serialize one record per frame";
  EXPECT_LE(sizeof(offline_sbs::frame_timing_t), 24u);
  EXPECT_LE(
    result.media.frames.capacity(),
    result.media.frames.size() * 2
  ) << "Only the compact timing vector may scale with frame count";
  cleanup();
}

TEST(OfflineSbsWorker, BoundsRetainedTimingBeyondTwelveHoursAtNinetyFps) {
  constexpr std::uint64_t twelve_hours_at_90_fps =
    12ull * 60ull * 60ull * 90ull;
  const auto limit = offline_sbs::retained_timing_frame_limit_for_test();

  EXPECT_GT(limit, twelve_hours_at_90_fps);
  EXPECT_EQ(
    limit,
    (128ull * 1024ull * 1024ull) /
      sizeof(offline_sbs::frame_timing_t)
  );
  ASSERT_GT(limit, 0u);
  EXPECT_TRUE(offline_sbs::can_retain_timing_frame_for_test(limit - 1));
  EXPECT_FALSE(offline_sbs::can_retain_timing_frame_for_test(limit));
  EXPECT_FALSE(
    offline_sbs::can_retain_timing_frame_for_test(
      std::numeric_limits<std::uint64_t>::max()
    )
  );
}

TEST(OfflineSbsWorker, BoundsInventoryDocumentsAndRetainedPackets) {
  EXPECT_EQ(
    offline_sbs::stream_inventory_probe_byte_limit_for_test(),
    8ull * 1024ull * 1024ull
  );
  EXPECT_EQ(
    offline_sbs::packet_probe_byte_limit_for_test(),
    256ull * 1024ull * 1024ull
  );
  // The document is not kept, so its bound must not be the one that refuses a source: measured
  // FFprobe packet lines are 60 to 85 bytes, and two hours of three AAC tracks are 1,012,500 packets.
  EXPECT_GE(
    offline_sbs::packet_probe_byte_limit_for_test(),
    offline_sbs::auxiliary_packet_limit_for_test() * 128ull
  );
  EXPECT_EQ(
    offline_sbs::retained_packet_payload_limit_for_test(),
    128ull * 1024ull * 1024ull
  );
  const auto packet_limit =
    offline_sbs::auxiliary_packet_limit_for_test();
  EXPECT_EQ(packet_limit, 2000000u);
  EXPECT_TRUE(
    offline_sbs::can_retain_auxiliary_packets_for_test(
      packet_limit - 1,
      1
    )
  );
  EXPECT_FALSE(
    offline_sbs::can_retain_auxiliary_packets_for_test(
      packet_limit,
      1
    )
  );
  EXPECT_FALSE(
    offline_sbs::can_retain_auxiliary_packets_for_test(
      std::numeric_limits<std::uint64_t>::max(),
      0
    )
  );

  const auto packet_probe_limit =
    offline_sbs::packet_probe_byte_limit_for_test();
  constexpr std::uintmax_t audio_probe_bytes = 200ull * 1024ull * 1024ull;
  constexpr std::uintmax_t subtitle_probe_bytes = 32ull * 1024ull * 1024ull;
  constexpr std::uintmax_t data_probe_bytes = 24ull * 1024ull * 1024ull;
  EXPECT_TRUE(offline_sbs::can_consume_packet_probe_bytes_for_test(
    0,
    audio_probe_bytes
  ));
  EXPECT_TRUE(offline_sbs::can_consume_packet_probe_bytes_for_test(
    audio_probe_bytes,
    subtitle_probe_bytes
  ));
  EXPECT_TRUE(offline_sbs::can_consume_packet_probe_bytes_for_test(
    audio_probe_bytes + subtitle_probe_bytes,
    data_probe_bytes
  ));
  EXPECT_EQ(
    audio_probe_bytes + subtitle_probe_bytes + data_probe_bytes,
    packet_probe_limit
  );
  EXPECT_FALSE(offline_sbs::can_consume_packet_probe_bytes_for_test(
    audio_probe_bytes + subtitle_probe_bytes,
    data_probe_bytes + 1
  ));
  EXPECT_FALSE(offline_sbs::can_consume_packet_probe_bytes_for_test(
    packet_probe_limit + 1,
    0
  ));
}

TEST(OfflineSbsWorker, BoundsChildLogsWhilePreservingPrefixAndTail) {
  const auto limit =
    offline_sbs::child_process_log_byte_limit_for_test();
  ASSERT_EQ(limit, 8ull * 1024ull * 1024ull);

  const std::string short_log = "first diagnostic\nlast diagnostic\n";
  EXPECT_EQ(
    offline_sbs::bound_child_process_log_for_test(short_log),
    short_log
  );

  std::string verbose_log(limit * 2 + 4096, 'm');
  const std::string prefix = "child startup diagnostic\n";
  const std::string suffix = "\nchild terminal diagnostic";
  verbose_log.replace(0, prefix.size(), prefix);
  verbose_log.replace(
    verbose_log.size() - suffix.size(),
    suffix.size(),
    suffix
  );
  const auto bounded =
    offline_sbs::bound_child_process_log_for_test(verbose_log);
  EXPECT_LE(bounded.size(), limit);
  EXPECT_TRUE(bounded.starts_with(prefix));
  EXPECT_TRUE(bounded.ends_with(suffix));
  EXPECT_NE(
    bounded.find("child-log bytes omitted; showing prefix and tail"),
    std::string::npos
  );
}

TEST(OfflineSbsWorker, StreamsHighPacketCountWithoutRetainingJsonDom) {
  constexpr std::size_t packet_count = 100000;
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-packet-probe-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  const auto cleanup = [&]() {
    std::error_code ignored;
    fs::remove(path, ignored);
  };
  cleanup();
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << "{\"packets\":[";
    for (std::size_t index = 0; index < packet_count; ++index) {
      if (index != 0) {
        output << ',';
      }
      output
        << "{\"stream_index\":1,\"pts\":" << index
        << ",\"dts\":" << index << ",\"duration\":1}";
    }
    output << "]}";
    ASSERT_TRUE(output);
  }

  const auto result =
    offline_sbs::parse_and_remove_ffprobe_packets_for_test(
      path,
      packet_count
    );
  EXPECT_FALSE(fs::exists(path))
    << "Raw packet JSON must never become a retained job artifact";
  EXPECT_EQ(result.packet_count, packet_count);
  EXPECT_EQ(result.peak_retained_packet_descriptors, 1u)
    << "The SAX parser must discard each packet object before reading the next";
  EXPECT_GT(result.probe_bytes, 4ull * 1024ull * 1024ull);
  cleanup();
}

TEST(OfflineSbsWorker, RejectsPacketCountAtIncrementalBoundaryAndCleansProbe) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-packet-bound-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output
      << R"({"packets":[{"stream_index":1,"pts":0,"duration":1},)"
      << R"({"stream_index":1,"pts":1,"duration":1}]})";
  }
  EXPECT_THROW(
    offline_sbs::parse_and_remove_ffprobe_packets_for_test(path, 1),
    std::runtime_error
  );
  EXPECT_FALSE(fs::exists(path));
}

TEST(OfflineSbsWorker, ReadsAacPrimingSideDataWithoutRetainingOrFlatteningPackets) {
  const auto path = fs::temp_directory_path() /
    ("sunshine3d-aac-priming-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << R"({"packets":[{"stream_index":1,"pts":-1008,"dts":-1008,"duration":1024,)"
           << R"("side_data_list":[{"side_data_type":"Skip Samples","skip_samples":1008,"discard_padding":0}]},)"
           << R"({"stream_index":1,"pts":16,"dts":16,"duration":1024}]})";
  }
  const auto parsed = offline_sbs::parse_and_remove_ffprobe_packets_for_test(path, 2);
  EXPECT_EQ(parsed.packet_count, 2u);
  EXPECT_EQ(parsed.peak_retained_packet_descriptors, 1u);
  EXPECT_FALSE(fs::exists(path));
  for (const auto *member : {
         R"("pts":[{}])",
         R"("side_data_list":{})",
         R"("side_data_list":[42])",
         R"("side_data_list":[{"nested":[]}])",
         R"("side_data_list":[{"side_data_type":"Skip Samples","skip_samples":1024}])",
         R"("side_data_list":[{"side_data_type":"Skip Samples","skip_samples":-1,"discard_padding":0}])",
         R"("side_data_list":[{"side_data_type":"Skip Samples","skip_samples":0,"discard_padding":4294967296}])",
         R"("side_data_list":[{"side_data_type":"Skip Samples","skip_samples":1,"discard_padding":0},{"side_data_type":"Skip Samples","skip_samples":1,"discard_padding":0}])",
         R"("side_data_list":[{"skip_samples":1024,"discard_padding":0}])",
       }) {
    SCOPED_TRACE(member);
    {
      std::ofstream output(path, std::ios::binary | std::ios::trunc);
      ASSERT_TRUE(output);
      output << R"({"packets":[{"stream_index":1,)" << member << "}]}";
    }
    EXPECT_THROW(offline_sbs::parse_and_remove_ffprobe_packets_for_test(path, 2), std::runtime_error);
    EXPECT_FALSE(fs::exists(path));
  }
}

TEST(OfflineSbsWorker, CopiedAudioMustKeepExactPerPacketTrimEvenWithMatchingTimestamps) {
  using offline_sbs::worker_detail::parse_stream_inventory;
  using offline_sbs::worker_detail::validate_stream_inventory;
  const auto input = nlohmann::json::parse(R"({
    "streams":[{"index":1,"codec_name":"aac","codec_type":"audio","time_base":"1/48000"}],
    "packets":[
      {"stream_index":1,"pts":-1024,"dts":-1024,"duration":1024,
       "side_data_list":[{"side_data_type":"Skip Samples","skip_samples":1024,"discard_padding":0}]},
      {"stream_index":1,"pts":0,"dts":0,"duration":1024,
       "side_data_list":[{"side_data_type":"Skip Samples","skip_samples":0,"discard_padding":16}]}
    ]
  })");
  const auto source = parse_stream_inventory(input);
  EXPECT_NO_THROW(validate_stream_inventory(source, source, 0));

  auto output = input;
  output["packets"][0].erase("side_data_list");
  const auto lost = parse_stream_inventory(output);
  EXPECT_THROW(validate_stream_inventory(source, lost, 0), std::runtime_error);
  EXPECT_THROW(validate_stream_inventory(lost, source, 0), std::runtime_error);

  output = input;
  output["packets"][1]["side_data_list"][0]["discard_padding"] = 15;
  EXPECT_THROW(validate_stream_inventory(source, parse_stream_inventory(output), 1), std::runtime_error);

  // Both 1024/48000 second packets round to 21 ms in MKV. The existing time
  // tolerance permits the rounding but must never substitute for exact priming.
  output = input;
  output["streams"][0]["time_base"] = "1/1000";
  output["packets"][0]["pts"] = -21;
  output["packets"][0]["dts"] = -21;
  output["packets"][0]["duration"] = 21;
  output["packets"][1]["duration"] = 21;
  EXPECT_NO_THROW(validate_stream_inventory(source, parse_stream_inventory(output), 1));
  output["packets"][0]["side_data_list"][0]["skip_samples"] = 1023;
  EXPECT_THROW(validate_stream_inventory(source, parse_stream_inventory(output), 1), std::runtime_error);
  output["packets"][0].erase("side_data_list");
  EXPECT_THROW(validate_stream_inventory(source, parse_stream_inventory(output), 1), std::runtime_error);
}

TEST(OfflineSbsWorker, RejectsMalformedIncrementalPacketAndCleansProbe) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-bad-packet-probe-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << R"({"packets":[{"stream_index":1},42]})";
  }
  EXPECT_THROW(
    offline_sbs::parse_and_remove_ffprobe_packets_for_test(path, 2),
    std::runtime_error
  );
  EXPECT_FALSE(fs::exists(path));
}

TEST(OfflineSbsWorker, RequiresPacketsArrayAtTheTopLevel) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-missing-packet-array-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << R"({})";
  }
  EXPECT_THROW(
    offline_sbs::parse_and_remove_ffprobe_packets_for_test(path, 1),
    std::runtime_error
  );
  EXPECT_FALSE(fs::exists(path));
}

TEST(OfflineSbsWorker, RemovesMalformedStreamingProbeOnValidationFailure) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-bad-frame-probe-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << R"({"frames":[{"pts":0,"duration":1},42]})";
  }
  EXPECT_THROW(
    offline_sbs::parse_and_remove_ffprobe_frames_for_test(
      sdr_probe()["streams"][0],
      path
    ),
    std::runtime_error
  );
  EXPECT_FALSE(fs::exists(path));
}

TEST(OfflineSbsWorker, RequiresFramesArrayAtTheTopLevel) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-nested-frame-probe-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << R"({"wrapper":{"frames":[{"pts":0,"duration":1}]}})";
  }
  EXPECT_THROW(
    offline_sbs::parse_and_remove_ffprobe_frames_for_test(
      sdr_probe()["streams"][0],
      path
    ),
    std::runtime_error
  );
  EXPECT_FALSE(fs::exists(path));
}

TEST(OfflineSbsWorker, RejectsOversizedFrameBeforeRetainingItsDom) {
  const auto path =
    fs::temp_directory_path() /
    (
      "sunshine3d-oversized-frame-probe-" +
      std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()
      ) +
      ".json"
    );
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << R"({"frames":[{"pts":0,"duration":1,"padding":")";
    output << std::string(300ull * 1024ull, 'x');
    output << R"("}]})";
  }
  EXPECT_THROW(
    offline_sbs::parse_and_remove_ffprobe_frames_for_test(
      sdr_probe()["streams"][0],
      path
    ),
    std::runtime_error
  );
  EXPECT_FALSE(fs::exists(path));
}



TEST(OfflineSbsWorker, RejectsLossyProbeDimensionsBeforeConversion) {
  for (const auto &width : nlohmann::json::array({4294969216ull, -4294965376ll, 1920.5, "1920", true})) {
    auto probe = sdr_probe();
    probe["streams"][0]["width"] = width;
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe), std::runtime_error) << width;
    probe = sdr_probe();
    probe["frames"][1]["width"] = width;
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe), std::runtime_error) << width;
  }
}

TEST(OfflineSbsWorker, RejectsUnsignedTimestampOverflowButPreservesNegativePts) {
  auto probe = sdr_probe();
  probe["frames"][0]["pts"] = std::numeric_limits<std::uint64_t>::max();
  probe["frames"][0]["duration"] = 141;
  EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe), std::runtime_error);
  probe["frames"][0]["pts"] = "-1";
  EXPECT_EQ(offline_sbs::parse_ffprobe_contract(probe).first_pts(), -1);
}

TEST(OfflineSbsWorker, RequiresCompleteRotationAndRationalValues) {
  for (const auto &rotation : nlohmann::json::array({"0junk", "360deg", false, "nan", "+-0"})) {
    auto probe = sdr_probe();
    probe["streams"][0]["tags"]["rotate"] = rotation;
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe), std::runtime_error);
    probe = sdr_probe();
    probe["frames"][1]["side_data_list"] = nlohmann::json::array({{{"rotation", rotation}}});
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe), std::runtime_error);
  }
  auto probe = sdr_probe();
  probe["streams"][0]["tags"]["rotate"] = "+360.0";
  probe["streams"][0]["time_base"] = "2/2000";
  EXPECT_EQ(offline_sbs::parse_ffprobe_contract(probe).time_base.denominator, 1000);
  for (const auto *invalid : {"-1/-1000", "1/0", "1/1000x", "1/2/3", "/2", "1/"}) {
    probe["streams"][0]["time_base"] = invalid;
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe), std::runtime_error);
  }
}

TEST(OfflineSbsWorker, ReducesHdrFractionsWithoutSignedOverflow) {
  auto probe = pq_probe();
  auto &metadata = probe["streams"][0]["side_data_list"][0];
  metadata["red_x"] = "-9223372036854775808/-9223372036854775808";
  metadata["red_y"] = "2/-9223372036854775808";
  metadata["green_x"] = "0/-10";
  const auto media = offline_sbs::parse_ffprobe_contract(probe);
  EXPECT_EQ(media.mastering_display.at("red_x"), "1/1");
  EXPECT_EQ(media.mastering_display.at("red_y"), "-1/4611686018427387904");
  EXPECT_EQ(media.mastering_display.at("green_x"), "0/1");
}

TEST(OfflineSbsWorker, RejectsUnrepresentableDurationAndMalformedClock) {
  auto probe = sdr_probe();
  probe["frames"][2].erase("duration");
  auto &stream = probe["streams"][0];
  stream["duration"] = "1e300";
  EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe, false), std::runtime_error);
  stream.erase("duration");
  for (const auto *invalid : {"00:60:00", "00:00:0.140", "00:00:00.", "00:00:00.140x"}) {
    stream["tags"]["DURATION"] = invalid;
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(probe, false), std::runtime_error);
  }
  stream["tags"]["DURATION"] = "0:00:00.140";
  const auto media = offline_sbs::parse_ffprobe_contract(probe, false);
  EXPECT_EQ(media.frames.back().duration, 45);
}

TEST(OfflineSbsWorker, BoundsVariableFrameRateToOneOutputTick) {
  const auto media = offline_sbs::parse_ffprobe_contract(sdr_probe());
  ASSERT_EQ(media.frames.size(), 3u);
  EXPECT_EQ(media.frames[0].duration, 40);
  EXPECT_EQ(media.frames[1].duration, 55);
  EXPECT_EQ(media.frames[2].duration, 45);
  EXPECT_TRUE(media.variable_frame_rate());
  EXPECT_DOUBLE_EQ(media.duration_seconds(), 0.140);

  auto equivalent = media;
  equivalent.time_base = {1, 10000};
  for (auto &frame : equivalent.frames) {
    frame.pts *= 10;
    frame.duration *= 10;
  }
  EXPECT_NO_THROW(
    offline_sbs::validate_timeline_equivalence(media, equivalent)
  );
  equivalent.frames[1].pts += 1;
  EXPECT_NO_THROW(
    offline_sbs::validate_timeline_equivalence(media, equivalent)
  );
  equivalent.frames[1].pts += 1;
  EXPECT_THROW(
    offline_sbs::validate_timeline_equivalence(media, equivalent),
    std::runtime_error
  );
}

TEST(OfflineSbsWorker, ComparesCommonVideoTimeBasesAsExactRationals) {
  auto source = offline_sbs::parse_ffprobe_contract(sdr_probe());
  source.time_base = {1, 24000};
  source.frames = {
    {1, 0, 1001},
    {2, 1001, 1001},
    {3, 2002, 1001},
  };
  auto equivalent = source;
  equivalent.time_base = {1, 240000};
  for (auto &frame : equivalent.frames) {
    frame.pts *= 10;
    frame.duration *= 10;
  }
  EXPECT_NO_THROW(
    offline_sbs::validate_timeline_equivalence(source, equivalent)
  );
  equivalent.frames.back().duration += 2;
  EXPECT_THROW(
    offline_sbs::validate_timeline_equivalence(source, equivalent),
    std::runtime_error
  );
}

TEST(OfflineSbsWorker, ProvesTheEncodedPacketTimelineExactlyWithoutDecoding) {
  auto source = offline_sbs::parse_ffprobe_contract(sdr_probe());
  source.time_base = {1, 24000};
  source.frames = {
    {1, 0, 1001},
    {2, 1001, 1001},
    {3, 2002, 1001},
  };
  const auto validate = [&](const std::string &packets, const offline_sbs::rational_t time_base) {
    std::istringstream stream(packets);
    offline_sbs::validate_encoded_packet_timeline(source, time_base, stream);
  };
  // FFprobe on Windows ends lines with CRLF; fields after pts and duration are ignored.
  EXPECT_NO_THROW(validate("0,10010\r\n10010,10010\r\n20020,10010,extra\r\n", {1, 240000}));
  EXPECT_NO_THROW(validate("0,1001\n1001,1001\n2002,1001", {1, 24000}));
  // One tick of a finer time base hides inside Matroska's millisecond tolerance; not here.
  EXPECT_THROW(validate("0,10010\n10011,10010\n20020,10010\n", {1, 240000}), std::runtime_error);
  EXPECT_THROW(validate("0,10010\n10010,10010\n20020,10011\n", {1, 240000}), std::runtime_error);
  EXPECT_THROW(validate("0,1001\n1001,1001\n", {1, 24000}), std::runtime_error);
  EXPECT_THROW(validate("0,1001\n1001,1001\n2002,1001\n3003,1001\n", {1, 24000}), std::runtime_error);
  EXPECT_THROW(validate("0,1001\nN/A,1001\n2002,1001\n", {1, 24000}), std::runtime_error);
  EXPECT_THROW(validate("0,1001\n1001\n2002,1001\n", {1, 24000}), std::runtime_error);
  EXPECT_THROW(validate(std::string(5000, '1'), {1, 24000}), std::runtime_error);
}

TEST(OfflineSbsWorker, AcceptsStaticBt2020PqAndBuildsLinearScRgbDecode) {
  const auto spec = offline_sbs::parse_worker_spec(worker_spec_json());
  const auto media = offline_sbs::parse_ffprobe_contract(pq_probe());
  EXPECT_EQ(media.color, offline_sbs::media_color_e::hdr_pq);
  EXPECT_FALSE(media.mastering_display.is_null());
  EXPECT_FALSE(media.content_light_level.is_null());

  const auto command = offline_sbs::build_decoder_command(spec, media);
  std::string joined;
  for (const auto &argument : command) {
    joined += argument + ' ';
  }
  EXPECT_NE(joined.find("transferin=smpte2084"), std::string::npos);
  EXPECT_NE(joined.find("primaries=bt709"), std::string::npos);
  EXPECT_NE(joined.find("transfer=linear"), std::string::npos);
  EXPECT_NE(joined.find("npl=80"), std::string::npos);
  EXPECT_NE(joined.find("rawvideo"), std::string::npos);
}

TEST(OfflineSbsWorker, AcceptsStaticBt2020HlgAndBuildsLinearScRgbDecode) {
  const auto spec = offline_sbs::parse_worker_spec(worker_spec_json());
  const auto media = offline_sbs::parse_ffprobe_contract(hlg_probe());
  EXPECT_EQ(media.color, offline_sbs::media_color_e::hdr_hlg);
  EXPECT_FALSE(media.mastering_display.is_null());
  EXPECT_FALSE(media.content_light_level.is_null());

  const auto command = offline_sbs::build_decoder_command(spec, media);
  std::string joined;
  for (const auto &argument : command) {
    joined += argument + ' ';
  }
  EXPECT_NE(joined.find("transferin=arib-std-b67"), std::string::npos);
  EXPECT_NE(joined.find("primaries=bt709"), std::string::npos);
  EXPECT_NE(joined.find("transfer=linear"), std::string::npos);
  EXPECT_NE(joined.find("npl=80"), std::string::npos);
  EXPECT_NE(joined.find("rawvideo"), std::string::npos);
}

TEST(OfflineSbsWorker, HdrUsesAnExtraDecodeOnlyWhenThereIsMetadataToCarry) {
  const auto spec = offline_sbs::parse_worker_spec(worker_spec_json());
  for (const auto &probe : {pq_probe(), hlg_probe()}) {
    for (int mask = 0; mask < 4; ++mask) {
      auto input = probe;
      auto &side_data = input["streams"][0]["side_data_list"];
      if (!(mask & 2)) side_data.erase(1);
      if (!(mask & 1)) side_data.erase(0);
      const auto media = offline_sbs::parse_ffprobe_contract(input);
      const auto [graph, command] = offline_sbs::whole_clip_encode_plan_for_test(spec, media, 3840, 1080);
      EXPECT_EQ(std::count(command.begin(), command.end(), "-i"), mask ? 2 : 1);
      EXPECT_TRUE(contains_argument_pair(command, "-i", "pipe:0"));
      EXPECT_TRUE(contains_argument_pair(command, "-pixel_format", "gbrpf32le"));
      EXPECT_TRUE(contains_argument_pair(command, "-pix_fmt", "p010le"));
      EXPECT_NE(graph.find("setsar=1/1"), std::string::npos);
      EXPECT_NE(graph.find("transfer=" + media.color_transfer), std::string::npos);
      EXPECT_NE(graph.find("format=p010le"), std::string::npos);
      EXPECT_EQ(graph.contains("blend="), mask != 0);
      EXPECT_EQ(graph.contains("[1:v:0]"), mask != 0);
      if (!mask) {
        EXPECT_TRUE(graph.starts_with("[0:v:0]settb=expr=1/1000,setpts="));
        EXPECT_TRUE(contains_argument_pair(command, "-bsf:v",
          "setts=duration=if(eq(N\\,2)\\,45\\,NEXT_PTS-PTS)"));
      }
    }
  }
}

TEST(OfflineSbsWorker, RejectsRotationDynamicHdrAndAmbiguousTenBitSdr) {
  auto rotated = sdr_probe();
  rotated["streams"][0]["tags"] = {{"rotate", "90"}};
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(rotated),
    std::runtime_error
  );

  auto dynamic = pq_probe();
  dynamic["frames"][2]["side_data_list"] = nlohmann::json::array({
    {
      {"side_data_type", "HDR Dynamic Metadata SMPTE2094-40 (HDR10+)"},
    },
  });
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(dynamic),
    std::runtime_error
  );

  auto ambiguous = sdr_probe();
  ambiguous["streams"][0]["pix_fmt"] = "yuv420p10le";
  ambiguous["frames"][0]["pix_fmt"] = "yuv420p10le";
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(ambiguous),
    std::runtime_error
  );

  for (const std::string alpha_format : {"rgba", "yuva420p", "gbrap"}) {
    auto alpha = sdr_probe();
    alpha["streams"][0]["pix_fmt"] = alpha_format;
    alpha["frames"][0]["pix_fmt"] = alpha_format;
    EXPECT_THROW(
      offline_sbs::parse_ffprobe_contract(alpha),
      std::runtime_error
    ) << alpha_format;
  }

  auto dolby_vision = pq_probe();
  dolby_vision["streams"][0]["codec_tag_string"] = "dvh1";
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(dolby_vision),
    std::runtime_error
  );

  auto anamorphic = sdr_probe();
  anamorphic["streams"][0]["sample_aspect_ratio"] = "4:3";
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(anamorphic),
    std::runtime_error
  );

  auto interlaced = sdr_probe();
  interlaced["frames"][1]["interlaced_frame"] = 1;
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(interlaced),
    std::runtime_error
  );
}

TEST(OfflineSbsWorker, AuditsDroppedEncoderSeiButRejectsSemanticSideData) {
  auto encoder_sei = sdr_probe();
  encoder_sei["frames"][0]["side_data_list"] = nlohmann::json::array({
    {
      {"side_data_type", "H.264 User Data Unregistered SEI message"},
    },
  });
  const auto media =
    offline_sbs::parse_ffprobe_contract(encoder_sei);
  ASSERT_EQ(media.dropped_nonsemantic_side_data_types.size(), 1u);
  EXPECT_EQ(
    media.dropped_nonsemantic_side_data_types.front(),
    "H.264 User Data Unregistered SEI message"
  );

  auto captions = sdr_probe();
  captions["frames"][0]["side_data_list"] = nlohmann::json::array({
    {
      {"side_data_type", "A53 Closed Captions"},
    },
  });
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(captions),
    std::runtime_error
  );
}

TEST(OfflineSbsMediaTools, RealContainerTimestampsAndUndeterminedLanguageRoundTrip) {
  namespace worker = offline_sbs::worker_detail;
  const auto *tools = _wgetenv(L"SUNSHINE_TEST_OFFLINE_MEDIA_DIR");
  if (!tools || !*tools) GTEST_SKIP() << "Set SUNSHINE_TEST_OFFLINE_MEDIA_DIR to the approved FFmpeg directory";
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = fs::temp_directory_path() / ("sunshine-probe-" + std::to_string(nonce));
  ASSERT_TRUE(fs::create_directory(root));
  auto cleanup = util::fail_guard([&] {
    std::error_code ec;
    fs::remove_all(root, ec);
  });
  auto spec = offline_sbs::parse_worker_spec(worker_spec_json());
  spec.sunshine_executable = root / "sunshine.exe";
  spec.ffprobe_executable = fs::path(tools) / "ffprobe.exe";
  spec.ffmpeg_executable = fs::path(tools) / "ffmpeg.exe";
  const auto ffmpeg = worker::path_utf8(spec.ffmpeg_executable);
  const auto probe = [&](const fs::path &path) {
    return worker::probe_media(spec, path, root / "source.json", root / "probe.log", true);
  };
  for (const auto *rate : {"24000/1001", "24", "25", "30000/1001", "30", "60000/1001", "60"}) {
    SCOPED_TRACE(rate);
    worker::run_logged({ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
                        std::string("testsrc2=size=96x64:rate=") + rate, "-frames:v", "12",
                        "-c:v", "mpeg4", "-threads", "1", "-bf", "2", "sample.mkv"}, root, root / "encode.log");
    const auto media = probe(root / "sample.mkv");
    ASSERT_EQ(media.frames.size(), 12u);
    for (std::size_t i = 1; i < media.frames.size(); ++i) {
      EXPECT_EQ(media.frames[i - 1].pts + media.frames[i - 1].duration, media.frames[i].pts);
    }
  }
  worker::run_logged({ffmpeg, "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                      "testsrc2=size=96x64:rate=25", "-frames:v", "12", "-c:v", "mpeg4",
                      "-threads", "1", "-bf", "2", "input.mp4"}, root, root / "mp4.log");
  EXPECT_EQ(probe(root / "input.mp4").frames.size(), 12u);
  worker::run_logged({ffmpeg, "-nostdin", "-v", "error", "-i", "input.mp4", "-map_metadata", "-1",
                      "-c", "copy", "-metadata:s:v:0", "language=und", "-metadata:s:v:0", "handler_name=VideoHandler",
                      "-disposition:v:0", "default", "output.mkv"}, root, root / "mux.log");
  const auto inventory = [&](const char *name) {
    return worker::probe_stream_inventory(spec, root / name, root / "inventory.json", root / "inventory.log");
  };
  const auto input = inventory("input.mp4");
  ASSERT_EQ(input.streams.at(0).tags.at("language"), "und");
  const auto output = inventory("output.mkv");
  ASSERT_TRUE(output.matroska);
  EXPECT_NO_THROW(worker::validate_stream_inventory(input, output, 1));
  if (const auto *example = _wgetenv(L"SUNSHINE_TEST_REORDERED_MOV")) {
    EXPECT_GT(probe(example).frames.size(), 1u);
  }
}

TEST(OfflineSbsWorker, RestoresFractionalMatroskaIntervalsOnlyWhenTheRateExplainsThem) {
  // FFmpeg 8.1.2 Matroska, millisecond timestamps and truncated DefaultDuration.
  struct example_t {
    const char *rate;
    std::array<int, 4> pts;
    int duration;
  };
  for (const example_t &example : {
         example_t {"24000/1001", {0, 42, 83, 125}, 41},
         example_t {"24/1", {0, 42, 83, 125}, 41},
         example_t {"25/1", {0, 40, 80, 120}, 40},
         example_t {"30000/1001", {0, 33, 67, 100}, 33},
         example_t {"30/1", {0, 33, 67, 100}, 33},
         example_t {"60000/1001", {0, 17, 33, 50}, 16},
         example_t {"60/1", {0, 17, 33, 50}, 16},
       }) {
    SCOPED_TRACE(example.rate);
    auto input = sdr_probe();
    input["format"]["format_name"] = "matroska,webm";
    input["streams"][0]["avg_frame_rate"] = example.rate;
    input["frames"] = nlohmann::json::array();
    for (int pts : example.pts) {
      input["frames"].push_back({{"pts", pts + 100}, {"duration", example.duration}});
    }
    const auto media = offline_sbs::parse_ffprobe_contract(input);
    ASSERT_EQ(media.frames.size(), example.pts.size());
    for (std::size_t index = 0; index < example.pts.size() - 1; ++index) {
      EXPECT_EQ(media.frames[index].pts, example.pts[index] + 100);
      EXPECT_EQ(media.frames[index].duration, example.pts[index + 1] - example.pts[index]);
    }
    EXPECT_EQ(media.frames.back().duration, example.duration);
    auto gap = input;
    gap["frames"].erase(1);
    EXPECT_THROW(offline_sbs::parse_ffprobe_contract(gap), std::runtime_error);
    if (example.duration != 40) {
      input["format"]["format_name"] = "mov,mp4,m4a,3gp,3g2,mj2";
      EXPECT_THROW(offline_sbs::parse_ffprobe_contract(input), std::runtime_error);
    }
  }
}

TEST(OfflineSbsWorker, ReorderedMovRequiresCompleteDtsAndPresentationEvidence) {
  auto input = sdr_probe();
  input["format"]["format_name"] = "mov,mp4,m4a,3gp,3g2,mj2";
  input["streams"][0].update({{"has_b_frames", 1}, {"start_pts", 0}, {"duration_ts", 79}});
  input.erase("frames");
  input["packets_and_frames"] = nlohmann::json::parse(R"([
    {"type":"packet","pts":0, "dts":-20,"duration":20},
    {"type":"packet","pts":40,"dts":0,  "duration":20},
    {"type":"frame", "pts":0,           "duration":20},
    {"type":"packet","pts":20,"dts":20, "duration":19},
    {"type":"frame", "pts":20,          "duration":19},
    {"type":"packet","pts":59,"dts":39, "duration":20},
    {"type":"frame", "pts":40,          "duration":20},
    {"type":"frame", "pts":59,          "duration":20}
  ])");
  const auto media = offline_sbs::parse_ffprobe_contract(input);
  ASSERT_EQ(media.frames.size(), 4u);
  EXPECT_EQ(media.frames[1].duration, 20);
  EXPECT_EQ(media.frames[2].duration, 19);
  EXPECT_EQ(media.end_pts_exclusive(), 79);
  auto broken = input;
  broken["packets_and_frames"][3]["dts"] = 21;
  EXPECT_THROW(offline_sbs::parse_ffprobe_contract(broken), std::runtime_error);
  broken = input;
  broken["streams"][0]["duration_ts"] = 80;
  EXPECT_THROW(offline_sbs::parse_ffprobe_contract(broken), std::runtime_error);
  broken = input;
  broken["packets_and_frames"][3]["pts"] = 21;
  broken["packets_and_frames"][4]["pts"] = 21;
  EXPECT_THROW(offline_sbs::parse_ffprobe_contract(broken), std::runtime_error);
  // Edit-list padding on the last packet in decode order, not display order.
  auto &items = input["packets_and_frames"];
  items[3] = {{"type", "packet"}, {"pts", 59}, {"dts", 20}, {"duration", 20}};
  items[5] = {{"type", "packet"}, {"pts", 20}, {"dts", 40}, {"duration", 39}};
  items[4]["duration"] = 39;
  std::swap(items[4], items[5]);
  EXPECT_NO_THROW(offline_sbs::parse_ffprobe_contract(input));
  items[4]["duration"] = 38;
  items[5]["duration"] = 38;
  EXPECT_THROW(offline_sbs::parse_ffprobe_contract(input), std::runtime_error);
}

TEST(OfflineSbsWorker, RejectsTimelineGapsAndMissingFinalDuration) {
  auto gap = sdr_probe();
  gap["frames"][0]["duration"] = 39;
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(gap),
    std::runtime_error
  );

  auto missing = sdr_probe();
  missing["frames"][2].erase("duration");
  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(missing),
    std::runtime_error
  );
  missing["streams"][0]["tags"] = {
    {"DURATION", "00:00:00.140000000"},
  };
  const auto encoded = offline_sbs::parse_ffprobe_contract(missing, false);
  ASSERT_EQ(encoded.frames.size(), 3u);
  EXPECT_EQ(encoded.frames.back().duration, 45);
}

TEST(OfflineSbsWorker, ValidatesReportedOutputFrameDurations) {
  const auto source = offline_sbs::parse_ffprobe_contract(sdr_probe());
  auto output_probe = sdr_probe();
  output_probe["frames"][1]["duration"] = 40;

  const auto output =
    offline_sbs::parse_ffprobe_contract(output_probe, false);
  ASSERT_EQ(output.frames.size(), source.frames.size());
  EXPECT_EQ(output.frames[1].duration, 40);
  EXPECT_THROW(
    offline_sbs::validate_timeline_equivalence(source, output),
    std::runtime_error
  );
}

TEST(OfflineSbsWorker, RejectsPresentationSpansLargerThanInt64) {
  auto extreme = sdr_probe();
  constexpr auto first = std::numeric_limits<std::int64_t>::min() + 100;
  constexpr std::int64_t middle = 0;
  constexpr auto last = std::numeric_limits<std::int64_t>::max() - 100;
  extreme["frames"][0]["pts"] = first;
  extreme["frames"][0]["duration"] = -first;
  extreme["frames"][1]["pts"] = middle;
  extreme["frames"][1]["duration"] = last;
  extreme["frames"][2]["pts"] = last;
  extreme["frames"][2]["duration"] = 45;

  EXPECT_THROW(
    offline_sbs::parse_ffprobe_contract(extreme),
    std::runtime_error
  );
}

TEST(OfflineSbsWorker, RejectsInexactAvexprRunIntermediates) {
  auto media = offline_sbs::parse_ffprobe_contract(sdr_probe());
  constexpr std::int64_t step = 4503599627370496ll;
  media.frames = {
    {1, -9007199254740990ll, step},
    {2, -4503599627370494ll, step},
    {3, 2, step},
  };
  EXPECT_THROW(
    offline_sbs::validate_avexpr_timeline_exactness(media),
    std::runtime_error
  );

  media.frames.pop_back();
  EXPECT_NO_THROW(
    offline_sbs::validate_avexpr_timeline_exactness(media)
  );
}

TEST(OfflineSbsWorker, SelectsLowestCompatibleDefinedAv1Level) {
  auto media = offline_sbs::parse_ffprobe_contract(sdr_probe());

  // Packed 3840x1080 at the fixture's fastest 25 FPS interval needs level 5.0.
  EXPECT_EQ(offline_sbs::select_av1_level(media, 3840, 1080), "5.0");

  // The smoke's packed 2560x720 frame occupies a 2560x768 coded raster, whose
  // 1,966,080 samples require level 4.0 even at the fixture's low frame rate.
  media.time_base = {1, 8};
  media.frames = {{1, 0, 1}};
  EXPECT_EQ(offline_sbs::select_av1_level(media, 2560, 720), "4.0");

  // Small clips retain a low decoder requirement instead of being over-declared 6.x.
  EXPECT_EQ(offline_sbs::select_av1_level(media, 640, 180), "2.0");

  // NVENC codes 180 visible lines in a 192-line AV1 superblock raster. At
  // 36 FPS that exactly fits level 2.0; one additional frame per second
  // requires 2.1 and is rejected by NVENC if declared as 2.0.
  media.time_base = {1, 36};
  EXPECT_EQ(offline_sbs::select_av1_level(media, 640, 180), "2.0");
  media.time_base = {1, 37};
  EXPECT_EQ(offline_sbs::select_av1_level(media, 640, 180), "2.1");

  // A packed 4K source at 90 FPS exceeds 6.0 display rate but fits defined 6.1.
  media.time_base = {1, 90000};
  media.frames = {{1, 0, 1000}, {2, 1000, 1000}};
  EXPECT_EQ(offline_sbs::select_av1_level(media, 7680, 2160), "6.1");
}

TEST(OfflineSbsWorker, WiresDefinedAv1LevelOnlyIntoAv1Encoder) {
  auto av1_json = worker_spec_json();
  av1_json["codec"] = "av1_nvenc";
  const auto av1 = offline_sbs::parse_worker_spec(av1_json);
  const auto media = offline_sbs::parse_ffprobe_contract(hlg_probe());
  const auto av1_arguments =
    offline_sbs::build_codec_arguments(av1, media, true, 3840, 1080);

  EXPECT_TRUE(contains_argument_pair(av1_arguments, "-c:v", "av1_nvenc"));
  EXPECT_TRUE(contains_argument_pair(av1_arguments, "-level", "5.0"));
  EXPECT_TRUE(contains_argument_pair(av1_arguments, "-extra_sei", "1"));

  const auto hevc = offline_sbs::parse_worker_spec(worker_spec_json());
  const auto hevc_arguments =
    offline_sbs::build_codec_arguments(hevc, media, true, 3840, 1080);
  EXPECT_TRUE(contains_argument_pair(hevc_arguments, "-c:v", "hevc_nvenc"));
  EXPECT_EQ(
    std::find(hevc_arguments.begin(), hevc_arguments.end(), "-level"),
    hevc_arguments.end()
  );
}

TEST(OfflineSbsWorker, RejectsAv1OutputBeyondDefinedLevelSixThree) {
  auto media = offline_sbs::parse_ffprobe_contract(sdr_probe());
  media.time_base = {1, 1000};
  media.frames = {{1, 0, 1}};

  EXPECT_THROW(
    offline_sbs::select_av1_level(media, 16384, 8704),
    std::runtime_error
  );

  media.frames.front().duration = 0;
  EXPECT_THROW(
    offline_sbs::select_av1_level(media, 640, 180),
    std::runtime_error
  );
}

TEST(OfflineSbsWorker, RejectsWindowsCommandLinesBeforeCreateProcess) {
  EXPECT_NO_THROW(
    offline_sbs::validate_windows_command_line_capacity_for_test({
      "ffmpeg.exe",
      "-metadata",
      "title=short",
      "output.mkv",
    })
  );
  try {
    offline_sbs::validate_windows_command_line_capacity_for_test({
      "ffmpeg.exe",
      "-metadata",
      "comment=" + std::string(40000, 'x'),
      "output.mkv",
    });
    FAIL() << "Overlong CreateProcess command was accepted";
  } catch (const std::runtime_error &exception) {
    EXPECT_STREQ(
      exception.what(),
      "test command exceeds the Windows command-line limit"
    );
  }
}
