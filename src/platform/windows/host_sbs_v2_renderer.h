/**
 * @file src/platform/windows/host_sbs_v2_renderer.h
 * @brief Stateless D3D11 command recorder for one Host-SBS V2 fullscreen draw.
 */
#pragma once

// standard includes
#include <array>

// platform includes
#include <d3d11.h>

namespace platf::dxgi {

  inline constexpr UINT host_sbs_soft_edge_slot = 12u;

  /**
   * Non-owning operands for one already-authorized Host-SBS draw.
   *
   * The caller retains every lifecycle decision: live V2 versus fail-flat, optional P010 MRT,
   * packed-presentation reuse, and offline timing. The recorder only emits the
   * common D3D11 binding/draw/unbind sequence.
   */
  struct host_sbs_v2_draw_command_t {
    std::array<ID3D11RenderTargetView *, 2u> render_targets {};
    UINT render_target_count = 1u;
    ID3D11VertexShader *vertex_shader = nullptr;
    ID3D11PixelShader *pixel_shader = nullptr;
    D3D11_VIEWPORT viewport {};
    ID3D11SamplerState *sampler = nullptr;
    /** Source colour, Base and scene state. The recorder binds the two fields attached to Base
     * (models::host_sbs_eye_field) as well: without them the picture is drawn flat. */
    std::array<ID3D11ShaderResourceView *, 3u> shader_resources {};
    /** Exact HostSbsV2Geometry/HostSbsFlatGeometry constant buffer at b2. */
    ID3D11Buffer *geometry_constants = nullptr;
    /** The analysed text's place and permission at b3, null without one. */
    ID3D11Buffer *subtitle_constants = nullptr;
    /** The texts laid over the scene at t8..t11: map, ink, picture behind, shifts. Borrowed until the draw. */
    std::array<ID3D11ShaderResourceView *, 4u> letters {};
    /** The current full picture's soft-edge evidence at t12, null for the ordinary single lookup. */
    ID3D11ShaderResourceView *soft_edges = nullptr;
    /** Optional native matte, reference RGB and identity at t3..t5 for both Focus passes. */
    std::array<ID3D11ShaderResourceView *, 3u> focus_text {};
    /** Focus samples the matched RVM coefficients at t6 with their shape at b4. */
    ID3D11ShaderResourceView *focus_coefficients = nullptr;
    ID3D11Buffer *focus_constants = nullptr;
    ID3D11ShaderResourceView *focus_background = nullptr;
    /** Requested diagnostics only: observe actual bindings before Draw and cleanup. */
    void *bound_draw_observer_state = nullptr;
    void (*observe_bound_draw)(void *, ID3D11DeviceContext *) noexcept = nullptr;
  };

  /** Record one fullscreen-triangle draw and leave all RTVs, every view it bound and b3 unbound.
   * b2 remains the recorded geometry.
   */
  [[nodiscard]] bool record_host_sbs_v2_draw(
    ID3D11DeviceContext *context,
    const host_sbs_v2_draw_command_t &command
  ) noexcept;

}  // namespace platf::dxgi
