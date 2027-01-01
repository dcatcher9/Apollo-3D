/**
 * @file src/platform/windows/host_sbs_v2_renderer.cpp
 * @brief Stateless D3D11 command recorder for one Host-SBS V2 fullscreen draw.
 */
#include "host_sbs_v2_renderer.h"

#include "src/host_sbs/eye_field.h"

namespace platf::dxgi {

  bool record_host_sbs_v2_draw(
    ID3D11DeviceContext *context,
    const host_sbs_v2_draw_command_t &command
  ) noexcept {
    if (!context) {
      return false;
    }
    if (command.render_target_count == 0u || command.render_target_count > command.render_targets.size()) {
      return false;
    }
    if (!command.vertex_shader || !command.pixel_shader || !command.sampler) {
      return false;
    }
    if (command.focus_coefficients && (!command.focus_background || !command.focus_constants)) {
      return false;
    }
    if (!command.shader_resources[0] || !command.geometry_constants) {
      return false;
    }
    for (UINT index = 0u; index < command.render_target_count; ++index) {
      if (!command.render_targets[index]) {
        return false;
      }
    }

    context->OMSetRenderTargets(
      command.render_target_count,
      command.render_targets.data(),
      nullptr
    );
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(command.vertex_shader, nullptr, 0u);
    context->PSSetShader(command.pixel_shader, nullptr, 0u);
    if (command.focus_coefficients) {
      ID3D11ShaderResourceView *focus[] {command.focus_coefficients, command.focus_background};
      context->PSSetShaderResources(3u, 3u, command.focus_text.data());
      context->PSSetShaderResources(6u, 2u, focus);
      context->PSSetConstantBuffers(4u, 1u, &command.focus_constants);
    }
    context->RSSetViewports(1u, &command.viewport);
    auto *sampler = command.sampler;
    context->PSSetSamplers(0u, 1u, &sampler);
    constexpr UINT resource_count = UINT(std::tuple_size_v<decltype(command.shader_resources)>);
    context->PSSetShaderResources(0u, resource_count, command.shader_resources.data());
    namespace eye = models::host_sbs_eye_field;
    const auto field = eye::companions(command.shader_resources[1]);
    static_assert(eye::eyes_pixel_slot == eye::rows_pixel_slot + 1u);
    ID3D11ShaderResourceView *fields[] {field.rows.Get(), field.eyes.Get()};
    context->PSSetShaderResources(eye::rows_pixel_slot, 2u, fields);
    // Letters that are not bound read as zero, which means: no text here.
    constexpr UINT letter_slot = 8u;
    constexpr UINT letter_count = UINT(std::tuple_size_v<decltype(command.letters)>);
    context->PSSetShaderResources(letter_slot, letter_count, command.letters.data());
    static_assert(host_sbs_soft_edge_slot == letter_slot + letter_count);
    context->PSSetShaderResources(host_sbs_soft_edge_slot, 1u, &command.soft_edges);
    ID3D11Buffer *constants[] {command.geometry_constants, command.subtitle_constants};
    context->PSSetConstantBuffers(2u, 2u, constants);
    if (command.observe_bound_draw) {
      command.observe_bound_draw(command.bound_draw_observer_state, context);
    }
    context->Draw(3u, 0u);

    context->OMSetRenderTargets(0u, nullptr, nullptr);
    constexpr std::array<ID3D11ShaderResourceView *, letter_count> null_resources {};
    static_assert(null_resources.size() >= resource_count);
    constexpr std::array<ID3D11Buffer *, 1u> null_constants {};
    if (command.focus_coefficients) {
      context->PSSetShaderResources(3u, 3u, null_resources.data());
      context->PSSetShaderResources(6u, 2u, null_resources.data());
      context->PSSetConstantBuffers(4u, 1u, null_constants.data());
    }
    context->PSSetShaderResources(0u, resource_count, null_resources.data());
    context->PSSetShaderResources(eye::rows_pixel_slot, 2u, null_resources.data());
    context->PSSetShaderResources(letter_slot, letter_count, null_resources.data());
    context->PSSetShaderResources(host_sbs_soft_edge_slot, 1u, null_resources.data());
    context->PSSetConstantBuffers(3u, 1u, null_constants.data());
    return true;
  }

}  // namespace platf::dxgi
