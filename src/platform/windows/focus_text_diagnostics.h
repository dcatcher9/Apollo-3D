/**
 * @file src/platform/windows/focus_text_diagnostics.h
 * @brief Optional Focus MRT and bounded subtitle diagnostics for one converter.
 */
#pragma once

#include "host_sbs_v2_renderer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <wrl/client.h>

namespace platf::dxgi {
  class focus_text_diagnostics_t {
    template<class T>
    using ptr = Microsoft::WRL::ComPtr<T>;
    ptr<ID3D11ComputeShader> shader;
    ptr<ID3D11RenderTargetView> target;
    ptr<ID3D11ShaderResourceView> routes, stats;
    ptr<ID3D11Texture2D> counters, readback;
    ptr<ID3D11UnorderedAccessView> output;
    ptr<ID3D11Query> ready;
    UINT width = 0, height = 0;
    bool pending = false;

  public:
    struct sample_t {
      std::uint64_t frame, model;
      const char *context;
      // Native marked/validated, left and right (identity reject, colour reject, kept), enabled/authorized.
      std::array<UINT, 10> counts;
    };

  private:
    sample_t sample {};

  public:
    bool initialize(ID3D11Device *device, ID3DBlob *code) {
      if (!code || FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                      nullptr, shader.ReleaseAndGetAddressOf()))) return false;
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = 10;
      desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_R32_UINT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &counters)) ||
          FAILED(device->CreateShaderResourceView(counters.Get(), nullptr, &stats)) ||
          FAILED(device->CreateUnorderedAccessView(counters.Get(), nullptr, &output))) return false;
      desc.BindFlags = 0;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      const D3D11_QUERY_DESC query {D3D11_QUERY_EVENT, 0};
      return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)) &&
             SUCCEEDED(device->CreateQuery(&query, &ready));
    }

    bool attach(ID3D11Device *device, host_sbs_v2_draw_command_t &draw) {
      if (!ready || !draw.focus_coefficients || draw.render_target_count != 1u) return false;
      const auto w = static_cast<UINT>(draw.viewport.Width);
      const auto h = static_cast<UINT>(draw.viewport.Height);
      if (!w || !h || w % 2u) return false;
      if (w != width || h != height) {
        D3D11_TEXTURE2D_DESC desc {};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8_UINT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ptr<ID3D11Texture2D> image;
        ptr<ID3D11RenderTargetView> rtv;
        ptr<ID3D11ShaderResourceView> srv;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &image)) ||
            FAILED(device->CreateRenderTargetView(image.Get(), nullptr, &rtv)) ||
            FAILED(device->CreateShaderResourceView(image.Get(), nullptr, &srv))) return false;
        target = std::move(rtv);
        routes = std::move(srv);
        width = w;
        height = h;
      }
      draw.render_targets[1] = target.Get();
      draw.render_target_count = 2u;
      return true;
    }

    // Run after the recorder unbinds the MRT, before the next conversion reuses any operands.
    void finish(ID3D11DeviceContext *ctx, const host_sbs_v2_draw_command_t &draw,
                std::uint64_t frame, std::uint64_t model, const char *context, bool log_sample) {
      UINT w = width, h = height;
      if (draw.focus_text[0]) {
        ptr<ID3D11Resource> resource;
        ptr<ID3D11Texture2D> matte;
        draw.focus_text[0]->GetResource(&resource);
        if (resource && SUCCEEDED(resource.As(&matte))) {
          D3D11_TEXTURE2D_DESC desc;
          matte->GetDesc(&desc);
          w = std::max(w, desc.Width);
          h = std::max(h, desc.Height);
        }
      }
      const UINT zero[4] {};
      ctx->ClearUnorderedAccessViewUint(output.Get(), zero);
      ctx->CSSetShader(shader.Get(), nullptr, 0);
      ctx->CSSetShaderResources(0, 3, draw.shader_resources.data());
      ctx->CSSetShaderResources(3, 3, draw.focus_text.data());
      ctx->CSSetShaderResources(6, 1, routes.GetAddressOf());
      ID3D11Buffer *constants[] {draw.geometry_constants, draw.focus_text[0] ? draw.subtitle_constants : nullptr};
      ctx->CSSetConstantBuffers(2, 2, constants);
      ctx->CSSetUnorderedAccessViews(0, 1, output.GetAddressOf(), nullptr);
      ctx->Dispatch((w + 15u) / 16u, (h + 15u) / 16u, 1);
      ID3D11UnorderedAccessView *no_target = nullptr;
      ID3D11ShaderResourceView *no_views[7] {};
      ID3D11Buffer *no_constants[2] {};
      ctx->CSSetUnorderedAccessViews(0, 1, &no_target, nullptr);
      ctx->CSSetShaderResources(0, 7, no_views);
      ctx->CSSetConstantBuffers(2, 2, no_constants);
      ctx->CSSetShader(nullptr, nullptr, 0);
      if (log_sample && !pending) {
        ctx->CopyResource(readback.Get(), counters.Get());
        ctx->End(ready.Get());
        sample = {frame, model, context, {}};
        pending = true;
      }
    }

    bool poll(ID3D11DeviceContext *ctx, sample_t &result) {
      if (!pending) return false;
      const auto status = ctx->GetData(ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (status == S_FALSE) return false;
      pending = false;
      D3D11_MAPPED_SUBRESOURCE map {};
      if (status != S_OK || FAILED(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map))) return false;
      std::memcpy(sample.counts.data(), map.pData, sizeof(sample.counts));
      ctx->Unmap(readback.Get(), 0);
      result = sample;
      return true;
    }

    ID3D11ShaderResourceView *route_view() const { return routes.Get(); }
    ID3D11ShaderResourceView *stats_view() const { return stats.Get(); }
  };
}  // namespace platf::dxgi
