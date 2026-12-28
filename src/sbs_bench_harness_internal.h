/**
 * @file src/sbs_bench_harness_internal.h
 * @brief What the harness's frame loop shares with Convert Video's native pass.
 *
 * `run_core` is one engine with two callers: the `--sbs-bench` command line and
 * `offline_sbs::run_native_pass` (src/offline_sbs_pipeline.cpp). Only those two and the harness's
 * own test include this.
 */
#pragma once

// standard includes
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// local includes
#include "offline_sbs_wire_contract.h"
#include "stereo_depth.h"

namespace offline_sbs {
  struct raw_frame_transport;
}

namespace sbs_bench {

  enum class artifact_mode_e {
    evaluation,
    adaptive,
    conversion,
  };

  struct opts {
    std::string frames, out, observation_timeline;
    // The CLI always evaluates; the native pass selects adaptive or conversion artifacts.
    artifact_mode_e artifacts = artifact_mode_e::evaluation;
    // Set only by the native pass: its frames arrive through the worker's raw memory transport.
    bool follow = false;
    // Maintained replay of the live estimator's device-owned infer/reuse branch. The shared
    // transaction policy is production code; only unavailable DDup/window/cadence admission is
    // replaced by the ordered offline corpus. run_adaptive_replay.py owns its A/B gate.
    bool device_conditional_replay = false;
    // Force-infer oracle for the same private replay evidence contract. This is intentionally
    // separate from ordinary run_eval output so adaptive diagnostics cannot silently expand the
    // formal evaluator contract.
    bool device_conditional_replay_control = false;
    // Draws every picture a second time with its letters, checks it against the scene without
    // them and keeps what both were made from. The ordinary pictures stay the scene alone.
    bool text_mask_qualification = false;
    bool text_groups = false;  // With the qualification: also the grid that found the texts.
    std::string follow_format;  // bgra8 or gbrpf32le, the raw transport's source format
    std::size_t follow_count = 0;  // the raw transport's exact source frame count
    stereo_depth::setting_t depth;  // The evaluator's own choice; Convert Video keeps the default.
    int max_width = 0;  // 0 -> use config max_encode_width
    int limit = 0;  // 0 -> all
    int output_every = 1;  // process every input for temporal state; dump only every Nth
    // Worker-owned safety cap for Convert Video. Zero for every other run.
    std::uint64_t transient_raster_hard_cap_bytes = 0;
  };

  /** Reports the first rejected combination to the log. */
  bool validate_opts(const opts &o);

  // What the in-process pass hands its worker: the frames it consumed and, on success, its
  // validated whole-clip contract.
  struct native_pass_output_t {
    std::uint64_t source = 0;
    std::uint64_t adaptive = 0;
    std::uint64_t sbs = 0;
    std::optional<offline_sbs::wire::whole_clip_contract_t> contract;
  };

  /**
   * The shared frame loop. A null transport reads the frame directory; the native pass passes
   * both its transport and its output.
   */
  int run_core(
    opts o,
    offline_sbs::raw_frame_transport *transport,
    native_pass_output_t *native_output
  );
}  // namespace sbs_bench
