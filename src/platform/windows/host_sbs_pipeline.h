/**
 * @file src/platform/windows/host_sbs_pipeline.h
 * @brief The production Host SBS V2 pass shared by live Host 3D and the offline native pass.
 *
 * Live Host 3D, text games and Convert Video prepare a picture's texts here and use the same
 * ordinary V2 draw.
 */
#pragma once

// standard includes
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

// platform includes
#include <d3d11.h>
#include <wrl/client.h>

// local includes
#include "host_sbs_v2_renderer.h"
#include "video_dom_client.h"
#include "src/host_sbs/shader_cache.h"
#include "src/host_sbs/subtitle_render.h"
#include "src/host_sbs/text_groups.h"
#include "src/host_sbs/v2_geometry.h"
#include "src/video_depth_estimator.h"

namespace platf::dxgi::host_sbs_pipeline {

  // ---- Setup ----

  /** The installed `parallax_v2_live_renderer` closure: fullscreen vertex, V2 pixel and edge prepass. */
  struct renderer_bytecode_t {
    /** Closure of the installed sources; compared with the pinned production identity. */
    std::string observed_closure;
    /** True only when the sources are readable and their closure is the pinned one. */
    bool authenticated = false;
    /** Empty unless authenticated; individual programs may still fail compilation. */
    models::host_sbs_shader_cache::bytecode_t vertex, pixel, soft_edges;
  };

  /** Authenticate the production renderer sources under `shader_root` and resolve its bytecode. */
  [[nodiscard]] renderer_bytecode_t load_renderer(const std::filesystem::path &shader_root);

  /** The s0 sampler every Host SBS pass binds: trilinear, clamped in U and V. */
  [[nodiscard]] D3D11_SAMPLER_DESC sampler_desc() noexcept;

  /** Text mask and group programs, built before the estimator's first input. */
  struct subtitle_programs_t {
    models::host_sbs_text_groups::pass_t groups;
    std::string error;
    bool ready = false;
  };

  /** Prepare the GPU group shaders before admitting estimator inputs. */
  [[nodiscard]] subtitle_programs_t prepare_subtitle_programs(
    models::video_depth_estimator &estimator,
    ID3D11Device *device,
    const models::text_protection_configuration_t &configuration
  );

  // ---- Per-frame values ----

  /**
   * b2 for one draw: full-source geometry, plus the exact video ROI and its tensor content when
   * the completed region is a valid video ROI. The visible media bounds are independent of the
   * analysis crop, including on full-source browser draws. Empty on inconsistent geometry.
   */
  [[nodiscard]] std::optional<models::host_sbs_v2_geometry_t> geometry_constants(
    float content_scale_x,
    float content_scale_y,
    const models::depth_input_region_t *input_region = nullptr,
    const models::depth_tensor_content_rect_t *field_content = nullptr,
    video_dom::normalized_rect_t video_picture = {}
  ) noexcept;

  /** b3 for one draw over the completed region's source rectangle. */
  [[nodiscard]] models::host_sbs_subtitle_render_constants_t subtitle_constants(
    bool enabled,
    models::input_color_space color_space,
    const models::depth_input_region_t &region
  ) noexcept;

  /** The completed subtitle operands one observation publishes for the draw. */
  struct subtitle_inputs_t {
    std::uint64_t clock_us = 0u;  ///< when the observed picture was taken; texts move by this clock
    ID3D11ShaderResourceView *text_matte = nullptr;  ///< t3 during compute
    ID3D11ShaderResourceView *display_band = nullptr;  ///< t4: the text band of the completed observation
    ID3D11ShaderResourceView *text_identity = nullptr;  ///< t5: text identity words
    models::depth_tensor_shape_t field {};
    models::depth_tensor_content_rect_t content {};

    /** All of them are required to prepare the letters. */
    [[nodiscard]] bool complete() const noexcept {
      return clock_us && text_matte && display_band && text_identity;
    }
  };

  [[nodiscard]] subtitle_inputs_t subtitle_inputs(const models::depth_observation_views_t &completed) noexcept;

  /** The colour and geometry one draw samples. */
  struct frame_t {
    ID3D11ShaderResourceView *source = nullptr;  ///< t0: the colour actually drawn
    ID3D11ShaderResourceView *base = nullptr;  ///< t1: Base with its two attached fields
    ID3D11ShaderResourceView *state = nullptr;  ///< t2: the depth field's state
  };

  /** Where and with which programs one draw renders. */
  struct output_t {
    ID3D11RenderTargetView *target = nullptr;
    ID3D11VertexShader *vertex_shader = nullptr;
    ID3D11PixelShader *pixel_shader = nullptr;
    D3D11_VIEWPORT viewport {};
    ID3D11SamplerState *sampler = nullptr;
  };

  /** One converter's or one offline run's owner of the production pass. */
  class pass_t {
  public:
    pass_t() = default;
    pass_t(const pass_t &) = delete;
    pass_t &operator=(const pass_t &) = delete;

    // ---- Setup ----

    /** Prepare the scene edge pass once per device. On failure the V2 draw still works. */
    [[nodiscard]] bool initialize_soft_edges(ID3D11Device *device, const models::host_sbs_shader_cache::bytecode_t &code);
    void reset_soft_edges() noexcept {
      edges_ = {};
    }

    /** Adopt the programs a build prepared, before the estimator's first input. */
    void adopt(subtitle_programs_t programs);

    void disable_subtitles() noexcept {
      subtitles_ready_ = false;
    }

    void reset_text_groups() noexcept {
      groups_ = {};
      subtitles_ready_ = false;
    }

    /** The adopted subtitle programs authenticated and configured the estimator. */
    [[nodiscard]] bool subtitles_ready() const noexcept {
      return subtitles_ready_;
    }

    // ---- Per-frame constants ----

    /** Create b2 on first use and update it only when the value changes. */
    [[nodiscard]] HRESULT upload_geometry(
      ID3D11Device *device,
      ID3D11DeviceContext *context,
      const models::host_sbs_v2_geometry_t &geometry
    );

    /** Create b3 on first use and update it only when the value changes. */
    [[nodiscard]] HRESULT upload_subtitle_constants(
      ID3D11Device *device,
      ID3D11DeviceContext *context,
      const models::host_sbs_subtitle_render_constants_t &constants
    );

    [[nodiscard]] ID3D11Buffer *geometry_buffer() const noexcept {
      return geometry_buffer_.Get();
    }

    [[nodiscard]] ID3D11Buffer *subtitle_buffer() const noexcept {
      return subtitle_buffer_.Get();
    }

    // ---- Per-frame dispatch ----

    /** Attach evidence for this draw only. S_FALSE skips unsupported routes or a retry delay.
     * A failure discards the temporary surfaces but keeps the device's shader.
     * The view remains valid for the draw and its diagnostics until the next picture. */
    [[nodiscard]] HRESULT prepare_soft_edges(
      ID3D11Device *device, ID3D11DeviceContext *context, host_sbs_v2_draw_command_t &draw,
      const models::depth_input_region_t &region, ID3D11Buffer *display_transform = nullptr,
      ID3D11Buffer **observed_display = nullptr,
      std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()
    );

    /** Cut this picture's texts out and place them, so that `draw` lays them over the scene.
     * Network masks and given masks take the same way; the scene's fields are only read.
     * Returns the groups for a dump, empty when the draw gets no letters. */
    [[nodiscard]] models::host_sbs_text_groups::view_t prepare_letters(
      ID3D11DeviceContext *context, host_sbs_v2_draw_command_t &draw,
      const models::host_sbs_subtitle_render_constants_t &constants, const subtitle_inputs_t &inputs
    );

    models::host_sbs_text_groups::pass_t &groups() noexcept { return groups_; }

    /** t0..t2 and b2 for the ordinary draw, plus b3 for its texts. */
    [[nodiscard]] host_sbs_v2_draw_command_t command(
      const output_t &output,
      const frame_t &frame,
      const subtitle_inputs_t *subtitles
    ) const noexcept;

  private:
    struct edge_pass_t {
      Microsoft::WRL::ComPtr<ID3D11PixelShader> shader;
      Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
      UINT width = 0u, height = 0u;
      std::chrono::steady_clock::time_point retry_after {};
    } edges_;
    models::host_sbs_text_groups::pass_t groups_;
    bool subtitles_ready_ = false;
    Microsoft::WRL::ComPtr<ID3D11Buffer> geometry_buffer_, subtitle_buffer_;
    std::optional<models::host_sbs_v2_geometry_t> geometry_value_;
    std::optional<models::host_sbs_subtitle_render_constants_t> subtitle_value_;
  };

}  // namespace platf::dxgi::host_sbs_pipeline
