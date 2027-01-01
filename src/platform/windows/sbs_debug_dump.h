/**
 * @file src/platform/windows/sbs_debug_dump.h
 * @brief Debug-only: atomically publish one authenticated production-V2 Host-SBS frame.
 */
#pragma once

// platform includes
#include <d3d11.h>
#include <wrl/client.h>

// standard includes
#include <atomic>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// local includes
#include "src/config.h"
#include "src/stereo_depth.h"
#include "src/video_depth_estimator.h"
#include "sbs_debug_dump_border.h"

namespace models {
  enum class input_color_space : std::uint32_t;
  struct parallax_v2_shader_provenance_t;
  struct host_sbs_gpu_trace_provenance_t;
  struct raw_model_provenance_t;
  struct composite_depth_runtime_provenance_t;
}

namespace platf::sbs_debug {

  struct frame;

  /** Optional requested-dump observation of one successful draw, not UI authority. */
  struct actual_draw_evidence {
    bool requested = false, captured = false;
    std::uint64_t conversion_frame = 0, model_frame = 0, observation_us = 0;
    std::uint64_t context_address = 0, pixel_shader_address = 0;
    std::array<std::uint64_t, 4> colour_key {};
    /// The source view and its resource, the Base view and the context.
    std::array<std::uint64_t, 4> actual_role_pointers {};
    std::array<std::uint32_t, 4> analysis_source_rect {};
    std::string program = "not-observed", pixel_shader_closure;
    std::string unavailable_reason = "no successful attributable draw";
    /// The completed mask of the picture's own text pixels, when the draw used it.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> matte;
    Microsoft::WRL::ComPtr<ID3D11Buffer> geometry_constants, subtitle_constants;
    /// Final t12 and the white of the verified b1 during its prepass.
    bool edge_bound = false;
    std::uint32_t edge_width = 0u, edge_height = 0u, edge_mip_levels = 0u;
    float edge_white_nits = 0.0f;
    /// What the letters were drawn from, as bound at t8 to t11: LetterMap, LetterInk,
    /// LetterBehind and LetterShift. All four or none: a picture without text binds none.
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 4> letters;
    bool focus_requested = false;
    std::string focus_text_context;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> focus_routes, focus_stats;
    bool game_layers = false;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> game_original, game_ink, game_background_kind;

    void release_resources() noexcept {
      matte.Reset();
      for (auto &view : letters) {
        view.Reset();
      }
      focus_routes.Reset();
      focus_stats.Reset();
      game_original.Reset();
      game_ink.Reset();
      game_background_kind.Reset();
      geometry_constants.Reset();
      subtitle_constants.Reset();
    }
  };

  namespace detail {
    class publication_state;
    struct diagnostic_roi_crop;
    struct pending_gpu_capture;

    /** Maximum staging payload copied by one render-thread polling turn. */
    inline constexpr std::size_t cpu_collection_byte_budget = 64u * 1024u * 1024u;

    /**
     * Return one aligned copy chunk. An otherwise empty turn may overshoot by one alignment unit
     * so a texture row wider than the nominal budget cannot stall forever.
     */
    std::size_t bounded_collection_chunk_bytes(
      std::size_t remaining_bytes,
      std::size_t alignment,
      std::size_t available_budget,
      bool poll_is_empty
    ) noexcept;

    /** Authenticate the fused single-high dump tensor geometry. */
    bool capture_tensor_grid_is_authenticated(const frame &completed) noexcept;

    /** Serialize the exact GPU-trace wire contract used by Dump 3D diagnostics. */
    std::string gpu_trace_contract_json(
      const models::host_sbs_gpu_trace_provenance_t &provenance
    );

    /** Decode one already-authenticated GPU trace with the current diagnostic semantics. */
    std::string gpu_trace_decoded_json(
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    );
  }

  /**
   * @brief One completed Host 3D picture, what its depth was made from, and what its draw used.
   *
   * Everything belongs to one observation, matched_frame_id. Base is the scene's shift for one
   * eye. The two fields the draw looks the picture up with travel with the Base view, and the
   * dumper takes them from there (host_sbs_eye_field::companions). No field changes under a
   * text: the mask only says which pixels are letters, and the pieces the draw laid over the
   * scene are in actual_draw. Inside a video the fields are relative to the analysed rectangle
   * of depth_input_region; the map and the mask picture always cover the whole output.
   */
  struct frame {
    ID3D11ShaderResourceView *source = nullptr;
    /** The colour picture the depth network was given: the whole source or the video in it. */
    ID3D11ShaderResourceView *depth_input_source = nullptr;
    ID3D11ShaderResourceView *model_input = nullptr;
    ID3D11ShaderResourceView *raw_depth = nullptr;
    /** Optional: how usable the network's answers were (DepthHealthState). No geometry reads it. */
    ID3D11ShaderResourceView *adaptive_state = nullptr;
    /** The scene's shift for one eye (Base), with the eyes' field and the rows as companions. */
    ID3D11ShaderResourceView *base_parallax = nullptr;
    /** The Base view the draw had bound. A package is written only when it is base_parallax. */
    ID3D11ShaderResourceView *drawn_base = nullptr;
    /** The record the fields were made with: one DepthFieldState. */
    ID3D11ShaderResourceView *v2_state = nullptr;
    /** Where each output pixel looks into the source: R32G32_FLOAT, both 0 to 1 inside it. */
    ID3D11ShaderResourceView *warp_map = nullptr;
    /** Red where an output pixel looks beside the source, green where letters cover the scene. */
    ID3D11ShaderResourceView *warp_mask = nullptr;
    ID3D11ShaderResourceView *sbs = nullptr;
    /** The identity of the observation the text mask is of: 32 words. */
    ID3D11ShaderResourceView *text_identity = nullptr;
    /** The band the mask was made from, at native size, as display colour. */
    ID3D11ShaderResourceView *text_band = nullptr;
    /**
     * A mask the host was given (a text game's own text) covers these rows of the analysed
     * picture: the first row and how many. Zero rows: the mask network's whole picture.
     */
    std::uint32_t text_rows_top = 0u, text_rows_given = 0u;
    /** The mask network's picture of the frame, the trained shape it was read at; zero for a given mask. */
    std::uint32_t text_mask_width = 0u, text_mask_height = 0u;
    ID3D11ShaderResourceView *gpu_trace_ring = nullptr;
    std::shared_ptr<const models::raw_model_provenance_t> raw_model_provenance;
    std::shared_ptr<const models::composite_depth_runtime_provenance_t>
      composite_depth_runtime_provenance;
    std::shared_ptr<const models::parallax_v2_shader_provenance_t>
      parallax_v2_shader_provenance;
    std::shared_ptr<const models::host_sbs_gpu_trace_provenance_t>
      gpu_trace_provenance;
    int model_width = 0;
    int model_height = 0;
    int raw_width = 0;
    int raw_height = 0;
    int field_width = 0;
    int field_height = 0;
    models::depth_tensor_content_rect_t field_content {};
    std::uint64_t matched_frame_id = 0;
    /**
     * Time of the picture shown. The state has the time of the picture its depth was made from,
     * which is earlier when that depth was kept.
     */
    std::uint64_t matched_observation_timestamp_us = 0;
    /** Exact authenticated analysis domain bound to every model/depth/parallax artifact. */
    models::depth_input_region_t depth_input_region {};
    /** Matched rendering aperture in normalized desktop coordinates. Zero disables it. */
    std::array<float, 4> video_picture_uv {};
    /** ROI planner result, present exactly when depth_input_region.is_video_region() is true. */
    std::optional<models::depth_video_region_plan_t> depth_video_plan;
    /** True when this completion was the first frame after its analysis domain was rearmed. */
    bool input_domain_reset = false;
    /** True when the GPU decided whether this completion's depth was inferred or kept. */
    bool gpu_undecided_completion = false;
    /** True when this completion did no subtitle work and did not publish a text identity. */
    bool subtitle_work_suppressed = false;
    /** Exact b3 draw permission, independent of retained subtitle observation authority. */
    bool subtitle_render_enabled = false;
    /** Optional matched-window provenance stamped onto matched_frame_id. */
    std::optional<window_region_snapshot> window_region;
    std::string window_region_observer_status = "not-observed";
    std::string window_region_mapping_status = "not-mapped";
    bool cuda_graph_active = false;
    bool parallax_v2_producer_active = false;
    bool parallax_v2_render_selected = false;
    std::string parallax_v2_live_renderer_source_closure_sha256;
    /** The setting the fields were laid out with. */
    stereo_depth::setting_t depth_setting {};
    models::input_color_space color_space {};
    std::string depth_model;
    actual_draw_evidence actual_draw;
  };

  /**
   * @brief Owns the dump destination and performs one-frame package dumps when a trigger fires.
   *
   * Triggers: the encoder/session request latch installed with set_button_request(), or, in
   * diagnostic mode with APOLLO_SBS_DUMP set, a "dump.trigger" file in that directory.
   * Button-triggered output falls back to an "sbs_dump" folder next to the sunshine log.
   */
  class dumper {
  public:
    dumper();  ///< Resolves the output directory (APOLLO_SBS_DUMP, else <log dir>/sbs_dump).
    ~dumper();

    dumper(const dumper &) = delete;
    dumper &operator=(const dumper &) = delete;

    /**
     * @brief Attach the request latch owned by this encoder/session.
     *
     * A null latch disables remote-button requests without falling back to process-global state.
     * The shared ownership prevents a late render callback from observing a destroyed session.
     */
    void set_button_request(std::shared_ptr<std::atomic<bool>> request);

    /**
     * @brief True when the button or diagnostic file trigger needs the next completed frame.
     *
     * The encoder calls this before depth inference so the estimator can preserve the completed
     * raw tensor before immediately reusing its CUDA/D3D buffer for the next frame.
     */
    bool snapshot_requested();

    /**
     * @brief Keep retained-source conversion alive for a newly latched button request or until a
     *        submitted event-query batch is collected.
     *
     * Publication remains single-flight: a later click waits without reconverting while the CPU
     * worker owns the preceding package, then wakes the retained source when that worker is idle.
     */
    bool needs_conversion_poll() const noexcept;

    /**
     * @brief Poll a previously submitted staging batch without flushing the D3D11 queue.
     *
     * The owning render thread calls this once per Host-SBS conversion. A ready batch is mapped
     * into bounded CPU-owned chunks over later conversions before the publication worker is
     * queued. Every successful map is unmapped before this call returns.
     */
    void poll_pending_readback(ID3D11DeviceContext *ctx) noexcept;

    /**
     * @brief Arm dump-only geometry for the requested matched frame.
     *
     * This step does no GPU readback or synchronization: whether the state is valid is read from
     * the same staged bytes that go into the package.
     */
    bool prepare_requested_v2_frame(std::uint64_t matched_frame_id) noexcept;

    /**
     * @brief Copy one authenticated completed ROI into dumper-owned diagnostic storage.
     *
     * The caller retains completion/authentication ownership and invokes this only after matching
     * the completed estimator result to its retained source slot. The returned SRV remains valid
     * until release_diagnostic_roi_crop(), rejection, cancellation, or the next snapshot request.
     */
    ID3D11ShaderResourceView *prepare_diagnostic_roi_crop(
      ID3D11Device *device,
      ID3D11DeviceContext *ctx,
      ID3D11Texture2D *source,
      const models::depth_input_region_t &region
    ) noexcept;

    /** Release the dump-only ROI source after its staging copy has been queued. */
    void release_diagnostic_roi_crop() noexcept;

    /** Cancel a request that can never complete, such as after permanent estimator failure. */
    void cancel_pending_request() noexcept;

    /** Consume one impossible request without disabling future file-trigger polling. */
    void reject_pending_request() noexcept;

    /**
     * @brief Submit an immutable same-frame staging batch for background publication.
     *
     * An incomplete matched set or invalid completion defers the trigger. Writer failures retain
     * it with bounded retry cadence; no partial folder is exposed as a completed dump. GPU copies
     * and nonblocking query polling remain on the owning render thread so the resources form one
     * stable frame. PNG generation, hashing, JSON serialization, and filesystem I/O run on the
     * process-lifetime publication worker. Cheap no-op otherwise. Call once per Host-SBS convert().
     */
    bool maybe_dump(
      ID3D11Device *device,
      ID3D11DeviceContext *ctx,
      const frame &completed,
      const config::video_t::sbs_t &cfg
    );

  private:
    std::filesystem::path dir_;
    std::shared_ptr<detail::publication_state> async_;
    std::unique_ptr<detail::pending_gpu_capture> pending_gpu_capture_;
    std::unique_ptr<detail::diagnostic_roi_crop> diagnostic_roi_crop_;
    std::shared_ptr<std::atomic<bool>> button_request_;
    bool file_trigger_enabled_ = false;
    mutable bool file_trigger_pending_ = false;
    mutable std::chrono::steady_clock::time_point next_file_trigger_poll_ {};
    std::chrono::steady_clock::time_point retry_not_before_ {};
    bool snapshot_armed_for_dump_ = false;
    std::uint64_t prepared_frame_id_ = 0;
  };

}  // namespace platf::sbs_debug
