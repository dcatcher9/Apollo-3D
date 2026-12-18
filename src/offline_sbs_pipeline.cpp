/**
 * @file src/offline_sbs_pipeline.cpp
 * @brief Convert Video's native pass: the product entry to the shared causal SBS frame loop.
 *
 * Maps the worker's typed settings onto the frame loop the evaluation harness also runs
 * (`sbs_bench::run_core`) and publishes the pass's terminal state to the worker.
 */
#include "offline_sbs_runner.h"

// standard includes
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <string>
#include <utility>

// local includes
#include "offline_frame_transport.h"
#include "offline_sbs_wire_contract.h"
#include "sbs_bench_harness_internal.h"

namespace sbs_bench {

  namespace {

    constexpr std::uint64_t follow_max_sequence = 9999999999ull;

  }  // namespace

  static int run_native_pass_impl(
    const offline_sbs::native_pass_settings &settings,
    offline_sbs::raw_frame_transport &transport,
    offline_sbs::wire::whole_clip_contract_t &contract
  ) {
    native_pass_output_t output;
    offline_sbs::completion_terminal_t terminal;
    int code = 2;
    try {
      const bool converting = settings.operation == offline_sbs::native_pass_operation::convert;
      const bool analyzing = settings.operation == offline_sbs::native_pass_operation::analyze;
      const bool operation_unsupported = !converting && !analyzing;
      const bool source_format_unsupported = settings.source_format != offline_sbs::raw_pixel_format::bgra8 && settings.source_format != offline_sbs::raw_pixel_format::gbrpf32le;
      const bool path_missing = settings.source_identity_directory.empty() || settings.transient_output_directory.empty() || settings.observation_timeline.empty();
      const bool frame_count_out_of_range = settings.frame_count == 0 || settings.frame_count > follow_max_sequence || settings.frame_count > std::numeric_limits<std::size_t>::max();
      const bool raster_cap_mismatch = settings.transient_raster_hard_cap_bytes == 0 || settings.transient_raster_hard_cap_bytes != transport.byte_limit;
      if (operation_unsupported || source_format_unsupported || path_missing || frame_count_out_of_range || raster_cap_mismatch) {
        terminal.error = "invalid native pass settings";
      } else {
        opts o;
        o.frames = settings.source_identity_directory;
        o.out = settings.transient_output_directory;
        o.observation_timeline = settings.observation_timeline;
        o.follow = true;
        o.follow_count = static_cast<std::size_t>(settings.frame_count);
        o.follow_format = settings.source_format == offline_sbs::raw_pixel_format::bgra8 ?
                            "bgra8" :
                            "gbrpf32le";
        o.artifacts = converting ? artifact_mode_e::conversion : artifact_mode_e::adaptive;
        // Analyze Only keeps the historical zero option; its raw source transport and worker
        // retain the mandatory source raster cap. Conversion also preflights packed readback.
        o.transient_raster_hard_cap_bytes =
          converting ? settings.transient_raster_hard_cap_bytes : 0;
        // All replay, diagnostic and research selectors remain inaccessible to this entry.
        if (validate_opts(o)) {
          code = run_core(std::move(o), &transport, &output);
        }
        if (code == 0 && !output.contract) {
          terminal.error = "native pass completed without its whole-clip contract";
          code = 8;
        }
      }
    } catch (const std::exception &exception) {
      terminal.error = exception.what();
      code = 10;
    } catch (...) {
      terminal.error = "unknown native pass failure";
      code = 10;
    }
    terminal.exit_code = code;
    terminal.source_frame_count = output.source;
    terminal.adaptive_frame_count = output.adaptive;
    terminal.sbs_frame_count = output.sbs;
    if (code != 0 && terminal.error.empty()) {
      terminal.error = "native pass failed with exit code " + std::to_string(code);
    }
    if (terminal.error.size() > 1024) {
      terminal.error.resize(1024);
    }
    try {
      transport.completion.finish(std::move(terminal));
    } catch (...) {
      code = 10;
      try {
        offline_sbs::completion_terminal_t failure;
        failure.exit_code = code;
        failure.source_frame_count = output.source;
        failure.adaptive_frame_count = output.adaptive;
        failure.sbs_frame_count = output.sbs;
        failure.error = "native completion publication failed";
        transport.completion.finish(std::move(failure));
      } catch (...) {
        transport.cancel();
      }
    }
    if (code != 0) {
      // Keep the sticky failure terminal readable while releasing blocked pixel transfers.
      transport.source.cancel();
      transport.sbs.cancel();
    } else {
      contract = std::move(*output.contract);
    }
    return code;
  }

}  // namespace sbs_bench

namespace offline_sbs {
  int run_native_pass(
    const native_pass_settings &settings,
    raw_frame_transport &transport,
    wire::whole_clip_contract_t &contract
  ) {
    return sbs_bench::run_native_pass_impl(settings, transport, contract);
  }
}  // namespace offline_sbs
