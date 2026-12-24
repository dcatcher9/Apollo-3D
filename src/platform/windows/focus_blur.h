/**
 * @file src/platform/windows/focus_blur.h
 * @brief One source-space, person-weighted blur for both eye draws.
 */
#pragma once

#include "host_sbs_v2_renderer.h"
#include <wrl/client.h>

namespace platf::dxgi {
  class focus_blur_t {
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> target;
    UINT width = 0, height = 0;

    bool resize(ID3D11Device *device, UINT w, UINT h) {
      if (width == w && height == h && view && target) return true;
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = w;
      desc.Height = h;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &image)) ||
          FAILED(device->CreateShaderResourceView(image.Get(), nullptr, view.ReleaseAndGetAddressOf())) ||
          FAILED(device->CreateUnorderedAccessView(image.Get(), nullptr, target.ReleaseAndGetAddressOf()))) {
        view.Reset();
        target.Reset();
        return false;
      }
      width = w;
      height = h;
      return true;
    }

  public:
    bool initialize(ID3D11Device *device, ID3DBlob *code) {
      return code && SUCCEEDED(device->CreateComputeShader(
        code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.ReleaseAndGetAddressOf()));
    }

    bool prepare(ID3D11Device *device, ID3D11DeviceContext *ctx, host_sbs_v2_draw_command_t &draw,
                 UINT w, UINT h) {
      if (!shader || !draw.focus_constants || !draw.focus_coefficients ||
          !draw.geometry_constants || !draw.shader_resources[0] || !draw.sampler ||
          !w || !h || !resize(device, w, h)) return false;

      ctx->CSSetShader(shader.Get(), nullptr, 0);
      ctx->CSSetShaderResources(0, 3, draw.shader_resources.data());
      ctx->CSSetShaderResources(3, 3, draw.focus_text.data());
      ctx->CSSetShaderResources(6, 1, &draw.focus_coefficients);
      ID3D11Buffer *constants[] {draw.geometry_constants, draw.focus_text[0] ? draw.subtitle_constants : nullptr,
                                 draw.focus_constants};
      ctx->CSSetConstantBuffers(2, 3, constants);
      ctx->CSSetSamplers(0, 1, &draw.sampler);
      ctx->CSSetUnorderedAccessViews(0, 1, target.GetAddressOf(), nullptr);
      ctx->Dispatch((w + 15) / 16, (h + 15) / 16, 1);

      ID3D11UnorderedAccessView *no_target = nullptr;
      ID3D11ShaderResourceView *no_views[7] {};
      ID3D11SamplerState *no_sampler = nullptr;
      ID3D11Buffer *no_buffers[3] {};
      ctx->CSSetUnorderedAccessViews(0, 1, &no_target, nullptr);
      ctx->CSSetShaderResources(0, 7, no_views);
      ctx->CSSetConstantBuffers(2, 3, no_buffers);
      ctx->CSSetSamplers(0, 1, &no_sampler);
      ctx->CSSetShader(nullptr, nullptr, 0);
      draw.focus_background = view.Get();
      return true;
    }
  };
}  // namespace platf::dxgi
