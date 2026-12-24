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

  /**
   * Non-owning operands for one already-authorized Host-SBS draw.
   *
   * The caller retains every lifecycle decision: live V2 versus fail-flat, optional P010 MRT,
   * packed-presentation reuse, direct replay, and offline timing. The recorder only emits the
   * common D3D11 binding/draw/unbind sequence.
   */
  struct host_sbs_v2_draw_command_t {
    std::array<ID3D11RenderTargetView *, 2u> render_targets {};
    UINT render_target_count = 1u;
    ID3D11VertexShader *vertex_shader = nullptr;
    ID3D11PixelShader *pixel_shader = nullptr;
    D3D11_VIEWPORT viewport {};
    ID3D11SamplerState *sampler = nullptr;
    /** The ordinary inverse reads source colour, Base and scene state. */
    std::array<ID3D11ShaderResourceView *, 3u> shader_resources {};
    /** Exact HostSbsV2Geometry/HostSbsFlatGeometry constant buffer at b2. */
    ID3D11Buffer *geometry_constants = nullptr;
    /** Group compute constants, also bound at b3 for Focus text and diagnostics. */
    ID3D11Buffer *subtitle_constants = nullptr;
    /** Optional native matte, reference RGB and identity at t3..t5 for both Focus passes. */
    std::array<ID3D11ShaderResourceView *, 3u> focus_text {};
    /** Focus samples the matched RVM coefficients at t6 with their shape at b4. */
    ID3D11ShaderResourceView *focus_coefficients = nullptr;
    ID3D11Buffer *focus_constants = nullptr;
    ID3D11ShaderResourceView *focus_background = nullptr;
    /** Optional conditioned stereo grid at t15, borrowed until the draw. */
    ID3D11ShaderResourceView *eye_field = nullptr;
    /** Requested diagnostics only: observe actual bindings before Draw and cleanup. */
    void *bound_draw_observer_state = nullptr;
    void (*observe_bound_draw)(void *, ID3D11DeviceContext *) noexcept = nullptr;
  };

  /** Record one fullscreen-triangle draw and leave all RTVs, t0..t7 and b3 unbound.
   * The per-eye grid at t15 is also unbound. b2 remains the recorded geometry.
   */
  [[nodiscard]] bool record_host_sbs_v2_draw(
    ID3D11DeviceContext *context,
    const host_sbs_v2_draw_command_t &command
  ) noexcept;

}  // namespace platf::dxgi
