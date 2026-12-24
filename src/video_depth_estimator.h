/**
 * @file src/video_depth_estimator.h
 * @brief Host 3D depth estimator: TensorRT depth and text mask inference with D3D11 interop.
 */
#pragma once

#include "config.h"
#include "host_sbs/adaptive_submission.h"
#include "host_sbs/conversion_work.h"
#include "host_sbs/gpu_completion_receipt.h"
#include "host_sbs/resolution.h"
#include "host_sbs/telemetry_perf.h"
#ifdef SUNSHINE_TESTS
  #include "host_sbs/joined_completion_test_gate.h"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <wrl/client.h>

namespace models {
  namespace host_sbs_subtitle_publication {
    struct views_t;
  }

  /** Immutable identity of the exact model bytes behind raw depth.
   *
   * preprocess_profile is populated only when the complete model name/URL/SHA identity resolves
   * to a calibrated coordinate-v2 entry and the runtime RGB-to-NCHW source closure has the exact
   * calibrated digest. An empty profile is explicitly uncalibrated rather than an inferred match
   * by registry position.
   */
  struct raw_model_provenance_t {
    std::string depth_model;
    std::string depth_model_url;
    std::string onnx_sha256;
    std::string preprocess_profile;
    std::string preprocess_source_closure_sha256;
  };

  /** Immutable identity of the required fused runtime containing the raw DAV2 producer.
   *
   * Raw DAV2 calibration remains owned by raw_model_provenance_t.  This record deliberately
   * describes only the separately authenticated composite ONNX/engine artifact loaded from
   * local assets, so a diagnostic consumer cannot mistake the wrapper hash for DAV2 provenance.
   */
  struct composite_depth_runtime_provenance_t {
    std::string model;
    std::string onnx_sha256;
    std::string embedded_dav2_onnx_sha256;
    std::string zipdepth_checkpoint_sha256;
    std::string guidance_preprocess_source_closure_sha256;
    std::string engine_recipe;
    std::string engine_artifact;
    std::string active_engine_manifest;

    bool operator==(const composite_depth_runtime_provenance_t &) const = default;
  };

  /** Immutable identity of the complete producer closure behind a Host SBS parallax result. */
  struct parallax_v2_shader_provenance_t {
    std::uint32_t source_closure_schema = 0;
    std::uint32_t source_compile_flags = 0;
    std::uint32_t source_macro_count = 0;
    std::string source_closure_sha256;
  };

  /** Immutable identity of the optional diagnostic completion-ring shader. */
  struct host_sbs_gpu_trace_provenance_t {
    std::uint32_t source_closure_schema = 0;
    std::uint32_t source_compile_flags = 0;
    std::uint32_t source_macro_count = 0;
    std::string source_closure_sha256;
  };

  inline bool parallax_v2_shader_provenance_matches_current_contract(
    const parallax_v2_shader_provenance_t &identity
  ) noexcept {
    return identity.source_closure_schema ==
             depth_coordinate_v2::shader_source_closure_schema &&
           identity.source_compile_flags ==
             depth_coordinate_v2::shader_source_compile_flags &&
           identity.source_macro_count == depth_coordinate_v2::shader_source_macro_count &&
           identity.source_closure_sha256 ==
             depth_coordinate_v2::shader_source_closure_sha256;
  }

  namespace detail {

    /** Failure phase for a context that has already completed its startup warmup.
     *
     * Pre-enqueue interop and binding failures do not mutate asynchronous TensorRT execution
     * state, so the context remains reusable by a later estimator. Once execution may have
     * started, or teardown cannot prove the stream clean, the MinGW/MSVC ABI prevents destroying
     * the context and it must instead be quarantined.
     */
    enum class warmed_execution_context_failure_e : std::uint8_t {
      pre_enqueue_interop_or_binding,
      asynchronous_execution_or_query,
      unsafe_teardown,
    };

    constexpr bool warmed_execution_context_requires_quarantine(
      const warmed_execution_context_failure_e failure
    ) noexcept {
      return failure !=
             warmed_execution_context_failure_e::pre_enqueue_interop_or_binding;
    }

    class warmed_execution_context_health_t {
    public:
      constexpr void observe(
        const warmed_execution_context_failure_e failure
      ) noexcept {
        poisoned_ = poisoned_ ||
                    warmed_execution_context_requires_quarantine(failure);
      }

      constexpr bool poisoned() const noexcept {
        return poisoned_;
      }

    private:
      bool poisoned_ = false;
    };

    /** Conservative ownership response for a CUDA API failure around the joined root stream.
     *
     * Required interop/binding operations always fail the estimator terminally. Optional timing
     * instrumentation may be ignored only before the first asynchronous inference submission.
     * After any private bootstrap or joined-root launch, CUDA is allowed to surface an earlier
     * asynchronous failure through a later map, pointer, event, or query call, so the depth context
     * is quarantined; text mask is quarantined once it has ever been submitted or armed in that stream
     * lifetime.
     */
    struct joined_cuda_failure_policy_t {
      bool terminal = false;
      bool quarantine_depth = false;
      bool quarantine_text_mask = false;

      bool operator==(const joined_cuda_failure_policy_t &) const = default;
    };

    [[nodiscard]] constexpr joined_cuda_failure_policy_t joined_cuda_failure_policy(
      const bool required_operation,
      const bool async_work_ever_submitted,
      const bool text_mask_ever_submitted_or_armed
    ) noexcept {
      return {
        .terminal = required_operation || async_work_ever_submitted,
        .quarantine_depth = async_work_ever_submitted,
        .quarantine_text_mask = async_work_ever_submitted && text_mask_ever_submitted_or_armed,
      };
    }

    /** Normalized result of a nonblocking asynchronous-stream query.
     *
     * Keeping CUDA's numeric result codes out of the policy makes the exact-frame joined-root
     * query independently testable. Any query failure is context-wide because CUDA may surface an
     * earlier asynchronous child or root launch error through this later stream operation.
     */
    enum class async_stream_readiness_e : std::uint8_t {
      ready,
      busy,
      failed,
    };

    /** Bounded teardown action for one nonblocking stream-query observation. */
    enum class teardown_quiescence_action_e : std::uint8_t {
      release_operands,
      retry_query,
      retain_operands,
    };

    [[nodiscard]] constexpr teardown_quiescence_action_e teardown_quiescence_action(
      const async_stream_readiness_e readiness,
      const bool deadline_remaining
    ) noexcept {
      if (readiness == async_stream_readiness_e::ready) {
        return teardown_quiescence_action_e::release_operands;
      }
      if (readiness == async_stream_readiness_e::busy && deadline_remaining) {
        return teardown_quiescence_action_e::retry_query;
      }
      return teardown_quiescence_action_e::retain_operands;
    }

    /** A raw CUDA teardown handle may be forgotten only when absent or positively destroyed. */
    [[nodiscard]] constexpr bool teardown_cuda_handle_may_be_forgotten(
      const bool handle_present,
      const bool destroy_api_available,
      const bool destroy_succeeded
    ) noexcept {
      return !handle_present || (destroy_api_available && destroy_succeeded);
    }

    /** A poisoned conditional-bridge failure inherits every prior optional-stream participant. */
    [[nodiscard]] constexpr bool bridge_failure_quarantines_text_mask(
      const bool poison_execution_context,
      const bool text_mask_ever_submitted_or_armed
    ) noexcept {
      return poison_execution_context && text_mask_ever_submitted_or_armed;
    }

    /** Once a CUDA teardown chain fails, later successes cannot make further releases safe. */
    [[nodiscard]] constexpr bool cuda_teardown_chain_may_continue(
      const bool chain_was_clean,
      const bool operation_succeeded
    ) noexcept {
      return chain_was_clean && operation_succeeded;
    }

    /** Whether CUDA operands may be released after a possible asynchronous submission.
     *
     * enqueueV3(false) does not prove that no work was partially submitted. Once submission was
     * attempted, only an available synchronize operation that returns success proves the stream
     * quiescent enough to free captured operands or destroy its stream.
     */
    constexpr bool asynchronous_operands_may_be_released(
      const bool submission_attempted,
      const bool synchronize_available,
      const async_stream_readiness_e synchronize_result
    ) noexcept {
      return !submission_attempted ||
             (synchronize_available && synchronize_result == async_stream_readiness_e::ready);
    }

    class execution_context_accounting_t {
    public:
      constexpr std::size_t allocated() const noexcept {
        return usable_ + quarantined_;
      }

      constexpr std::size_t usable() const noexcept {
        return usable_;
      }

      constexpr std::size_t warmed() const noexcept {
        return warmed_;
      }

      constexpr std::size_t quarantined() const noexcept {
        return quarantined_;
      }

      constexpr bool reserve(const std::size_t limit) noexcept {
        if (allocated() >= limit) {
          return false;
        }
        ++usable_;
        return true;
      }

      constexpr void release_reservation() noexcept {
        if (usable_ > 0u) {
          --usable_;
        }
      }

      constexpr void mark_warmed() noexcept {
        ++warmed_;
      }

      constexpr void quarantine(const bool was_warmed) noexcept {
        release_reservation();
        if (was_warmed && warmed_ > 0u) {
          --warmed_;
        }
        ++quarantined_;
      }

      constexpr void detach_pooled(const std::size_t pooled_count) noexcept {
        quarantined_ += pooled_count;
        usable_ = 0u;
        warmed_ = 0u;
      }

    private:
      std::size_t usable_ = 0u;
      std::size_t warmed_ = 0u;
      std::size_t quarantined_ = 0u;
    };

    struct cuda_graph_signature_t {
      std::uint64_t input = 0u;
      std::uint64_t output = 0u;
      int width = 0;
      int height = 0;
      std::uint32_t optimization_profile = 0u;

      constexpr bool operator==(const cuda_graph_signature_t &) const noexcept = default;
    };

    /** The production depth runtime exists only when its frozen composite asset authenticates. */
    [[nodiscard]] constexpr bool composite_depth_asset_is_authenticated(
      const bool present,
      const bool regular_file,
      const bool sha256_matches
    ) noexcept {
      return present && regular_file && sha256_matches;
    }

    /** TensorRT 11.2 may require a 512-byte output allocation for a logical FP32 tensor.
     *
     * Inputs remain exact-sized. Output SRVs still expose only the logical elements; this
     * checked padding is private storage required by enqueueV3/getMaxOutputSize.
     */
    inline constexpr std::size_t tensorrt_output_allocation_alignment = 512u;

    [[nodiscard]] constexpr std::optional<std::size_t>
    checked_tensorrt_output_allocation_bytes(
      const std::size_t logical_bytes
    ) noexcept {
      const std::size_t remainder =
        logical_bytes % tensorrt_output_allocation_alignment;
      if (remainder == 0u) {
        return logical_bytes;
      }
      const std::size_t padding =
        tensorrt_output_allocation_alignment - remainder;
      if (logical_bytes > std::numeric_limits<std::size_t>::max() - padding) {
        return std::nullopt;
      }
      return logical_bytes + padding;
    }

    /** Checked 16x16 evidence-buffer layout for the GPU near-identical detector.
     *
     * The resolver reads one uint4 per dispatch tile. Keeping every multiply checked here avoids
     * silently wrapping D3D11 ByteWidth if a future authenticated tensor profile grows.
     */
    struct near_identical_tile_layout_t {
      std::uint32_t group_width;
      std::uint32_t group_height;
      std::uint32_t group_count;
      std::uint32_t word_count;
      std::uint32_t byte_count;

      constexpr bool operator==(
        const near_identical_tile_layout_t &
      ) const noexcept = default;
    };

    [[nodiscard]] constexpr std::optional<near_identical_tile_layout_t>
    checked_near_identical_tile_layout(
      const std::uint32_t width,
      const std::uint32_t height
    ) noexcept {
      if (width == 0u || height == 0u) {
        return std::nullopt;
      }
      const std::uint32_t group_width = width / 16u + (width % 16u != 0u);
      const std::uint32_t group_height = height / 16u + (height % 16u != 0u);
      constexpr std::uint32_t words_per_group = 4u;
      constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
      if (group_width == 0u || group_height > maximum / group_width) {
        return std::nullopt;
      }
      const std::uint32_t group_count = group_width * group_height;
      if (group_count > maximum / words_per_group) {
        return std::nullopt;
      }
      const std::uint32_t word_count = group_count * words_per_group;
      if (word_count > maximum / sizeof(std::uint32_t)) {
        return std::nullopt;
      }
      return near_identical_tile_layout_t {
        group_width,
        group_height,
        group_count,
        word_count,
        word_count * static_cast<std::uint32_t>(sizeof(std::uint32_t)),
      };
    }

    /** The bound on execution contexts of one engine.
     *
     * The fused engine's profiles are shape identities, not concurrency duplicates, so one
     * physical context owns the engine for the process lifetime. A quarantined fused context
     * therefore requires process restart. That is the conservative reading of TensorRT's
     * documented rule, not something TensorRT 11.2.1.2 enforces: see slot_context_limit in
     * tensorrt_engine_pool.cpp for the measurement. The text mask network keeps the standard
     * pool bound, and its contexts share its one profile of each shape.
     */
    inline constexpr std::size_t standard_tensorrt_context_limit = 4u;
    inline constexpr std::size_t fused_tensorrt_context_limit = 1u;

    [[nodiscard]] constexpr std::size_t tensorrt_context_limit(
      const bool fused_depth_runtime
    ) noexcept {
      return fused_depth_runtime ?
               fused_tensorrt_context_limit :
               standard_tensorrt_context_limit;
    }

    struct cuda_graph_replay_policy_t {
      cuda_graph_signature_t signature;
      bool signature_warmed = false;
      bool capture_failed = false;
    };

    constexpr bool select_cuda_graph_signature(
      cuda_graph_replay_policy_t &state,
      const cuda_graph_signature_t &signature
    ) noexcept {
      if (state.signature == signature) {
        return false;
      }
      state.signature = signature;
      state.signature_warmed = false;
      return true;
    }

    constexpr bool cuda_graph_signature_matches(
      const cuda_graph_replay_policy_t &state,
      const cuda_graph_signature_t &signature
    ) noexcept {
      return state.signature_warmed && state.signature == signature;
    }

  }  // namespace detail

  enum class input_color_space : uint32_t {
    srgb = 0,  ///< gamma-encoded SDR UNORM capture
    linear_sdr = 1,  ///< linear FP16 capture targeting an SDR stream
    scrgb_hdr = 2,  ///< linear scRGB FP16 HDR capture; tone-map for the SDR-trained model
  };

  constexpr bool input_color_space_is_linear(const input_color_space color_space) {
    return color_space != input_color_space::srgb;
  }

  /** Semantic authority that selected one DAV2 analysis domain. */
  enum class depth_analysis_authority_e : std::uint8_t {
    full_source,
    chromium_video,
    foreground_client,
  };

  /**
   * Exact logical analysis raster and its placement in the retained full source.
   *
   * full_source authority means the estimator input and final parallax cover the whole source and
   * analysis_generation is zero. Chromium-video and foreground-client authority mean a bounded
   * analysis ROI with a nonzero analysis generation. Its dimensions
   * describe crop-local analysis coordinates, while the shaders sample that rectangle directly
   * from the full retained source. Position alone is not part of the analysis domain, so moving an
   * otherwise-identical authority may retain scene state.
   */
  struct depth_input_region_t {
    std::uint32_t source_width = 0u;
    std::uint32_t source_height = 0u;
    std::uint32_t left = 0u;
    std::uint32_t top = 0u;
    std::uint32_t right = 0u;
    std::uint32_t bottom = 0u;
    depth_tensor_content_rect_t tensor_content {};
    std::uint64_t analysis_generation = 0u;
    depth_analysis_authority_e authority = depth_analysis_authority_e::full_source;

    constexpr bool is_video_region() const noexcept {
      return authority == depth_analysis_authority_e::chromium_video ||
             authority == depth_analysis_authority_e::foreground_client;
    }

    constexpr std::uint32_t width() const noexcept {
      return right > left ? right - left : 0u;
    }

    constexpr std::uint32_t height() const noexcept {
      return bottom > top ? bottom - top : 0u;
    }

    constexpr bool valid() const noexcept {
      if (source_width == 0u || source_height == 0u || left >= right || top >= bottom ||
          right > source_width || bottom > source_height || !tensor_content.valid()) {
        return false;
      }
      if (is_video_region()) {
        return analysis_generation != 0u;
      }
      return authority == depth_analysis_authority_e::full_source &&
             left == 0u && top == 0u && right == source_width &&
             bottom == source_height && tensor_content.left == 0u &&
             tensor_content.top == 0u &&
             analysis_generation == 0u;
    }

    constexpr bool same_analysis_domain(const depth_input_region_t &other) const noexcept {
      return authority == other.authority &&
             source_width == other.source_width && source_height == other.source_height &&
             width() == other.width() && height() == other.height() &&
             tensor_content == other.tensor_content &&
             analysis_generation == other.analysis_generation;
    }

    constexpr bool operator==(const depth_input_region_t &) const = default;

    // A submission carries coarse content bounds, a completion carries doubled bounds.
    // Derive the profile from the observed rectangle, never from either set of bounds.
    [[nodiscard]] depth_tensor_shape_t calibrated_shape() const noexcept {
      if (!is_video_region()) {
        return fit_host_sbs_v2_depth_tensor_shape(source_width, source_height);
      }
      const auto plan = plan_host_sbs_v2_adaptive_video_region(
        {left, top, right, bottom}, source_width, source_height
      );
      return plan ? plan->tensor_shape : depth_tensor_shape_t {};
    }
  };

  // Compensate only a verified browser video or a Game 3D text game's client area.
  // Measure the captured rectangle, independent of model padding and packed eye size.
  [[nodiscard]] inline float window_parallax_multiplier(const depth_input_region_t &region, bool text_game) noexcept {
    const bool eligible = region.authority == depth_analysis_authority_e::chromium_video ||
      (text_game && region.authority == depth_analysis_authority_e::foreground_client);
    if (!eligible || !region.valid() || region.width() == region.source_width) {
      return 1.0f;
    }
    return (std::min)(1.5f, std::sqrt(static_cast<float>(region.source_width) / region.width()));
  }

  /** Stable semantic identity used to assign an ROI analysis generation.
   *
   * Authority kind participates in identity so a Chromium video and a foreground client can never
   * share temporal state accidentally.
   * Position and observer snapshot generation are deliberately absent. Moving the same authority
   * or receiving an otherwise-identical observer heartbeat does not create a new analysis domain.
   */
  struct depth_analysis_domain_key_t {
    std::uint32_t source_width = 0u;
    std::uint32_t source_height = 0u;
    std::uint32_t semantic_width = 0u;
    std::uint32_t semantic_height = 0u;
    std::uint32_t crop_width = 0u;
    std::uint32_t crop_height = 0u;
    std::uint64_t hwnd = 0u;
    std::uint32_t process_id = 0u;
    std::int32_t document_id = 0;
    std::int32_t video_id = 0;
    depth_analysis_authority_e authority = depth_analysis_authority_e::full_source;

    constexpr bool operator==(const depth_analysis_domain_key_t &) const = default;
  };

  /** Assign monotonically changing nonzero generations to stable ROI semantic identities. */
  class depth_analysis_generation_tracker_t {
  public:
    std::uint64_t select(const depth_analysis_domain_key_t &key) noexcept {
      if (!key_ || *key_ != key) {
        key_ = key;
        if (++generation_ == 0u) {
          ++generation_;
        }
      }
      return generation_;
    }

    /** Mark the active route full-source; a later ROI must rearm even for the prior identity. */
    void select_full_source() noexcept {
      key_.reset();
    }

    /** A revoked observer can only invalidate its own selected analysis region. */
    void revoke(depth_analysis_authority_e authority) noexcept {
      if (key_ && key_->authority == authority) {
        key_.reset();
      }
    }

  private:
    std::optional<depth_analysis_domain_key_t> key_;
    std::uint64_t generation_ = 0u;
  };

  /** Pure transition decision used immediately before temporal/camera state is reset. */
  class depth_input_domain_tracker_t {
  public:
    [[nodiscard]] bool matches_analysis_domain(
      const depth_input_region_t &region,
      const input_color_space color_space
    ) const noexcept {
      return initialized_ && color_space_ == color_space &&
             region_.same_analysis_domain(region);
    }

    bool update(
      const depth_input_region_t &region,
      const input_color_space color_space
    ) noexcept {
      const bool changed = !initialized_ || color_space_ != color_space ||
                           !region_.same_analysis_domain(region);
      if (changed) {
        region_ = region;
        color_space_ = color_space;
        initialized_ = true;
      }
      return changed;
    }

  private:
    depth_input_region_t region_ {};
    input_color_space color_space_ = input_color_space::srgb;
    bool initialized_ = false;
  };

  /** Build and warm the active model and prewarm fixed-shape Host SBS shader bytecode. */
  bool prepare_tensorrt_model(
    const std::filesystem::path &assets_dir,
    const config::depth_model_info &model,
    const std::string &adapter_name
  );
  /** Build and warm the optional authenticated text mask network. Failure is fail-flat. */
  bool prepare_text_mask_tensorrt_model(
    const std::filesystem::path &assets_dir,
    const std::string &adapter_name
  );
  engine_build_status tensorrt_model_prepare_status(const config::depth_model_info &model);

  /** Whether a joined DAV2 wrapper may embed, retain, or must drop its text mask sibling.
   *
   * `retain_if_present` is used while text mask is deliberately unarmed and its interop resources are
   * unmapped. An already-instantiated superset remains valid because the authenticated setter
   * leaves that child dormant, but a replacement wrapper must be built depth-only until a mapped
   * ordinary transaction can validate and capture the text mask signature again.
   */
  enum class conditional_optional_child_policy_e : std::uint8_t {
    disabled,
    retain_if_present,
    build_ready,
  };

  struct conditional_optional_topology_selection_t {
    bool reuse_existing = false;
    bool build_with_optional = false;

    constexpr bool operator==(const conditional_optional_topology_selection_t &) const = default;
  };

  [[nodiscard]] constexpr conditional_optional_topology_selection_t
  select_conditional_optional_topology(
    const bool wrapper_base_matches,
    const bool existing_optional_present,
    const bool existing_optional_matches_requested,
    const conditional_optional_child_policy_e policy
  ) noexcept {
    switch (policy) {
      case conditional_optional_child_policy_e::disabled:
        return {
          .reuse_existing = wrapper_base_matches && !existing_optional_present,
          .build_with_optional = false,
        };
      case conditional_optional_child_policy_e::retain_if_present:
        return {
          .reuse_existing = wrapper_base_matches,
          .build_with_optional = false,
        };
      case conditional_optional_child_policy_e::build_ready:
        return {
          .reuse_existing =
            wrapper_base_matches && existing_optional_matches_requested,
          .build_with_optional = true,
        };
    }
    return {};
  }

  /** Fixed GPU-only near-identical decision and history-owner contracts. */
  inline constexpr std::uint32_t near_identical_history_owner_contract_tag = 0x3142484Eu;
  inline constexpr std::uint32_t near_identical_history_owner_contract_schema = 2u;
  inline constexpr std::size_t near_identical_history_owner_word_count = 10u;
  /** Request flag used only by the map dispatch's separate constant-buffer upload. */
  inline constexpr std::uint32_t near_identical_map_skip_input_history = 1u << 3u;
  inline constexpr std::uint32_t near_identical_map_remap = 1u << 4u;

  inline constexpr std::uint32_t near_identical_decision_cookie = 0xD1EC15A5u;
  inline constexpr std::uint32_t near_identical_token_low_cookie = 0xA3756C91u;
  inline constexpr std::uint32_t near_identical_token_high_cookie = 0x5C8A936Eu;
  inline constexpr std::uint32_t near_identical_proposal_magic = 0x504F5250u;  // PROP
  inline constexpr std::uint32_t near_identical_receipt_magic = 0x47524243u;  // CBRG
  inline constexpr std::uint32_t near_identical_request_magic = 0x54535152u;  // RQST
  inline constexpr std::uint32_t near_identical_optional_receipt_magic = 0x52434F4Fu;
  inline constexpr std::uint32_t near_identical_work_flags_cookie = 0x6F435257u;
  inline constexpr std::uint32_t near_identical_work_optional_text_mask = 1u << 0u;
  inline constexpr std::uint32_t near_identical_work_subtitle_observation = 1u << 1u;
  inline constexpr std::uint32_t near_identical_work_optional_infer =
    near_identical_work_optional_text_mask;
  inline constexpr std::size_t near_identical_gpu_decision_word_count = 64u;
  inline constexpr std::size_t near_identical_gpu_decision_byte_count =
    near_identical_gpu_decision_word_count * sizeof(std::uint32_t);

  enum class near_identical_gpu_branch_e : std::uint32_t {
    reuse = 0u,
    infer = 1u,
  };

  enum class near_identical_gpu_decision_word_e : std::size_t {
    decision,
    decision_cookie,
    decision_token_low,
    decision_token_high,
    decision_token_low_cookie,
    decision_token_high_cookie,
    decision_magic,
    decision_reserved,
    request_token_low,
    request_token_high,
    request_token_low_cookie,
    request_token_high_cookie,
    request_magic,
    request_work_flags,
    request_work_flags_cookie,
    request_reserved,
    infer_reduce_x,
    infer_reduce_y,
    infer_reduce_z,
    infer_reduce_padding,
    infer_one_x,
    infer_one_y,
    infer_one_z,
    infer_one_padding,
    infer_grid16_x,
    infer_grid16_y,
    infer_grid16_z,
    infer_grid16_padding,
    reserved_dispatch_x,
    reserved_dispatch_y,
    reserved_dispatch_z,
    reserved_dispatch_padding,
    infer_columns_x,
    infer_columns_y,
    infer_columns_z,
    infer_columns_padding,
    infer_rows_x,
    infer_rows_y,
    infer_rows_z,
    infer_rows_padding,
    reuse_grid16_x,
    reuse_grid16_y,
    reuse_grid16_z,
    reuse_grid16_padding,
    // Bytes 176..207: reserved, zero in every published record.
    reserved_176_0,
    reserved_176_1,
    reserved_176_2,
    reserved_176_3,
    reserved_192_0,
    reserved_192_1,
    reserved_192_2,
    reserved_192_3,
    optional_one_x,
    optional_one_y,
    optional_one_z,
    optional_one_padding,
    infer_without_optional_one_x,
    infer_without_optional_one_y,
    infer_without_optional_one_z,
    infer_without_optional_one_padding,
    observation_one_x,
    observation_one_y,
    observation_one_z,
    observation_one_padding,
  };

  [[nodiscard]] constexpr std::size_t near_identical_gpu_decision_word_index(
    const near_identical_gpu_decision_word_e word
  ) noexcept {
    return static_cast<std::size_t>(word);
  }

  [[nodiscard]] constexpr std::uint32_t near_identical_gpu_decision_byte_offset(
    const near_identical_gpu_decision_word_e word
  ) noexcept {
    return static_cast<std::uint32_t>(
      near_identical_gpu_decision_word_index(word) * sizeof(std::uint32_t)
    );
  }

  inline constexpr std::uint32_t near_identical_gpu_decision_record_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::decision
    );
  inline constexpr std::uint32_t near_identical_gpu_request_record_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::request_token_low
    );
  inline constexpr std::uint32_t near_identical_gpu_infer_reduce_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::infer_reduce_x
    );
  inline constexpr std::uint32_t near_identical_gpu_infer_one_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::infer_one_x
    );
  inline constexpr std::uint32_t near_identical_gpu_infer_grid16_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::infer_grid16_x
    );
  inline constexpr std::uint32_t near_identical_gpu_infer_columns_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::infer_columns_x
    );
  inline constexpr std::uint32_t near_identical_gpu_infer_rows_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::infer_rows_x
    );
  inline constexpr std::uint32_t near_identical_gpu_reuse_grid16_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::reuse_grid16_x
    );
  // Nothing is dispatched from the eight reserved words; the finalizer publishes them as zero.
  inline constexpr std::uint32_t near_identical_gpu_reserved_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::reserved_176_0
    );
  inline constexpr std::uint32_t near_identical_gpu_reserved_word_count = 8u;
  inline constexpr std::uint32_t near_identical_gpu_optional_one_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::optional_one_x
    );
  inline constexpr std::uint32_t
    near_identical_gpu_infer_without_optional_one_byte_offset =
      near_identical_gpu_decision_byte_offset(
        near_identical_gpu_decision_word_e::infer_without_optional_one_x
      );
  inline constexpr std::uint32_t near_identical_gpu_subtitle_record_one_byte_offset =
    near_identical_gpu_infer_without_optional_one_byte_offset;
  inline constexpr std::uint32_t near_identical_gpu_observation_one_byte_offset =
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::observation_one_x
    );

  static_assert(near_identical_gpu_decision_record_byte_offset == 0u);
  static_assert(near_identical_gpu_request_record_byte_offset == 32u);
  static_assert(near_identical_gpu_decision_record_byte_offset % 16u == 0u);
  static_assert(near_identical_gpu_request_record_byte_offset % 16u == 0u);
  static_assert(near_identical_gpu_infer_reduce_byte_offset == 64u);
  static_assert(near_identical_gpu_infer_one_byte_offset == 80u);
  static_assert(near_identical_gpu_infer_grid16_byte_offset == 96u);
  static_assert(
    near_identical_gpu_decision_byte_offset(
      near_identical_gpu_decision_word_e::reserved_dispatch_x
    ) == 112u
  );
  static_assert(near_identical_gpu_infer_columns_byte_offset == 128u);
  static_assert(near_identical_gpu_infer_rows_byte_offset == 144u);
  static_assert(near_identical_gpu_reuse_grid16_byte_offset == 160u);
  static_assert(near_identical_gpu_reserved_byte_offset == 176u);
  static_assert(
    near_identical_gpu_reserved_byte_offset +
      near_identical_gpu_reserved_word_count * sizeof(std::uint32_t) ==
    near_identical_gpu_optional_one_byte_offset
  );
  static_assert(near_identical_gpu_optional_one_byte_offset == 208u);
  static_assert(near_identical_gpu_infer_without_optional_one_byte_offset == 224u);
  static_assert(near_identical_gpu_observation_one_byte_offset == 240u);
  static_assert(near_identical_gpu_decision_byte_count % 16u == 0u);
  static_assert(
    near_identical_gpu_decision_word_index(
      near_identical_gpu_decision_word_e::observation_one_padding
    ) + 1u == near_identical_gpu_decision_word_count
  );

  /** Stable host-only identity for the analysis domain whose NCHW history the GPU owns.
   *
   * Position is intentionally absent, matching depth_input_region_t::same_analysis_domain(). The
   * display still owns exact positioned-route authorization independently. This tag is a compact
   * lineage binding, not a cryptographic authentication claim.
   */
  [[nodiscard]] constexpr std::uint64_t near_identical_input_domain_tag(
    const depth_input_region_t &region,
    const input_color_space color_space,
    const std::uint32_t field_width,
    const std::uint32_t field_height
  ) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    const auto append = [&hash](const std::uint64_t value) constexpr {
      for (unsigned byte = 0u; byte < 8u; ++byte) {
        hash ^= (value >> (byte * 8u)) & 0xffu;
        hash *= 1099511628211ull;
      }
    };
    append(region.source_width);
    append(region.source_height);
    append(region.width());
    append(region.height());
    append(region.tensor_content.left);
    append(region.tensor_content.top);
    append(region.tensor_content.right);
    append(region.tensor_content.bottom);
    append(region.analysis_generation);
    // Preserve the established serialized/tag ABI bit while deriving it from semantic authority.
    append(region.is_video_region() ? 1u : 0u);
    append(static_cast<std::uint8_t>(region.authority));
    append(static_cast<std::uint32_t>(color_space));
    append(field_width);
    append(field_height);
    return hash != 0u ? hash : 1u;
  }

  /** Borrowed GPU views plus copied observation identity and calibration metadata.
   *
   * This value grants neither immutable contents nor publication authority. In particular,
   * raw_model_depth can change during subsequent inference and gpu_trace_ring is rolling
   * storage. Consumers must still validate the exact current publication before rendering.
   */
  /**
   * The text of one frame as the host is given it: the coverage of the text a Game 3D text
   * game's helper reports, placed on the captured texture. With ordinary optional work it is
   * this frame's text mask in place of the mask network's.
   */
  struct given_text_mask_t {
    ID3D11ShaderResourceView *coverage = nullptr;  ///< Premultiplied; alpha is coverage.
    std::array<float, 4u> rect {};  ///< The game's picture in captured pixels: left, top, 1/width, 1/height.
    std::uint32_t top = 0u, rows = 0u;  ///< The captured rows the mask is to cover.
    std::uint32_t text_first = 0u, text_end = 0u;  ///< The captured rows the coverage is current in.
    float sdr_white = 0.0f;  ///< Of an HDR capture, in scRGB units.
    // Called synchronously for a full-source or foreground game frame after visibility is judged on the
    // original picture. The matched capture owns the result. Null keeps the ordinary matte path.
    std::function<ID3D11ShaderResourceView *(ID3D11ShaderResourceView *, const depth_input_region_t &)> separate;
  };

  struct depth_observation_views_t {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> focus_coefficients;
    UINT focus_width = 0, focus_height = 0;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth;  ///< Normalized-depth diagnostics.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth_health_state;  ///< Tagged depth-health state shared with telemetry and coordinate production.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth_frame_state;  ///< {min,max,initialized,frame_state}; frame_state 0 means an all-invalid completion held the prior depth.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ema_motion_mask;  ///< Diagnostic edge-selective EMA snap mask.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> raw_model_depth;  ///< Public model output buffer, before normalization/EMA/curvature; primarily for the offline evaluator.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> raw_model_depth_snapshot;  ///< Optional stable copy of the completed frame's raw output for a live Dump 3D request.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> model_input_snapshot;  ///< Optional stable NCHW/ImageNet-normalized input for the same live Dump 3D frame.
    // Transitional dump compatibility aliases. The single-high fused runtime points these at
    // model_input_snapshot/raw_model_depth_snapshot; it never allocates or copies a second pair.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> guidance_model_input_snapshot;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> refined_model_depth_snapshot;
    std::shared_ptr<const raw_model_provenance_t> raw_model_provenance;  ///< Capture-time model-byte identity; copied by pointer on ordinary frames.
    std::shared_ptr<const composite_depth_runtime_provenance_t>
      composite_depth_runtime_provenance;  ///< Separate fused ONNX/engine identity; never raw DAV2 calibration authority.
    // Production V2 outputs. candidate_parallax is immutable pre-conditioner evidence consumed by
    // the vertical pass, vertical_majorant is the upper-envelope diagnostic, and
    // vertical_conditioned is the fixed upper/lower vertical share consumed by the pure row
    // majorant. The candidate and both vertical fields are exposed together from full-grid
    // diagnostics. base_final_parallax is the independently observable post-limiter field for
    // explicit diagnostics and padded ROI. No pass writes text into a scene field, so Base is
    // immutable. The renderer uses Base plus the text mask's matte and one plane for the
    // protected pixels. Adaptive reuse keeps the depth and its fields; the mask and the plane
    // are observed for every submitted frame, against the depth that is kept. In ROI mode
    // both are crop-local producer q; Base and the mask tuple become renderer authority through
    // input_region's authenticated scale/collar embedding. coordinate is an optional
    // Dump-3D-only snapshot, never a live resource or authentication prerequisite.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_coordinate;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_candidate_parallax;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_vertical_majorant;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_vertical_conditioned;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_base_final_parallax;
    /// An authenticated live result may omit all three Base intermediate fields.
    bool base_diagnostics_omitted = false;

    /// The scene's parallax field. Text groups are placed in the draw's own eye field, never in this one.
    [[nodiscard]] ID3D11ShaderResourceView *final_parallax() const noexcept {
      return v2_base_final_parallax.Get();
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_state;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v2_frame_stats;
    // The text protection of the same observation: the matte of the band (1 where a pixel is
    // text), the band it was made from, and the observation's identity. They are this
    // frame's also when its depth is a kept one.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> text_matte;
    // The first row of the analysed picture the matte covers: 0, the whole picture, for the mask
    // network, the text's own rows for a mask the host was given.
    std::uint32_t text_rows_top = 0u;
    // How many rows a given mask covers; zero when the matte is the mask network's band.
    std::uint32_t text_rows_given = 0u;
    // The mask network's picture of the frame (the trained shape it was read at); zero for a given mask.
    std::uint32_t text_mask_width = 0u, text_mask_height = 0u;
    // Retained draws hold this lease while sampling a completed publication.
    std::shared_ptr<const host_sbs_subtitle_publication::views_t> subtitle_draw_publication;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> text_identity;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> text_band;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> gpu_trace_ring;  ///< Optional diagnostic-only rolling completion trace; never rendering authority.
    std::shared_ptr<const parallax_v2_shader_provenance_t>
      parallax_v2_shader_provenance;  ///< Exact producer shader closure when V2 is active.
    std::shared_ptr<const host_sbs_gpu_trace_provenance_t>
      gpu_trace_provenance;  ///< Source identity for gpu_trace_ring when available.
    int raw_width = 0;  ///< Public fused-model output width.
    int raw_height = 0;
    int field_width = 0;  ///< Spatial dimensions of every live parallax texture; equals raw_*.
    int field_height = 0;
    depth_tensor_content_rect_t field_content {};  ///< Exact half-open live-field realization of input_region.tensor_content.
    // Dump metadata for the fused one-input/one-output boundary. Each equals raw_width/raw_height.
    int guidance_width = 0;
    int guidance_height = 0;
    int refined_width = 0;
    int refined_height = 0;
    // A wrapper transaction completed and its GPU normalization passes were submitted. The associated
    // depth_frame_state decides on-GPU whether this completion contains valid depth or must hold
    // the previous matched color/depth output.
    bool completed_frame_valid = false;
    std::uint64_t completed_frame_id = 0;  ///< Caller-provided identity of that completed result.
    bool gpu_undecided_completion = false;  ///< Conditional completion; its branch is unknown until an exact final-publication receipt is consumed.
    // Identity of the final D3D publication, distinct from CUDA execution readiness. A later
    // asynchronous receipt may authenticate its branch; it never extends borrowed final views
    // or authenticates mutable raw-model/preprocess buffers.
    host_sbs_gpu_completion_receipt::expected_t publication {};
    bool parallax_v2_producer_active = false;  ///< All production V2 producer shaders/resources are active.
    float parallax_v2_raw_coordinate_scale = 0.0f;  ///< Fixed authenticated model/shape coordinate scale.
    float parallax_v2_requested_pop_strength = 0.0f;  ///< The strength this observation's field was mapped with: the configured strength at its root's admission. No legacy adaptive ratio or ceiling is consumed.
    float parallax_v2_requested_gain = 0.0f;  ///< Pad gain used by the camera before window compensation.
    float parallax_v2_window_multiplier = 1.0f;  ///< Applied only when mapping this observation.
    float parallax_v2_zero_adjustment = 0.0f;
    bool parallax_v2_volume = false;
    int parallax_v2_volume_percent = -1;
    std::uint32_t parallax_v2_joint_plane_mode = models::depth_coordinate_v2::adaptive_policy_id;  ///< Fixed adaptive policy identity sealed in the completed GPU state.
    depth_input_region_t input_region {};  ///< Exact source domain that owns this completion.
    input_color_space color_space = input_color_space::srgb;  ///< Exact transfer domain used for this completion.
    bool subtitle_work_suppressed = false;  ///< This completion published Base without a subtitle observation.
  };

  struct depth_submission_t {
    bool inference_enqueued = false;  ///< This call submitted a force-infer wrapper transaction.
    bool gpu_undecided_transaction_enqueued = false;  ///< This call submitted a GPU-conditional transaction; its branch remains device-owned.
    bool text_mask_inference_enqueued = false;  ///< This call requested text mask participation in the shared inference decision.
    bool given_text_mask_taken = false;  ///< This call's frame takes the text mask it was given, also an empty one.
  };

  struct depth_completion_events_t {
    bool input_domain_reset = false;  ///< One-shot reset belonging to completed observation N, never submission N+1.
  };

  struct depth_call_status_t {
    bool cuda_graph_active = false;  ///< Current wrapper readiness, not completed-publication or GPU-branch proof.
  };

  /** One estimator call may complete observation N and submit N+1 independently.
   * GPU views and completion events are returned only for an observation completed by the call.
   * Submission and call status can be reported independently of that completion.
   */
  struct depth_step_result_t {
    depth_observation_views_t observation;
    depth_submission_t submission;
    depth_completion_events_t completion;
    depth_call_status_t status;
  };

  [[nodiscard]] inline bool subtitle_evidence_is_exact_frame(
    const depth_observation_views_t &result
  ) noexcept {
    return result.completed_frame_valid && !result.gpu_undecided_completion &&
           !result.subtitle_work_suppressed &&
           result.text_identity.Get() != nullptr;
  }

  /** Synchronous owner-thread source guard. Its callback and state are never retained. */
  struct pending_depth_source_access_t {
    const void *owner = nullptr;
    bool (*acquire)(const void *) = nullptr;
  };

  struct pending_depth_poll_result {
    depth_step_result_t result;
    bool ready = false;  ///< The completion was consumed or failed. Denied source access leaves it pending.
    bool wait_attempted = false;  ///< At least one repeat was attempted after the initial query.
    bool timed_out = false;  ///< The exact pending unit remained busy at the deadline/query fuse.
    std::uint32_t query_count = 0;  ///< Readiness queries of the joined depth and mask root issued by this call.
    std::chrono::steady_clock::duration wait_duration {};  ///< Time spent in those queries.
#ifdef SUNSHINE_TESTS
    bool notification_armed = false;
    bool notification_waited = false;
    bool notification_callback_pending = false;
#endif
  };

  struct publication_receipt_poll_result {
    std::array<host_sbs_gpu_completion_receipt::receipt_t,
               host_sbs_gpu_completion_receipt::slot_count> receipts {};
    std::size_t count = 0u;
    // Current proof also survives an earlier idle drain; historical receipts above stay one-shot.
    std::optional<host_sbs_gpu_completion_receipt::receipt_t> current_publication;
    // A failed decode has an exact owner. A delayed or skipped readback does not.
    std::array<host_sbs_gpu_completion_receipt::expected_t,
               host_sbs_gpu_completion_receipt::slot_count> rejected {};
    std::size_t rejected_count = 0u;
    std::array<host_sbs_gpu_completion_receipt::diagnostic_sample_t,
               host_sbs_gpu_completion_receipt::slot_count> diagnostics {};
    std::size_t diagnostic_count = 0u;
    bool failed = false;  ///< One-shot transport/decode failure; never supplies ownership proof.
    bool transport_failed = false;  ///< Shared transport failed, independently of either payload decoder.
    std::uint64_t submitted = 0u;
    std::uint64_t skipped = 0u;
    std::uint64_t decoded = 0u;
    std::uint64_t decode_failed = 0u;
  };

#ifdef SUNSHINE_TESTS
  namespace detail {
    struct publication_receipt_readback_test_result {
      publication_receipt_poll_result result;
      bool resources_created = false;
      bool completed = false;
      bool pending_before_flush = false;
      std::uint32_t poll_count = 0u;
    };

    // Exercises the production copies, saturation and nonblocking poll with synthetic source
    // buffers. Only this test helper flushes and performs a bounded wait to drive a headless device.
    publication_receipt_readback_test_result publication_receipt_readback_for_test(
      ID3D11Device *device,
      ID3D11DeviceContext *context,
      const host_sbs_gpu_completion_receipt::snapshot_words_t &snapshot,
      const host_sbs_gpu_completion_receipt::expected_t &expected,
      std::uint64_t poll_estimator_generation = 0u,
      bool depth_health_present = true,
      bool outcomes_present = true
    );
  }  // namespace detail
#endif

  /** Fail-closed CPU authentication for a completed live V2 result.
   *
   * This verifies the complete model/preprocess/shape and producer source identities, the exact
   * full-source/analysis-region shape relation, the presence of every production V2 resource, and
   * the fixed-pop gain relation. Dump-only canonical coordinate evidence is deliberately excluded.
   * It does not map GPU state; the live shader authenticates the per-frame contract tag before
   * sampling geometry. Subtitle-suppressed completions still authenticate their live geometry,
   * but their text mask and plane views are not exact-frame evidence. A device-conditional completion also
   * cannot expose exact-current CPU text mask lineage before its shared infer/reuse outcome is known.
   * Reuse keeps the prior depth bundle and observes this frame's text; the completed receipt and GPU trace identify
   * the outcome, and subtitle_evidence_is_exact_frame() tells exact-frame text mask and plane evidence apart.
   */
  bool parallax_v2_result_is_authenticated(const depth_observation_views_t &result);

  enum class host_sbs_renderer_e {
    awaiting_v2,
    parallax_v2,
    failed_flat,
  };

  /** One-way production latch. Host SBS authenticates the first completed V2 field before it may
   * render geometry; rejection is terminal for this stream and can only render live identity.
   */
  constexpr host_sbs_renderer_e latch_host_sbs_renderer(
    const host_sbs_renderer_e current,
    const bool result_authenticated
  ) {
    if (current != host_sbs_renderer_e::awaiting_v2) {
      return current;
    }
    return result_authenticated ?
             host_sbs_renderer_e::parallax_v2 :
             host_sbs_renderer_e::failed_flat;
  }

  /** A failed V2 producer is terminal for geometry, but not for the video stream. The host
   * stops producing unused depth and draws each current color frame through flat identity.
   */
  constexpr bool host_sbs_renderer_uses_depth_pipeline(
    const host_sbs_renderer_e renderer
  ) {
    return renderer != host_sbs_renderer_e::failed_flat;
  }

  inline constexpr auto host_sbs_v2_max_matched_repeat_age =
    std::chrono::milliseconds {250};

  /** A retained capture may be reconverted after an arbitrarily long static interval. Its exact
   * matched completion is still current; wall-clock age only expires geometry for an older source.
   */
  constexpr bool host_sbs_matched_completion_is_current(
    const bool source_unchanged,
    const std::chrono::steady_clock::duration completion_age
  ) {
    return source_unchanged ||
           completion_age <= host_sbs_v2_max_matched_repeat_age;
  }

  /** Select the already-rendered packed SBS presentation while a newer matched unit is pending.
   *
   * This is presentation continuity only. `presentation_route_matches` is supplied by the live
   * route/domain owner and must never be inferred from the opaque depth decision. The retained
   * packed image carries no reusable depth, text mask, damage, or adaptive-submission authority.
   */
  constexpr bool host_sbs_should_repeat_packed_presentation(
    const host_sbs_renderer_e renderer,
    const bool has_matched_frame,
    const bool packed_output_valid,
    const bool presentation_route_matches,
    const std::chrono::steady_clock::duration repeat_source_age =
      std::chrono::steady_clock::duration::zero(),
    const bool source_unchanged = false
  ) {
    return renderer == host_sbs_renderer_e::parallax_v2 &&
           !has_matched_frame && packed_output_valid && presentation_route_matches &&
           host_sbs_matched_completion_is_current(
             source_unchanged,
             repeat_source_age
           );
  }

  /** A completed authenticated V2 draw may seed only the packed presentation cache.
   *
   * The result has already been rendered into a self-contained SBS image. Its private infer/reuse
   * branch is therefore irrelevant to redelivering those exact pixels. Geometry/text mask/adaptive
   * lineage remains governed separately by host_sbs_latest_v2_completion_retention_allowed().
   */
  constexpr bool host_sbs_packed_output_can_enter_presentation_cache(
    const bool has_matched_frame,
    const bool has_authenticated_field
  ) {
    return has_matched_frame && has_authenticated_field;
  }

  /** A terminal producer failure moves every nonfailed Host SBS stream to live flat identity. */
  constexpr host_sbs_renderer_e fail_host_sbs_renderer_flat(
    const host_sbs_renderer_e current
  ) {
    return current == host_sbs_renderer_e::failed_flat ? current :
                                                        host_sbs_renderer_e::failed_flat;
  }

  /**
   * One opportunistic, nonblocking readback of the tagged depth-health state. Live samples may
   * be skipped or coalesced while the GPU is busy; absence of a sample is not evidence that the
   * estimator did not update.
   */
  struct depth_telemetry_sample {
    int depth_width = 0;
    int depth_height = 0;
    float pop_strength = 0.0f;
    float adaptive_pop_ratio = 1.0f;  ///< Retained wire field; V2 always publishes 1.
    float edge_fraction = -1.0f;  ///< Retained wire field; unavailable in V2.
    float zero_anchor_shift_px = 0.0f;  ///< Retained wire field; unavailable in V2.
    float subject_depth = 0.0f;  ///< Retained wire field; unavailable in V2.
    float valid_depth_fraction = 0.0f;
    float effective_range_width = 0.0f;
    float current_edge_fraction = -1.0f;
    float current_zero_anchor_candidate_shift_px = -1.0f;
    std::uint32_t empty_raw_count = 0;
    std::uint32_t collapsed_raw_count = 0;
    // Latest authenticated completed transaction at copy submission. An opaque transaction may
    // retain the earlier real depth owner; this diagnostic ID never identifies that owner.
    std::uint64_t sampled_frame_id = 0;
    // Wall-clock time of the shared snapshot submission that captured this state. Readback may
    // complete much later and must never make an old sample look fresh.
    std::chrono::steady_clock::time_point sampled_at {};
    bool profile_initialized = false;
    bool anchor_valid = false;
    bool range_collapsed = false;
    bool depth_ready = false;
  };

  struct depth_telemetry_poll_result {
    std::optional<depth_telemetry_sample> sample;
    bool failed = false;
  };

  /** The text protection's setup, configured once before the first input. */
  struct text_protection_configuration_t {
    std::string shader_root;
    bool export_alpha8 = false;
  };
  /** Evaluation aliases of the completed text protection; never drawing authority. `alpha8` is
   *  the mask's opacity (0 to 255) and `work` the step record: word 0 is 1 when the mask
   *  network ran for the observation. */
  struct text_protection_diagnostic_views_t {
    std::uint64_t model_frame = 0u, model_observation_us = 0u;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> text_matte, alpha8;
    Microsoft::WRL::ComPtr<ID3D11Buffer> work;
  };
  class video_depth_estimator {
  public:
    enum class normalized_depth_diagnostics_e { disabled, enabled };
    /**
     * @brief Construct a new video depth estimator
     *
     * @param device D3D11 Device used for the capture pipeline
     * @param context D3D11 Device Context
     * @param assets_dir Path to the assets directory (for model loading)
     * @param cfg Shared SBS controls; see config::video_t::sbs_t (the estimator consumes
     *            pop_strength as its first strength, see set_pop_strength(); the depth-side
     *            analysis parameters are the fixed config::host_sbs_v2_live_calibration values).
     * @param model The selected public DAV2 identity and preprocessing calibration. Production
     *            resolves it to the authenticated fused pixel_values -> refined_depth runtime.
     * @param normalized_depth_diagnostics Retain the normalized-depth and EMA mask history used by
     *            the evaluator. Live V2 rendering uses the independently produced parallax fields.
     * @param on_text_mask_ready Live streams provide an independent wake callback for late
     *            adoption. An empty callback retains synchronous offline/evaluation preparation.
     */
    video_depth_estimator(
      Microsoft::WRL::ComPtr<ID3D11Device> device,
      Microsoft::WRL::ComPtr<ID3D11DeviceContext> context,
      const std::filesystem::path &assets_dir,
      const config::video_t::sbs_t &cfg,
      const config::depth_model_info &model,
      normalized_depth_diagnostics_e normalized_depth_diagnostics = normalized_depth_diagnostics_e::enabled,
      std::function<void()> on_text_mask_ready = {}
    );

    ~video_depth_estimator();

    /// Install the optional person matte before the first admission.
    bool set_focus_shader(ID3D11ComputeShader *shader);
    bool focus_available() const;
    // Render owner only. A completed task remains available through a busy frame or a merged wake.
    [[nodiscard]] bool live_text_mask_ready_to_adopt() const;
    [[nodiscard]] bool try_adopt_live_text_mask();
    // Called on the owning render thread before the first submission. Null outside diagnostics.
    void set_telemetry_performance(std::shared_ptr<models::host_sbs_telemetry::collector> performance);

    bool configure_text_protection(const text_protection_configuration_t &, std::string &error);
    std::optional<text_protection_diagnostic_views_t> text_protection_diagnostic_views_for_evaluation(std::uint64_t frame, std::uint64_t observation) const noexcept;

#ifdef SUNSHINE_TESTS
    /** Native pacing test only: holds one real joined completion after its interop releases.
     * No renderer/depth/text mask authority is granted. Unsupported setup rejects the hold.
     */
    bool configure_joined_completion_gate_for_native_pacing_test(
      const host_sbs_joined_completion_test_gate::configuration_t &configuration
    );
    /** Pure CPU gate/query diagnostics for the converter test observer, never a source clock. */
    [[nodiscard]] std::optional<host_sbs_joined_completion_test_gate::snapshot_t>
      joined_completion_gate_status_for_benchmark() const noexcept;
    /** How often this estimator captured the mask network's source graph. A count, no authority. */
    [[nodiscard]] std::uint32_t text_mask_graph_capture_count_for_test() const noexcept;
#endif

    /** True only when every mandatory engine, shader, and session resource initialized. */
    bool is_valid() const;

    /**
     * @brief Nonblocking producer-side readiness check for matched-frame capture.
     *
     * Returns true only when the estimator can accept a new input immediately. A false return
     * accounts for the source opportunity (and, when CUDA is still working, one busy drop) in the
     * throughput telemetry. It never consumes a completed depth result; the next estimate_depth()
     * call performs that consumption. The live pipeline uses this before copying a full-resolution
     * color frame into its private matched slot.
     */
    bool can_accept_frame();

    /**
     * @brief Render owner only. The strength of the fields from the next admitted root on.
     *
     * The root that takes a changed strength is inferred; a completed observation reports the
     * strength it was mapped with. A value that is not finite and positive is ignored. The
     * offline pass and the evaluator do not call this: their strength is the constructor's.
     */
    void set_pop_strength(float strength, float adjustment = 0.f, bool text_game = false, int volume_percent = -1);

    /** True after CUDA/TensorRT reports a non-recoverable execution/interoperability error. */
    bool has_terminal_failure() const;

    // Non-copyable
    video_depth_estimator(const video_depth_estimator &) = delete;
    video_depth_estimator &operator=(const video_depth_estimator &) = delete;

    /**
     * @brief Estimate private analysis depth and the authenticated Host SBS parallax field.
     *
     * @param input_srv D3D11 ShaderResourceView containing the RGB image (usually B8G8R8A8_UNORM or R8G8B8A8_UNORM).
     * @param snapshot_debug_inputs Copy the completed frame's exact model input and raw output
     *        before the next asynchronous inference can overwrite them. Intended only for an
     *        explicit Dump 3D.
     * @param subtitle_context_generation Live subtitle-scope epoch. A changed admitted epoch
     *        clears only subtitle history and forces inference; zero preserves offline behavior.
     *        If this call completes a prior frame, it returns that publication without enqueueing;
     *        submit the changed context again after consuming the returned frame.
     * @return Submission outcome and call status, plus views and events for any completed observation.
     *         The estimator owns the backed resources, and later calls may overwrite their contents.
     */
    depth_step_result_t estimate_depth(
      ID3D11ShaderResourceView *input_srv,
      input_color_space color_space = input_color_space::srgb,
      std::uint64_t frame_id = 0,
      bool snapshot_debug_inputs = false,
      depth_input_region_t input_region = {},
      depth_optional_work_mode_e optional_work = depth_optional_work_mode_e::ordinary,
      gpu_adaptive_reuse_request adaptive_reuse = {},
      std::uint64_t subtitle_context_generation = 0u,
      const given_text_mask_t *given_text = nullptr,
      bool focus = false
    );

    /**
     * @brief Finish and consume exactly one inference previously submitted by estimate_depth().
     *
     * It synchronizes the estimator stream and applies normalization, EMA, and
     * coordinate production exactly once without enqueueing another inference. This is an
     * offline-evaluation quality path; live capture uses only bounded/nonblocking completion polls.
     */
    depth_step_result_t finish_pending_depth_for_evaluation(
      input_color_space color_space = input_color_space::srgb,
      bool snapshot_debug_inputs = false
    );

    /** Query the pending joined DAV2/text mask completion fence once and consume the exact unit when ready. */
    pending_depth_poll_result try_finish_pending_depth_nonblocking(
      input_color_space color_space,
      bool snapshot_debug_inputs = false,
      pending_depth_source_access_t source_access = {}
    );

    /** Query one pending exact-frame DAV2/text mask unit until ready or an absolute CPU deadline.
     *
     * When available, every query is a nonblocking CUDA event query recorded after the joined
     * conditional root and every interop-unmap tail. Ready postprocess is therefore ordered behind
     * all fixed-buffer releases without synchronizing the root stream. This
     * never flushes or enqueues replacement work; the query-count fuse is a second bound behind
     * the steady-clock deadline.
     * A timeout preserves the pending inference, event state, and exact owner. If event setup was
     * unavailable before enqueue, this degrades to one full-stream query with no repeated wait;
     * admission and fixed-resource reuse always retain their full-stream query.
     * The optional source access callback runs after readiness and before any postprocess.
     * When it returns false, the exact completion remains pending.
     */
    pending_depth_poll_result try_finish_pending_depth_until(
      input_color_space color_space,
      std::chrono::steady_clock::time_point deadline,
      std::uint32_t max_queries,
      bool snapshot_debug_inputs = false,
      bool allow_completion_notification = false,
      pending_depth_source_access_t source_access = {}
    );

    /** Between two conversions: takes the pending observation as far as the GPU allows before
     * `deadline` and consumes nothing.
     *
     * It waits for the joined root as try_finish_pending_depth_until() does, runs the D3D11
     * postprocess and queues the text protection behind it. The completion stays pending: only a conversion's own poll hands it to the
     * converter, so the caller never receives a result here. Without this the work after the
     * root waits for the next conversion, and the time until then is lost.
     * Returns true when the observation is ready to be handed over: the next poll then
     * completes without waiting.
     * The source access callback has the meaning it has for try_finish_pending_depth_until().
     */
    bool advance_pending_depth_until(
      std::chrono::steady_clock::time_point deadline,
      std::uint32_t max_queries,
      pending_depth_source_access_t source_access = {}
    );

    /** Latest cached scene telemetry from the shared completion receipt. This accessor has no
     * GPU work and never changes the original sample identity or copy-submission timestamp.
     */
    depth_telemetry_poll_result latest_depth_telemetry() const;

    /** Drain shared completions on the normal D3D context owner during idle checks.
     * Retains the current proof for rendering; never flushes, waits, or requests a conversion.
     */
    void poll_gpu_completion();

    /** Consume immutable final-publication receipts on the estimator's D3D context owner.
     * Never flushes or waits. Only an exact-current receipt may authorize later adaptive reuse.
     * Busy slots retain their publication; a full ring omits the next receipt, requiring force
     * inference until a later publication has a valid receipt. Batch order is unspecified.
     */
    publication_receipt_poll_result poll_publication_receipts();
    [[nodiscard]] bool pad_retry_due() const;

    /** Whether final depth/parallax/subtitle views still describe this exact publication.
     * Mutable raw-model and preprocess views require their separate immutable debug snapshots.
     */
    [[nodiscard]] bool publication_is_current(
      const host_sbs_gpu_completion_receipt::expected_t &publication
    ) const noexcept;

  private:
    struct impl;
    std::unique_ptr<impl> pimpl;
  };

}  // namespace models
