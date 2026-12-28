/**
 * @file src/platform/windows/display.h
 * @brief Declarations for the Windows display backend.
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// platform includes
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3dcommon.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <dxgi1_6.h>
#include <Unknwn.h>
#include <winrt/windows.graphics.capture.h>

// local includes
#include "src/platform/common.h"
#include "capture_timing.h"
#include "sbs_cursor.h"
#include "src/generated/sbs_adaptive_state_contract.h"
#include "src/host_sbs/adaptive_submission.h"
#include "src/stereo_depth.h"
#include "src/utility.h"
#include "src/video.h"

namespace platf::dxgi {
  extern const char *format_str[];

  // Add D3D11_CREATE_DEVICE_DEBUG here to enable the D3D11 debug runtime.
  // You should have a debugger like WinDbg attached to receive debug messages.
  auto constexpr D3D11_CREATE_DEVICE_FLAGS = 0;

  template<class T>
  void Release(T *dxgi) {
    dxgi->Release();
  }

  using factory1_t = util::safe_ptr<IDXGIFactory1, Release<IDXGIFactory1>>;
  using dxgi_t = util::safe_ptr<IDXGIDevice, Release<IDXGIDevice>>;
  using dxgi1_t = util::safe_ptr<IDXGIDevice1, Release<IDXGIDevice1>>;
  using device_t = util::safe_ptr<ID3D11Device, Release<ID3D11Device>>;
  using device1_t = util::safe_ptr<ID3D11Device1, Release<ID3D11Device1>>;
  using device_ctx_t = util::safe_ptr<ID3D11DeviceContext, Release<ID3D11DeviceContext>>;
  using adapter_t = util::safe_ptr<IDXGIAdapter1, Release<IDXGIAdapter1>>;
  using output_t = util::safe_ptr<IDXGIOutput, Release<IDXGIOutput>>;
  using output1_t = util::safe_ptr<IDXGIOutput1, Release<IDXGIOutput1>>;
  using output5_t = util::safe_ptr<IDXGIOutput5, Release<IDXGIOutput5>>;
  using output6_t = util::safe_ptr<IDXGIOutput6, Release<IDXGIOutput6>>;
  using dup_t = util::safe_ptr<IDXGIOutputDuplication, Release<IDXGIOutputDuplication>>;
  using texture2d_t = util::safe_ptr<ID3D11Texture2D, Release<ID3D11Texture2D>>;
  using resource_t = util::safe_ptr<IDXGIResource, Release<IDXGIResource>>;
  using resource1_t = util::safe_ptr<IDXGIResource1, Release<IDXGIResource1>>;
  using vs_t = util::safe_ptr<ID3D11VertexShader, Release<ID3D11VertexShader>>;
  using ps_t = util::safe_ptr<ID3D11PixelShader, Release<ID3D11PixelShader>>;
  using blend_t = util::safe_ptr<ID3D11BlendState, Release<ID3D11BlendState>>;
  using render_target_t = util::safe_ptr<ID3D11RenderTargetView, Release<ID3D11RenderTargetView>>;
  using shader_res_t = util::safe_ptr<ID3D11ShaderResourceView, Release<ID3D11ShaderResourceView>>;
  using buf_t = util::safe_ptr<ID3D11Buffer, Release<ID3D11Buffer>>;
  using sampler_state_t = util::safe_ptr<ID3D11SamplerState, Release<ID3D11SamplerState>>;
  using blob_t = util::safe_ptr<ID3DBlob, Release<ID3DBlob>>;
  using keyed_mutex_t = util::safe_ptr<IDXGIKeyedMutex, Release<IDXGIKeyedMutex>>;

  /** Compile one HLSL shader file with entry point main_ps or main_vs; null, and logged, on failure. */
  blob_t compile_pixel_shader(LPCSTR file);
  blob_t compile_vertex_shader(LPCSTR file);

  namespace detail {
    /** One external health publication per captured sample; control owns repeated heartbeats. */
    class host_sbs_telemetry_sample_gate_t {
    public:
      [[nodiscard]] bool accept(
        const std::uint64_t frame_id,
        const std::chrono::steady_clock::time_point sampled_at
      ) noexcept {
        const auto sample = std::pair {frame_id, sampled_at};
        if (last_sample == sample) {
          return false;
        }
        last_sample = sample;
        return true;
      }

      void reset() noexcept {
        last_sample.reset();
      }

    private:
      std::optional<std::pair<std::uint64_t, std::chrono::steady_clock::time_point>> last_sample;
    };

    /** Select the optional HDR Host-SBS warp+luma MRT without weakening the legacy fallback.
     *
     * The optimization is deliberately narrower than renderer authorization: only an already
     * authenticated V2 draw into a native P010 encoder surface may use it. Dump frames and local
     * RGB presentation retain the canonical RGB path, and any missing optional object fails open
     * to the established RGB -> Y/UV conversion rather than to flat output.
     */
    [[nodiscard]] constexpr bool host_sbs_p010_y_mrt_eligible(
      const bool authenticated_v2_draw,
      const bool linear_input,
      const bool hdr_output,
      const bool p010_output,
      const bool native_encoder_output,
      const bool dump_requested,
      const bool shader_available,
      const bool luma_target_available
    ) noexcept {
      return authenticated_v2_draw && linear_input && hdr_output && p010_output &&
             native_encoder_output && !dump_requested && shader_available &&
             luma_target_available;
    }

    /** Tracks whether a persistent encoder input already contains a converted Host-SBS output.
     *
     * A repeated packed SBS image can retain its last converted native input without another
     * RGB-to-YUV draw. Local RGB presentation still draws for each rotating swapchain backbuffer.
     */
    class host_sbs_encoder_input_state_t {
    public:
      [[nodiscard]] constexpr bool conversion_required(
        const bool repeats_prior_output,
        const bool local_rgb_presentation
      ) const noexcept {
        return local_rgb_presentation || !repeats_prior_output || !initialized_;
      }

      constexpr void mark_converted() noexcept {
        initialized_ = true;
      }

      constexpr void reset() noexcept {
        initialized_ = false;
      }

      [[nodiscard]] constexpr bool initialized() const noexcept {
        return initialized_;
      }

    private:
      bool initialized_ = false;
    };

    [[nodiscard]] constexpr bool host_sbs_window_authority_observation_needed(
      const bool has_depth_estimator,
      const bool renderer_uses_depth_pipeline
    ) noexcept {
      return has_depth_estimator && renderer_uses_depth_pipeline;
    }

    // Same-frame completion polling is allowed only inside encode-loop cadence slack. The
    // downstream reserve covers completed-depth postprocess, SBS warp/output, and NVENC submit;
    // late/high-rate frames therefore remain on the ordinary nonblocking path.
    // Low-rate streams have more real cadence slack, so let the scheduler-owned target expand the
    // wait beyond the original 3 ms tail. The absolute cap bounds added presentation latency and
    // yielded-query CPU time even when the next cadence target is far away.
    inline constexpr auto host_sbs_same_frame_poll_max_wait =
      std::chrono::milliseconds {8};
    inline constexpr auto host_sbs_same_frame_poll_downstream_reserve =
      std::chrono::milliseconds {3};
    enum class host_sbs_poll_lane_e { normal, interactive, fast_edit };
    /** How long a conversion may wait for its own depth while the depth setting is being moved. */
    struct host_sbs_setting_poll_t {
      using clock = std::chrono::steady_clock;
      clock::time_point edit_until {};
      clock::time_point backoff_until {};
      unsigned timely_edits = 0;

      void edited(clock::time_point now) noexcept {
        if (now >= edit_until) timely_edits = 0;
        edit_until = now + std::chrono::milliseconds {100};
      }

      bool active(clock::time_point now, bool focus = false) const noexcept {
        // Focus joins a matte even without a gesture. Only the gesture gets
        // a tail, so disabling Focus immediately ends its extra allowance.
        return (focus || now < edit_until) && now >= backoff_until;
      }

      host_sbs_poll_lane_e lane(clock::time_point now, bool focus) const noexcept {
        if (!active(now, focus)) return host_sbs_poll_lane_e::normal;
        return now < edit_until && timely_edits >= 4 ?
          host_sbs_poll_lane_e::fast_edit : host_sbs_poll_lane_e::interactive;
      }

      struct sample_t {
        bool fresh_90hz_hit = false;
        bool drew_current_warp = false;
      };

      void converted(clock::time_point now, clock::time_point target, sample_t sample) noexcept {
        // A cheap repeat or fallback says nothing about the cost of a fresh warp.
        if (sample.fresh_90hz_hit && sample.drew_current_warp &&
            active(now) && now + std::chrono::microseconds {1500} < target) {
          if (timely_edits < 4) ++timely_edits;
        } else {
          timely_edits = 0;
        }
        // Leave time for native submission. Back off even on a near miss.
        if (now + std::chrono::microseconds {500} >= target) {
          backoff_until = now + std::chrono::milliseconds {250};
        }
      }
    };
    inline constexpr auto host_sbs_same_frame_poll_min_budget =
      std::chrono::microseconds {250};
    inline constexpr std::uint32_t host_sbs_same_frame_poll_max_queries = 4096u;
    struct host_sbs_same_frame_poll_plan_t {
      std::chrono::steady_clock::time_point deadline {};
      std::chrono::steady_clock::duration budget {};
      bool eligible = false;
      bool limited_by_hard_cap = false;
    };

    enum class host_sbs_same_frame_poll_hit_bucket_e : std::uint8_t {
      within_2_ms,
      between_2_and_2_5_ms,
      between_2_5_and_3_ms,
      over_3_ms,
    };

    /** Classify a ready repeated-wait result without rounding its steady-clock duration. */
    [[nodiscard]] constexpr host_sbs_same_frame_poll_hit_bucket_e
    host_sbs_same_frame_poll_hit_bucket(
      const std::chrono::steady_clock::duration wait_duration
    ) noexcept {
      if (wait_duration <= std::chrono::milliseconds {2}) {
        return host_sbs_same_frame_poll_hit_bucket_e::within_2_ms;
      }
      if (wait_duration <= std::chrono::microseconds {2500}) {
        return host_sbs_same_frame_poll_hit_bucket_e::between_2_and_2_5_ms;
      }
      if (wait_duration <= std::chrono::milliseconds {3}) {
        return host_sbs_same_frame_poll_hit_bucket_e::between_2_5_and_3_ms;
      }
      // With cadence-adaptive polling this is the intentional extended readiness tail. The
      // separate planned-budget and timeout-limit telemetry distinguishes useful slack from a
      // hard-cap or cadence-bound miss.
      return host_sbs_same_frame_poll_hit_bucket_e::over_3_ms;
    }

    enum class host_sbs_same_frame_completion_e : std::uint8_t {
      keep_pending,
      adopt_exact,
      discard_ready,
    };

    /** Decide slot ownership after polling without inspecting mutable estimator resources. */
    [[nodiscard]] constexpr host_sbs_same_frame_completion_e
    host_sbs_same_frame_completion(
      const bool ready,
      const bool completed_frame_valid,
      const std::uint64_t completed_frame_id,
      const std::uint64_t candidate_frame_id
    ) noexcept {
      if (!ready) {
        return host_sbs_same_frame_completion_e::keep_pending;
      }
      return completed_frame_valid && completed_frame_id == candidate_frame_id ?
               host_sbs_same_frame_completion_e::adopt_exact :
               host_sbs_same_frame_completion_e::discard_ready;
    }

    /** Partition every newly submitted same-frame query into exactly one diagnostic outcome. */
    enum class host_sbs_same_frame_poll_outcome_e : std::uint8_t {
      immediate_hit,
      wait_hit,
      cadence_ineligible_busy,
      eligible_timeout,
      ready_failure,
      wait_unavailable_busy,
    };

    [[nodiscard]] constexpr host_sbs_same_frame_poll_outcome_e
    host_sbs_same_frame_poll_outcome(
      const bool plan_eligible,
      const bool wait_attempted,
      const bool timed_out,
      const host_sbs_same_frame_completion_e completion
    ) noexcept {
      if (completion == host_sbs_same_frame_completion_e::adopt_exact) {
        return wait_attempted ?
                 host_sbs_same_frame_poll_outcome_e::wait_hit :
                 host_sbs_same_frame_poll_outcome_e::immediate_hit;
      }
      if (completion == host_sbs_same_frame_completion_e::discard_ready) {
        return host_sbs_same_frame_poll_outcome_e::ready_failure;
      }
      if (!plan_eligible) {
        return host_sbs_same_frame_poll_outcome_e::cadence_ineligible_busy;
      }
      return timed_out ?
               host_sbs_same_frame_poll_outcome_e::eligible_timeout :
               host_sbs_same_frame_poll_outcome_e::wait_unavailable_busy;
    }

    /** Bound a matched-frame transaction query by the encode cadence scheduler.
     * Capture/content timestamps are deliberately absent: they identify pixels but do not own the
     * encode deadline. An unavailable, late, or too-small budget fails open to nonblocking output.
     * A second poll in the same delivery can spend only the remaining part of the first plan.
     */
    [[nodiscard]] constexpr host_sbs_same_frame_poll_plan_t
    host_sbs_same_frame_poll_plan(
      const bool transaction_enqueued,
      const bool snapshot_debug_inputs,
      const std::optional<std::chrono::steady_clock::time_point> next_encode_target,
      const std::chrono::steady_clock::time_point now,
      const std::optional<host_sbs_same_frame_poll_plan_t> &earlier_poll = std::nullopt,
      const host_sbs_poll_lane_e lane = host_sbs_poll_lane_e::normal
    ) noexcept {
      host_sbs_same_frame_poll_plan_t plan;
      if (transaction_enqueued && !snapshot_debug_inputs && next_encode_target) {
        auto cadence_deadline =
          *next_encode_target - host_sbs_same_frame_poll_downstream_reserve;
        if (cadence_deadline > now &&
            cadence_deadline - now >= host_sbs_same_frame_poll_min_budget) {
          // Extend only an already eligible fresh submission. A previous root
          // always retains its original deadline and a late draw never waits.
          if (lane != host_sbs_poll_lane_e::normal && !earlier_poll) {
            cadence_deadline = *next_encode_target -
              std::chrono::microseconds {lane == host_sbs_poll_lane_e::fast_edit ? 1500 : 2000};
          }
          const auto hard_deadline = now + host_sbs_same_frame_poll_max_wait;
          const auto deadline = std::min(hard_deadline, cadence_deadline);
          plan = {deadline, deadline - now, true, hard_deadline <= cadence_deadline};
        }
      }
      if (earlier_poll) {
        plan.deadline = std::min(plan.deadline, earlier_poll->deadline);
        plan.budget = plan.deadline > now ?
          plan.deadline - now : std::chrono::steady_clock::duration::zero();
        plan.eligible = plan.eligible && earlier_poll->eligible &&
          plan.budget >= host_sbs_same_frame_poll_min_budget;
        plan.limited_by_hard_cap = earlier_poll->limited_by_hard_cap;
      }
      return plan;
    }

    enum class host_sbs_depth_reuse_kind_e : std::uint8_t {
      none,
      exact_content,
      exact_roi_damage,
    };

    /** An existing exact captured-source result, not an inference or reusable-depth owner. */
    struct host_sbs_completed_source_proof_t {
      std::uint64_t frame_id = 0u;
      std::optional<std::chrono::steady_clock::time_point> source_timestamp;
      bool route_matches = false;

      [[nodiscard]] constexpr bool matches(
        const std::optional<std::chrono::steady_clock::time_point> &current_source
      ) const noexcept {
        return frame_id != 0u && route_matches && source_timestamp && current_source &&
               *source_timestamp == *current_source;
      }
    };

    enum class host_sbs_completed_source_action_e : std::uint8_t {
      observe,
      render_matched,
      repeat_packed,
    };

    /** Separate exact-image completion from DDup's authority to reuse analysis for new images. */
    struct host_sbs_source_admission_t {
      bool pipeline_active = false;
      bool parallax_v2_renderer = false;
      bool snapshot_debug_inputs = false;
      bool authority_reprocess_pending = false;
      bool producer_terminal = false;
      bool interactive_move_size = false;
      bool setting_changed = false;
      bool text_changed = false;  ///< A text game's helper has reported since the last submission.

      [[nodiscard]] constexpr bool retention_allowed() const noexcept {
        return pipeline_active && !snapshot_debug_inputs && !setting_changed &&
               !authority_reprocess_pending && !producer_terminal;
      }

      [[nodiscard]] constexpr bool ddup_reuse_allowed(
        const std::optional<std::chrono::steady_clock::time_point> &content_timestamp
      ) const noexcept {
        // New text is due for the next submission. A completion of this very capture that has
        // just come in is still drawn first, so a moving picture is submitted no more often.
        return retention_allowed() && !text_changed && content_timestamp.has_value();
      }

      [[nodiscard]] constexpr bool completed_source_allowed() const noexcept {
        // WGC has an exact captured-image identity despite lacking a DDup content clock.
        return retention_allowed() && parallax_v2_renderer && !interactive_move_size;
      }

      // A changed depth setting needs its own geometry, so it always submits. Only the comparison
      // of the pictures' depth can ignore the change, never a retry or a Focus change.
      [[nodiscard]] constexpr bool setting_edit(bool retry, bool focus_changed) const noexcept {
        return pipeline_active && setting_changed && !retry && !focus_changed;
      }

      [[nodiscard]] constexpr bool detector_allowed(
        const std::optional<std::chrono::steady_clock::time_point> &content_timestamp,
        bool editing
      ) const noexcept {
        auto detector = *this;
        if (editing) detector.setting_changed = false;
        detector.text_changed = false;  // Text does not decide about depth.
        return detector.ddup_reuse_allowed(content_timestamp);
      }
    };

    /** The depth the next picture is asked for: the running setting of its mode, or the fixed one.
     * A text game uses Host depth but follows the Game 3D setting. */
    [[nodiscard]] inline stereo_depth::setting_t requested_depth(const config::video_t::sbs_t &settings, const bool game) noexcept {
      const auto &live = game ? settings.live_game_depth : settings.live_depth;
      return live ? live->load() : settings.depth;
    }

    /** A game's own picture was drawn, and the game was told another setting than the present one. */
    [[nodiscard]] inline bool packed_setting_pending(
      const config::video_t::sbs_t &settings,
      const std::optional<stereo_depth::setting_t> &applied
    ) noexcept {
      return applied && requested_depth(settings, true) != *applied;
    }

    /** Consume or redeliver work already completed for this immutable captured image.
     *
     * This runs before changed-source arbitration. The caller separately proves that retained
     * pixels belong to this completed publication; real analysis ownership does not advance.
     * Content timestamps alone are insufficient: a new cursor presentation must still be handled.
     */
    [[nodiscard]] constexpr host_sbs_completed_source_action_e host_sbs_completed_source_action(
      const std::optional<std::chrono::steady_clock::time_point> &current_source,
      const host_sbs_source_admission_t &admission,
      const host_sbs_completed_source_proof_t &matched,
      const host_sbs_completed_source_proof_t &packed
    ) noexcept {
      if (!admission.completed_source_allowed()) {
        return host_sbs_completed_source_action_e::observe;
      }
      if (matched.matches(current_source)) {
        return host_sbs_completed_source_action_e::render_matched;
      }
      return packed.matches(current_source) ?
               host_sbs_completed_source_action_e::repeat_packed :
               host_sbs_completed_source_action_e::observe;
    }

    /** One current-color/cache/render authority regardless of proof acquisition path. */
    struct host_sbs_depth_reuse_authorization_t {
      host_sbs_depth_reuse_kind_e kind = host_sbs_depth_reuse_kind_e::none;
      std::uint64_t baseline_frame_id = 0u;
      std::uint64_t current_frame_id = 0u;
      bool text_mask_safe = false;

      [[nodiscard]] constexpr bool valid() const noexcept {
        if (
          kind == host_sbs_depth_reuse_kind_e::none || !text_mask_safe ||
          baseline_frame_id == 0u || current_frame_id <= baseline_frame_id
        ) {
          return false;
        }
        switch (kind) {
          case host_sbs_depth_reuse_kind_e::none:
            return false;
          case host_sbs_depth_reuse_kind_e::exact_content:
          case host_sbs_depth_reuse_kind_e::exact_roi_damage:
            return true;
        }
        return false;
      }
    };

    [[nodiscard]] constexpr host_sbs_depth_reuse_authorization_t
    make_host_sbs_depth_reuse_authorization(
      const host_sbs_depth_reuse_kind_e kind,
      const std::uint64_t baseline_frame_id,
      const std::uint64_t current_frame_id,
      const bool text_mask_safe
    ) noexcept {
      host_sbs_depth_reuse_authorization_t result {
        .kind = kind,
        .baseline_frame_id = baseline_frame_id,
        .current_frame_id = current_frame_id,
        .text_mask_safe = text_mask_safe,
      };
      return result.valid() ? result : host_sbs_depth_reuse_authorization_t {};
    }

    [[nodiscard]] constexpr bool host_sbs_cached_geometry_render_allowed(
      const bool dedup_gate_open,
      const bool renderer_authenticated,
      const host_sbs_depth_reuse_authorization_t &authorization,
      const std::uint64_t cached_frame_id,
      const std::uint64_t current_frame_id,
      const bool cached_resources_complete
    ) noexcept {
      return dedup_gate_open && renderer_authenticated && authorization.valid() &&
             authorization.baseline_frame_id == cached_frame_id &&
             authorization.current_frame_id == current_frame_id &&
             cached_resources_complete;
    }

    /** Retain authenticated V2 lineage independently of current-frame reuse authorization. */
    [[nodiscard]] constexpr bool host_sbs_latest_v2_completion_retention_allowed(
      const bool renderer_authenticated,
      const bool result_authenticated,
      const bool completion_route_matches_current,
      const bool submission_class_matches
    ) noexcept {
      return renderer_authenticated && result_authenticated &&
             completion_route_matches_current && submission_class_matches;
    }

    /** Reset retained lineage only when its resource aliases or authority route are invalid. */
    [[nodiscard]] constexpr bool host_sbs_latest_v2_lineage_reset_required(
      const bool lineage_authenticated,
      const bool route_matches_current,
      const bool snapshot_debug_inputs,
      const bool authority_reprocess_pending,
      const bool producer_terminal
    ) noexcept {
      return lineage_authenticated &&
             (!route_matches_current || snapshot_debug_inputs || authority_reprocess_pending ||
              producer_terminal);
    }

    /** CPU shadow for an immutable-by-value GPU upload. The caller commits only after the D3D
     * create/update operation has been submitted successfully. */
    template<typename T>
    class uploaded_value_state_t {
    public:
      [[nodiscard]] constexpr bool is_current(const T &value) const {
        return value_ && *value_ == value;
      }

      constexpr void commit(const T &value) {
        value_ = value;
      }

      constexpr void reset() noexcept {
        value_.reset();
      }

    private:
      std::optional<T> value_;
    };

    /** Non-owning scope guard for one successful IDXGIKeyedMutex acquisition.
     *
     * Keeping this generic makes the ownership contract testable without a D3D device. The
     * referenced mutex must outlive the guard, as it does for a capture image or encoder context.
     */
    template<typename KeyedMutex>
    class keyed_mutex_lock_t {
    public:
      explicit keyed_mutex_lock_t(KeyedMutex *mutex) noexcept:
          mutex_ {mutex} {
      }

      keyed_mutex_lock_t(const keyed_mutex_lock_t &) = delete;
      keyed_mutex_lock_t &operator=(const keyed_mutex_lock_t &) = delete;

      ~keyed_mutex_lock_t() noexcept {
        if (locked_) {
          mutex_->ReleaseSync(release_key_);
        }
      }

      [[nodiscard]] HRESULT lock(
        UINT64 acquire_key = 0,
        DWORD timeout_ms = INFINITE,
        UINT64 release_key = 0
      ) noexcept {
        if (locked_) {
          return S_OK;
        }
        if (!mutex_) {
          return E_POINTER;
        }

        const auto status = mutex_->AcquireSync(acquire_key, timeout_ms);
        if (status == S_OK) {
          locked_ = true;
          release_key_ = release_key;
        }
        return status;
      }

      [[nodiscard]] bool owns_lock() const noexcept {
        return locked_;
      }

    private:
      KeyedMutex *mutex_;
      UINT64 release_key_ = 0;
      bool locked_ = false;
    };

    template<typename Timestamp>
    struct ddup_timestamp_selection_t {
      std::optional<Timestamp> presentation_timestamp;
      std::optional<Timestamp> content_timestamp;
    };

    /** Advance Desktop Duplication timestamp state for one acquired frame.
     *
     * Cursor movement advances presentation cadence but retains the last desktop-content time;
     * a present advances both, even when a newer cursor update shares the acquisition.
     */
    template<typename Timestamp>
    constexpr ddup_timestamp_selection_t<Timestamp> select_ddup_timestamps(
      std::optional<Timestamp> present_timestamp,
      std::optional<Timestamp> mouse_timestamp,
      std::optional<Timestamp> retained_content_timestamp
    ) {
      auto presentation_timestamp = present_timestamp;
      if (
        mouse_timestamp &&
        (!presentation_timestamp || *presentation_timestamp < *mouse_timestamp)
      ) {
        presentation_timestamp = mouse_timestamp;
      }
      if (present_timestamp) {
        retained_content_timestamp = present_timestamp;
      }
      return {presentation_timestamp, retained_content_timestamp};
    }

    /** Desktop Duplication pixels dropped while an external export owned the encoded output.
     *
     * While an encoder converts a live export, capture forwards each acquisition as metadata and
     * copies no present. DDup reports a present only once, so when the export releases the output
     * no retained surface holds the current desktop, and a static desktop may never present again.
     * The first acquisition after the release is therefore read as a whole-desktop present even
     * when only the pointer changed: its surface always holds the complete desktop, with damage
     * unknown. If none arrives before a capture timeout, the output is duplicated again once; the
     * new duplication's first acquisition returns the whole desktop.
     */
    class ddup_dropped_desktop_t {
    public:
      struct acquisition_t {
        bool skip_pixels = false;  ///< Forward timestamps and cursor metadata only.
        bool read_desktop = false;  ///< Copy the acquired surface, present or not.
        bool unknown_damage = false;  ///< No dirty metadata relates the copy to retained pixels.
      };

      /** Plan one successful acquisition. */
      [[nodiscard]] acquisition_t acquire(bool export_owns_output, bool has_present) noexcept {
        if (export_owns_output) {
          if (has_present) {
            dropped_ = true;
            reduplicated_ = false;
          }
          return {true, false, false};
        }
        return {false, has_present || dropped_, dropped_};
      }

      /** Whether a timed-out acquisition re-duplicates the output now: once per drop. */
      [[nodiscard]] bool reduplicate_on_timeout(bool export_owns_output) noexcept {
        if (!dropped_ || export_owns_output || reduplicated_) {
          return false;
        }
        reduplicated_ = true;
        return true;
      }

      /** A whole desktop surface was copied again. */
      void copied() noexcept {
        dropped_ = false;
        reduplicated_ = false;
      }

      [[nodiscard]] bool dropped() const noexcept {
        return dropped_;
      }

    private:
      bool dropped_ = false;
      bool reduplicated_ = false;
    };

    inline constexpr std::size_t ddup_damage_history_frame_budget = 128u;
    inline constexpr std::size_t ddup_damage_history_rect_budget = 4096u;
    inline constexpr std::size_t ddup_damage_frame_rect_budget = 512u;
    inline constexpr UINT ddup_damage_metadata_byte_budget = 64u * 1024u;

    /** DDup only promises dirty/move lists when update metadata is present.
     *
     * A delivered content present with a zero metadata byte count is not proof that no pixels
     * changed. Keep that acquisition as an explicit history discontinuity instead of committing a
     * known-empty update.
     */
    [[nodiscard]] constexpr bool ddup_frame_damage_metadata_available(
      const DXGI_OUTDUPL_FRAME_INFO &frame_info
    ) noexcept {
      return frame_info.LastPresentTime.QuadPart != 0 &&
             frame_info.AccumulatedFrames != 0u &&
             frame_info.TotalMetadataBufferSize != 0u &&
             frame_info.TotalMetadataBufferSize <= ddup_damage_metadata_byte_budget &&
             !frame_info.ProtectedContentMaskedOut;
    }

    /** One new desktop present, rather than a coalesced acquisition. This says nothing
     * about decoder frames that were never presented. A successful copy and an uninterrupted
     * capture chain are separate prerequisites before exporting this evidence.
     */
    [[nodiscard]] constexpr bool ddup_frame_has_one_desktop_present(
      const DXGI_OUTDUPL_FRAME_INFO &frame_info
    ) noexcept {
      return frame_info.LastPresentTime.QuadPart > 0 &&
             frame_info.AccumulatedFrames == 1u &&
             !frame_info.ProtectedContentMaskedOut;
    }

    /** Conservative answer for damage accumulated between two committed DDup surfaces. */
    enum class ddup_damage_intersection_e : std::uint8_t {
      unknown,
      unchanged,
      changed,
    };

    /** One acquired DDup present's normalized dirty coverage.
     *
     * Move rectangles contribute both their source and destination rectangles. `known == false`
     * is an explicit discontinuity: callers must not infer an unchanged ROI across this update.
     */
    struct ddup_damage_update_t {
      bool known = false;
      std::vector<RECT> rects;
      // Explicit acquired-surface evidence; independent of dirty-rectangle availability.
      // Kept last so existing authored damage-only aggregates remain unknown by default.
      bool single_desktop_present = false;
    };

    /** Immutable identity of one desktop surface actually committed by capture's copy. */
    class ddup_damage_history_t;

    struct ddup_damage_snapshot_t {
      std::shared_ptr<const ddup_damage_history_t> history;
      std::uint64_t token = 0u;
      bool single_desktop_present = false;
    };

    enum class ddup_capture_copy_kind_e : std::uint8_t {
      full,
      none,
      region,
    };

    struct ddup_capture_copy_plan_t {
      ddup_capture_copy_kind_e kind = ddup_capture_copy_kind_e::full;
      RECT region {};
    };

    /** The caller observed two adjacent committed surfaces and DDup reported exactly one
     * intervening desktop present. Skipped captures, coalesced presents and unrelated histories
     * are unknown. This is neither pixel equality nor subtitle/model observation authority.
     */
    [[nodiscard]] inline bool ddup_adjacent_desktop_present_observed(
      const std::optional<ddup_damage_snapshot_t> &from,
      const std::optional<ddup_damage_snapshot_t> &through
    ) noexcept {
      return from && through && from->history &&
             from->history.get() == through->history.get() &&
             from->token != 0u && from->token != UINT64_MAX &&
             through->token == from->token + 1u && through->single_desktop_present;
    }

    /** Validate and normalize DDup dirty/move metadata into capture-texture coordinates. */
    [[nodiscard]] ddup_damage_update_t make_ddup_damage_update(
      std::span<const RECT> dirty_rects,
      std::span<const DXGI_OUTDUPL_MOVE_RECT> move_rects,
      LONG width,
      LONG height,
      bool metadata_valid = true
    );

    /** Bounded, thread-safe history shared by capture images and the encode thread. */
    class ddup_damage_history_t:
        public std::enable_shared_from_this<ddup_damage_history_t> {
    public:
      [[nodiscard]] ddup_damage_snapshot_t commit(ddup_damage_update_t update);

      [[nodiscard]] bool has_complete_interval(
        std::uint64_t from_exclusive,
        std::uint64_t through_inclusive
      ) const;

      [[nodiscard]] ddup_damage_intersection_e query(
        std::uint64_t from_exclusive,
        std::uint64_t through_inclusive,
        const RECT &region
      ) const;

      /** Copy bounds across an exact retained interval. Unknown/invalid/full coverage all
       * require the ordinary whole-surface copy; none authorizes retaining unknown pixels.
       */
      [[nodiscard]] ddup_capture_copy_plan_t plan_copy(
        std::uint64_t from_exclusive,
        std::uint64_t through_inclusive,
        const ddup_damage_update_t &current_update,
        const RECT &old_cursor,
        LONG width,
        LONG height
      ) const;

    private:
      struct range_t {
        std::size_t first = 0u;
        std::size_t count = 0u;
      };

      // Caller holds mutex_. A same-token interval contains no intervening update.
      [[nodiscard]] std::optional<range_t> retained_range_locked(
        std::uint64_t from_exclusive,
        std::uint64_t through_inclusive
      ) const;

      struct entry_t {
        std::uint64_t token = 0u;
        bool known = false;
        std::vector<RECT> rects;
      };

      mutable std::mutex mutex_;
      std::deque<entry_t> entries_;
      std::size_t retained_rects_ = 0u;
      std::uint64_t next_token_ = 1u;
    };

    /** Capture's private texture identity and exact damage history select one conservative
     * desktop copy. Cursor restoration uses the same acquired current desktop, before drawing
     * the new cursor. This never supplies Host SBS model/reuse authority.
     */
    [[nodiscard]] ddup_capture_copy_plan_t plan_ddup_capture_copy(
      std::uint64_t image_desktop_serial,
      std::uint64_t current_desktop_serial,
      const std::optional<ddup_damage_snapshot_t> &image_damage,
      const std::optional<ddup_damage_snapshot_t> &previous_damage,
      const ddup_damage_update_t &current_update,
      const RECT &old_cursor,
      LONG width,
      LONG height
    );

    /** Verify continuity in one retained history without examining rectangle geometry. */
    [[nodiscard]] bool has_complete_ddup_damage_between(
      const std::optional<ddup_damage_snapshot_t> &from,
      const std::optional<ddup_damage_snapshot_t> &through
    );

    /** Query only when both snapshots belong to the same retained exact history range. */
    [[nodiscard]] ddup_damage_intersection_e query_ddup_damage_between(
      const std::optional<ddup_damage_snapshot_t> &from,
      const std::optional<ddup_damage_snapshot_t> &through,
      const RECT &region
    );

    /** Transitive exact ROI proof with one rolling damage anchor, separate from model identity.
     * Every unchecked interval must remain completely retained; an unknown/dirty interval or
     * placement change invalidates the proof until a newly captured inference seeds it again.
     */
    class ddup_unchanged_roi_proof_t {
    public:
      void reset() noexcept;
      void reset(const std::optional<ddup_damage_snapshot_t> &baseline, const RECT &region);
      [[nodiscard]] bool observe(
        const std::optional<ddup_damage_snapshot_t> &current,
        const RECT &region
      );

    private:
      std::optional<ddup_damage_snapshot_t> anchor_;
      RECT region_ {};
    };

    enum class host_sbs_ddup_reuse_proof_e : std::uint8_t {
      none,
      content_clock,
      roi_damage,
    };

    /** Convert cache proof acquisition into the shared render authorization. Exact proof wins. */
    [[nodiscard]] constexpr host_sbs_depth_reuse_authorization_t
    select_host_sbs_cached_depth_reuse(
      const host_sbs_ddup_reuse_proof_e exact_proof,
      const std::uint64_t baseline_frame_id,
      const std::uint64_t current_frame_id
    ) noexcept {
      switch (exact_proof) {
        case host_sbs_ddup_reuse_proof_e::content_clock:
          return make_host_sbs_depth_reuse_authorization(
            host_sbs_depth_reuse_kind_e::exact_content,
            baseline_frame_id,
            current_frame_id,
            true
          );
        case host_sbs_ddup_reuse_proof_e::roi_damage:
          return make_host_sbs_depth_reuse_authorization(
            host_sbs_depth_reuse_kind_e::exact_roi_damage,
            baseline_frame_id,
            current_frame_id,
            true
          );
        case host_sbs_ddup_reuse_proof_e::none:
          break;
      }
      return {};
    }

    /** Classify the pixel proof for bounded current-color reuse.
     *
     * Full-source reuse requires the established DDup content-clock identity. ROI reuse also
     * requires one continuous damage history and may bridge changed content timestamps only when
     * every committed dirty/move record stays outside the exact analysis crop.
     */
    [[nodiscard]] host_sbs_ddup_reuse_proof_e classify_host_sbs_ddup_reuse(
      const std::optional<std::chrono::steady_clock::time_point> &inferred_content,
      const std::optional<ddup_damage_snapshot_t> &inferred_damage,
      bool video_region,
      const RECT &input_region,
      const std::optional<std::chrono::steady_clock::time_point> &current_content,
      const std::optional<ddup_damage_snapshot_t> &current_damage
    );
  }  // namespace detail

  class gpu_cursor_t {
  public:
    gpu_cursor_t() = default;

    void set_pos(LONG topleft_x, LONG topleft_y, LONG display_width, LONG display_height, DXGI_MODE_ROTATION display_rotation, bool visible) {
      this->topleft_x = topleft_x;
      this->topleft_y = topleft_y;
      this->display_width = display_width;
      this->display_height = display_height;
      this->display_rotation = display_rotation;
      this->visible = visible;
      update_viewport();
    }

    void set_texture(LONG texture_width, LONG texture_height, texture2d_t &&texture) {
      this->texture = std::move(texture);
      this->texture_width = texture_width;
      this->texture_height = texture_height;
      update_viewport();
    }

    void update_viewport() {
      switch (display_rotation) {
        case DXGI_MODE_ROTATION_UNSPECIFIED:
        case DXGI_MODE_ROTATION_IDENTITY:
          cursor_view.TopLeftX = topleft_x;
          cursor_view.TopLeftY = topleft_y;
          cursor_view.Width = texture_width;
          cursor_view.Height = texture_height;
          break;

        case DXGI_MODE_ROTATION_ROTATE90:
          cursor_view.TopLeftX = topleft_y;
          cursor_view.TopLeftY = display_width - texture_width - topleft_x;
          cursor_view.Width = texture_height;
          cursor_view.Height = texture_width;
          break;

        case DXGI_MODE_ROTATION_ROTATE180:
          cursor_view.TopLeftX = display_width - texture_width - topleft_x;
          cursor_view.TopLeftY = display_height - texture_height - topleft_y;
          cursor_view.Width = texture_width;
          cursor_view.Height = texture_height;
          break;

        case DXGI_MODE_ROTATION_ROTATE270:
          cursor_view.TopLeftX = display_height - texture_height - topleft_y;
          cursor_view.TopLeftY = topleft_x;
          cursor_view.Width = texture_height;
          cursor_view.Height = texture_width;
          break;
      }
    }

    texture2d_t texture;
    LONG texture_width = 0;
    LONG texture_height = 0;

    LONG topleft_x = 0;
    LONG topleft_y = 0;

    LONG display_width = 0;
    LONG display_height = 0;
    DXGI_MODE_ROTATION display_rotation = DXGI_MODE_ROTATION_IDENTITY;

    shader_res_t input_res;

    D3D11_VIEWPORT cursor_view {0, 0, 0, 0, 0.0f, 1.0f};

    bool visible = false;
  };

  class display_base_t: public display_t {
  public:
    int init(const ::video::config_t &config, const std::string &display_name, capture_backend_e backend);

    capture_e capture(const push_captured_image_cb_t &push_captured_image_cb, const pull_free_image_cb_t &pull_free_image_cb, bool *cursor) override;

    // Only local presentation supplies this callback. It is sampled on the capture/presenter
    // owner thread and bounds waits while that same thread has retained GPU/presentation work.
    capture_e capture_with_pending_work(
      const push_captured_image_cb_t &push_captured_image_cb,
      const pull_free_image_cb_t &pull_free_image_cb,
      bool *cursor,
      const std::function<bool()> &has_pending_work
    );

    void set_client_frame_rate(int framerate, int framerate_x100) override;

    // Local presentation follows its physical sink's milliHz contract, without client-rate
    // rounding or the remote NTSC-rate interpretation.
    void set_local_frame_rate_millihz(int refresh_millihz);

    // Set only when a desktop switch prevented DDup initialization.
    bool retry_input_desktop = false;
    factory1_t factory;
    adapter_t adapter;
    output_t output;
    device_t device;
    device_ctx_t device_ctx;
    DXGI_RATIONAL display_refresh_rate;
    int display_refresh_rate_rounded;

    DXGI_MODE_ROTATION display_rotation = DXGI_MODE_ROTATION_UNSPECIFIED;
    // Where this output is on the Windows desktop, in the coordinates windows are reported in.
    // offset_x/offset_y are not that: they are shifted so the whole desktop starts at 0x0 for
    // touch input, and differ as soon as another output lies above or left of the primary one.
    int screen_x = 0;
    int screen_y = 0;

    [[nodiscard]] RECT screen_rect() const {
      return {screen_x, screen_y, screen_x + width, screen_y + height};
    }

    int width_before_rotation;
    int height_before_rotation;

    // Guarded by client_frame_rate_mutex once capture() is running: a live 0x3007 video-mode
    // change republishes the cadence from the encode thread while capture is in flight.
    int client_frame_rate = 0;
    DXGI_RATIONAL client_frame_rate_strict {};
    // Bumped by set_client_frame_rate() whenever the published cadence actually changes. The
    // capture loop watches it so it can re-derive its pacing interval without a display reinit.
    std::atomic<std::uint64_t> client_frame_rate_generation {0};
    std::mutex client_frame_rate_mutex;

    // Nonzero (the owning encoder's token) while a streaming encoder converts a live external
    // packed export and therefore never reads this desktop. Capture then forwards only timestamps
    // and cursor metadata instead of copying pixels. An owner clears only its own token.
    std::atomic<std::uint64_t> external_pixels_owner {0};

    DXGI_FORMAT capture_format;
    D3D_FEATURE_LEVEL feature_level;

    std::unique_ptr<high_precision_timer> timer = create_high_precision_timer();

    virtual bool is_hdr() override;
    virtual bool get_hdr_metadata(SS_HDR_METADATA &metadata) override;
    std::optional<float> get_sdr_white_nits();

    const char *dxgi_format_to_string(DXGI_FORMAT format);
    const char *colorspace_to_string(DXGI_COLOR_SPACE_TYPE type);
    virtual std::vector<DXGI_FORMAT> get_supported_capture_formats() = 0;

  protected:
    int get_pixel_pitch() {
      return (capture_format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 8 : 4;
    }

    virtual capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) = 0;
    // Queried immediately after an ordinary source snapshot reports a timeout.
    virtual bool snapshot_filtered_acquisition() const noexcept { return false; }
    virtual capture_e release_snapshot() = 0;
    virtual int complete_img(img_t *img, bool dummy) = 0;

  private:
    void publish_capture_frame_rate(int framerate, DXGI_RATIONAL strict);
  };

  /**
   * Display component for devices that use hardware encoders.
   */
  class display_vram_t: public display_base_t, public std::enable_shared_from_this<display_vram_t> {
  public:
    std::shared_ptr<img_t> alloc_img() override;
    int dummy_img(img_t *img_base) override;
    int complete_img(img_t *img_base, bool dummy) override;
    std::vector<DXGI_FORMAT> get_supported_capture_formats() override;

    bool is_codec_supported(std::string_view name, const ::video::config_t &config) override;

    native_encode_owner_t make_nvenc_encode_device(
      const video::config_t &client_config,
      const video::sunshine_colorspace_t &colorspace
    ) override;

    std::atomic<uint32_t> next_image_id;
  };

  /**
   * Display duplicator that uses the DirectX Desktop Duplication API.
   */
  class duplication_t {
  public:
    dup_t dup;
    bool has_frame {};
    bool access_lost = false;
    std::chrono::steady_clock::time_point last_protected_content_warning_time {};

    int init(display_base_t *display);
    capture_e next_frame(DXGI_OUTDUPL_FRAME_INFO &frame_info, std::chrono::milliseconds timeout, resource_t::pointer *res_p);
    detail::ddup_damage_update_t damage_update(
      const DXGI_OUTDUPL_FRAME_INFO &frame_info,
      DXGI_MODE_ROTATION rotation,
      LONG width,
      LONG height
    );
    capture_e reset(dup_t::pointer dup_p = dup_t::pointer());
    capture_e release_frame();

    ~duplication_t();

  private:
    std::vector<std::byte> damage_metadata_;
  };

  /**
   * Display backend that uses DDAPI with a hardware encoder.
   */
  class display_ddup_vram_t: public display_vram_t {
  public:
    int init(const ::video::config_t &config, const std::string &display_name);

    capture_backend_e capture_backend() const noexcept override {
      return capture_backend_e::ddup;
    }

    capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) override;
    capture_e release_snapshot() override;

    // Replaces the duplication in place so its first acquisition returns the whole desktop.
    capture_e reduplicate_output();

    void invalidate_topology_history() {
      ++desktop_serial_;
      last_content_timestamp.reset();
      damage_history.reset();
      last_ddup_damage.reset();
      damage_chain_valid = false;
      dropped_desktop = {};
      cursor_shape.reset();
      cursor_alpha = {};
      cursor_xor = {};
      last_delivered_cursor = {};
      last_delivery_skipped_pixels = false;
      last_pixel_cursor_visible = false;
    }

    // Depth-capable converters may overlap while the same display keeps capturing.
    void add_damage_observer() noexcept;
    void remove_damage_observer() noexcept;

    duplication_t dup;
    sampler_state_t sampler_linear;

    blend_t blend_alpha;
    blend_t blend_invert;
    blend_t blend_disable;

    ps_t cursor_ps;
    vs_t cursor_vs;

    gpu_cursor_t cursor_alpha;
    gpu_cursor_t cursor_xor;
    // CPU shape data is immutable after publication and safe to upload on an encoder device.
    std::shared_ptr<const sbs_cursor::shape_t> cursor_shape;

    std::optional<std::chrono::steady_clock::time_point> last_content_timestamp;
    std::shared_ptr<detail::ddup_damage_history_t> damage_history;
    std::optional<detail::ddup_damage_snapshot_t> last_ddup_damage;
    bool damage_chain_valid = true;
    // Presents acquired without a copy while external_pixels_owner was set, and their recovery.
    detail::ddup_dropped_desktop_t dropped_desktop;
    // Compare against the last delivered cursor only when its pixel ownership can be reused.
    sbs_cursor::snapshot_t last_delivered_cursor;
    bool last_delivery_skipped_pixels = false;
    // The most recent image with desktop pixels may precede a metadata-only delivery.
    bool last_pixel_cursor_visible = false;

  private:
    bool snapshot_filtered_acquisition() const noexcept override { return dup.has_frame; }
    std::atomic<unsigned> damage_observers_ {0};
    std::uint64_t desktop_serial_ = 0;
    detail::ddup_acquisition_counts_t acquisition_counts_;
    std::chrono::steady_clock::time_point acquisition_window_ {};
  };

  /**
   * Display duplicator that uses the Windows.Graphics.Capture API.
   */
  class wgc_capture_t {
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice uwp_device {nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem item {nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool frame_pool {nullptr};
    // Revoke before closing the pool. Late callbacks own only delivery state.
    winrt::event_token frame_arrived_token {};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession capture_session {nullptr};
    // Last successful cursor configuration for this session; capture health is checked separately.
    std::optional<bool> cursor_capture_enabled;
    using capture_frame_t = winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame;
    struct delivery_t {
      std::mutex lock;
      std::condition_variable ready;
      capture_frame_t frame {nullptr};
      bool retired = false;
    };
    std::shared_ptr<delivery_t> delivery = std::make_shared<delivery_t>();
    capture_frame_t consumed_frame {nullptr}, kept_frame {nullptr};

    static void on_frame_arrived(const std::shared_ptr<delivery_t> &state, winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const &sender);
    void assign_capture_session(winrt::Windows::Graphics::Capture::GraphicsCaptureSession session);

#ifdef SUNSHINE_TESTS
    friend struct wgc_capture_test_access;
#endif

  public:
    wgc_capture_t();
    ~wgc_capture_t();

    int init(display_base_t *display, const ::video::config_t &config);
    capture_e next_frame(std::chrono::milliseconds timeout, ID3D11Texture2D **out, detail::wgc_timestamp_t &out_time);
    capture_e release_frame();
    int set_cursor_visible(bool);

    /** Keep the frame from the last next_frame() instead of releasing it, replacing any kept one.
     *
     * For a frame forwarded without a copy while an external export owned the output. WGC
     * delivers a frame only when the screen changes, so the kept frame stays the current screen
     * until a newer one arrives, and it can still be copied once the export releases the output.
     * It holds one buffer of the frame pool meanwhile.
     */
    void keep_frame();
    /** The kept frame's texture and time; false when no frame is kept. */
    bool kept_frame_texture(ID3D11Texture2D **out, detail::wgc_timestamp_t &out_time);
    void drop_kept_frame();
  };

  /**
   * Display backend that uses Windows.Graphics.Capture with a hardware encoder.
   */
  class display_wgc_vram_t: public display_vram_t {
    wgc_capture_t dup;

  public:
    int init(const ::video::config_t &config, const std::string &display_name);

    capture_backend_e capture_backend() const noexcept override {
      return capture_backend_e::wgc;
    }

    capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) override;
    capture_e release_snapshot() override;
  };

  /** Return whether Windows.Graphics.Capture can create an item for this output. */
  bool test_wgc_capture(output_t &output);

  struct local_presenter_cursor_clip_t {
    RECT previous_clip {};
    RECT owned_clip {};
    bool clip_saved = false;
    bool previous_clip_unbounded = false;
    bool owns_clip = false;
    bool clip_yielded = false;
    bool clip_unavailable_logged = false;
    unsigned retry_failures = 0;
    std::chrono::steady_clock::time_point retry_after {};

    bool restore();
    ~local_presenter_cursor_clip_t();
  };

  /**
   * One in-place source change on a verified physical monitor. Request identity belongs to
   * this presenter, so an old producer cannot acknowledge another request for the same mode.
   */
  struct local_monitor_source_switch_t {
    enum class state_e {requested, adopted, presented, failed, cancelled};

    struct request_t {
      const int sbs_mode;
      const std::uint64_t display_epoch;
      const std::chrono::steady_clock::time_point expires;
      std::atomic<state_e> state {state_e::requested};

      request_t(int mode, std::uint64_t epoch, std::chrono::steady_clock::time_point expiration):
          sbs_mode(mode), display_epoch(epoch), expires(expiration) {}
    };

    std::atomic<std::shared_ptr<request_t>> request;
    std::atomic<int> presented_mode {::video::SBS_OFF};
    std::function<bool(int)> mode_is_requested;
  };

  // Local AR's session owner is the only caller. It always supplies live_target,
  // presented_frames, capture_failover and on_quiesced; the other callbacks and the cursor clip
  // and source switch are optional.
  struct local_presenter_config_t {
    std::string source_display_name;
    LUID target_adapter_id {};
    int target_refresh_millihz = 60000;
    bool hdr = false;
    int sbs_mode = ::video::SBS_OFF;
    config::video_t::sbs_t sbs_config {};
    // AR outputs consume the packed raster directly. A physical shutter monitor consumes one
    // native-size eye per scanout, driven independently from capture/conversion.
    bool frame_sequential = false;
    // Windows runs the target at a desktop refresh rate below its signal's own. The driver
    // then needs this program's pictures left to variable refresh; see nvprefs.
    bool target_desktop_refresh_rate = false;
    std::function<void(std::string)> on_failure;
    // The session owner checks its security/desktop policy before and after a quiet clock
    // recovery. An absent check cannot authorize recovery of a shutter presentation.
    std::function<bool()> shutter_recovery_allowed;
    config::video_t::local_monitor_t monitor_config {};
    std::shared_ptr<::video::capture_backend_failover_t> capture_failover;
    std::shared_ptr<local_monitor_source_switch_t> source_switch;

    struct target_t {
      std::mutex mutex;
      RECT rect {};
      std::string display_name;
      // DisplayConfig paths are stable across the \\.\DISPLAYn renumbering that accompanies
      // physical 2D/SBS and Advanced Color transitions. The topology controller seeds these
      // before the presenter opens either volatile GDI name.
      std::wstring source_device_path;
      std::wstring target_device_path;
    };

    std::shared_ptr<target_t> live_target;
    std::shared_ptr<std::atomic<std::uint64_t>> presented_frames;
    std::shared_ptr<local_presenter_cursor_clip_t> cursor_clip;
    // Called after an attempt stops capture and window input, before graphics destruction.
    // Its owner prevents another attempt before using this proof to restore topology.
    std::function<void()> on_quiesced;
  };

  enum class local_presenter_result_e {
    stopped,
    reinit,
    error,
  };

  /** Reconcile the session-owned cursor boundary while presenter resources are paused. */
  void refresh_local_presenter_pointer_isolation(
    const std::string &source_display_name,
    const std::shared_ptr<local_presenter_config_t::target_t> &live_target,
    const std::shared_ptr<local_presenter_cursor_clip_t> &cursor_clip,
    bool frame_sequential = false
  );

  /**
   * Capture a local display and present it to a borderless window on another display.
   * SBS mode uses the same matched-frame depth and warp implementation as the encoder path.
   */
  local_presenter_result_e run_local_presenter(const local_presenter_config_t &config, std::stop_token stop_token);

#ifdef SUNSHINE_TESTS
  struct local_shutter_frame_probe_t {
    bool available = false;
    bool consumer_progress_during_publication = false;
    bool retained_pair_not_republished = false;
    bool publication_bounded = false;
    bool current_pair_immutable = false;
    bool next_pair_published = false;
    bool eye_crop_exact = false;
  };
  local_shutter_frame_probe_t probe_local_shutter_frame_ring();

  struct local_shutter_handoff_probe_t {
    bool available = false;
    bool used_warp = false;
    bool unpublished_retained = false;
    bool unfenced_retained = false;
    bool denied_retained = false;
    bool adopted_exact_pair = false;
  };

  local_shutter_handoff_probe_t probe_local_shutter_pair_handoff();

  struct native_capture_release_report_t {
    bool valid = false;
    bool gate_entered = false;
    bool owner_consumed = false;
    bool retirement_pending_before_release = false;
    bool display_expired_before_release = false;
    bool completed_after_release = false;
    bool gate_timed_out = false;
    std::uint64_t own_token = 0;
    std::uint64_t foreign_token = 0;
    std::uint64_t claim_after_capture_release = 0;
    std::uint64_t final_claim = 0;
  };

  native_capture_release_report_t native_capture_release_for_test(bool foreign);

  /** Hold the concrete no-init native backend after its actual capture-display release. */
  class native_capture_retirement_test_t {
  public:
    native_capture_retirement_test_t(
      std::shared_ptr<display_base_t> display,
      ::video::detail::tracked_async_worker_pool_t &workers
    );
    ~native_capture_retirement_test_t();

    native_capture_retirement_test_t(const native_capture_retirement_test_t &) = delete;
    native_capture_retirement_test_t &operator=(const native_capture_retirement_test_t &) = delete;
    native_capture_retirement_test_t(native_capture_retirement_test_t &&) = delete;
    native_capture_retirement_test_t &operator=(native_capture_retirement_test_t &&) = delete;

    void retire();
    bool wait_after_capture_release(std::chrono::milliseconds timeout);
    void release_native_teardown();
    bool wait_retired(std::chrono::milliseconds timeout);
    bool gate_timed_out() const;

  private:
    struct impl_t;
    std::unique_ptr<impl_t> impl_;
  };
#endif
}  // namespace platf::dxgi
