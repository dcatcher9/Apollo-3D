// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "src/video_depth_estimator.h"

#include <algorithm>
#include <d3d11.h>
#include <wrl/client.h>

namespace platf::dxgi::game_text_layers {
  using Microsoft::WRL::ComPtr;

  // DDup can prove the scene unchanged even when the cursor makes a new colour
  // capture. A new capture still needs its own split. GPU depth reuse remains available.
  using capture_time_t = std::optional<std::chrono::steady_clock::time_point>;
  [[nodiscard]] inline bool can_reuse_colour_warp(bool given, capture_time_t owner, capture_time_t current) noexcept {
    return !given || (owner && owner == current);
  }

  // One pair per matched slot. A new submission must not overwrite the overlay while
  // the previous completion is still waiting to be drawn.
  struct plane_t {
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;

    bool create(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &desc) {
      return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)) &&
             SUCCEEDED(device->CreateShaderResourceView(image.Get(), nullptr, &srv)) &&
             SUCCEEDED(device->CreateRenderTargetView(image.Get(), nullptr, &rtv));
    }
  };

  struct pair_t {
    plane_t scene, ink, background_kind;
    ComPtr<ID3D11Buffer> constants;
    std::uint64_t frame = 0;
    bool native = false;
    bool diagnostic = false;
    UINT width = 0, rows = 0;

    bool ensure(ID3D11Device *device, D3D11_TEXTURE2D_DESC desc) {
      if (constants) {
        D3D11_TEXTURE2D_DESC old {};
        scene.image->GetDesc(&old);
        if (desc.Width == old.Width && desc.Height == old.Height && desc.Format == old.Format) {
          return true;
        }
      }
      *this = {};
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = desc.CPUAccessFlags = 0;
      D3D11_BUFFER_DESC buffer {};
      buffer.ByteWidth = 64;
      buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      return scene.create(device, desc) && ink.create(device, desc) &&
             SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &constants));
    }
  };

  class pass_t {
    ComPtr<ID3D11PixelShader> split_, overlay_;
    ComPtr<ID3D11BlendState> over_;
    ComPtr<ID3D11ComputeShader> collect_, select_;
    ComPtr<ID3D11Buffer> field_;
    ComPtr<ID3D11UnorderedAccessView> keys_, plane_;
    ComPtr<ID3D11ShaderResourceView> plane_view_;
    UINT capacity_ = 0;

    static bool make_words(ID3D11Device *device, UINT count, ComPtr<ID3D11UnorderedAccessView> &out,
                           ComPtr<ID3D11ShaderResourceView> *view = nullptr) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = count * sizeof(UINT);
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | (view ? D3D11_BIND_SHADER_RESOURCE : 0u);
      ComPtr<ID3D11Buffer> data;
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav {};
      uav.Format = DXGI_FORMAT_R32_UINT;
      uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      uav.Buffer.NumElements = count;
      ComPtr<ID3D11UnorderedAccessView> made;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &data)) ||
          FAILED(device->CreateUnorderedAccessView(data.Get(), &uav, &made))) {
        return false;
      }
      if (view) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv {};
        srv.Format = DXGI_FORMAT_R32_UINT;
        srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srv.Buffer.NumElements = count;
        if (FAILED(device->CreateShaderResourceView(data.Get(), &srv, view->GetAddressOf()))) {
          return false;
        }
      }
      out = std::move(made);
      return true;
    }

    // The converter owns the immediate context. Leave the ordinary raster path ready
    // for the following warp or YUV conversion, with no borrowed textures bound.
    static void draw(ID3D11DeviceContext *ctx, ID3D11VertexShader *vs, ID3D11PixelShader *ps, ID3D11Buffer *constants, ID3D11SamplerState *sampler, const D3D11_VIEWPORT &viewport, ID3D11RenderTargetView *const *targets, UINT count, ID3D11ShaderResourceView *const *inputs, UINT n, ID3D11BlendState *blend) {
      ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      ctx->RSSetViewports(1, &viewport);
      ctx->OMSetBlendState(blend, nullptr, ~0u);
      ctx->OMSetRenderTargets(count, targets, nullptr);
      ctx->VSSetShader(vs, nullptr, 0);
      ctx->PSSetShader(ps, nullptr, 0);
      ctx->PSSetSamplers(0, 1, &sampler);
      ctx->PSSetConstantBuffers(6, 1, &constants);
      ctx->PSSetShaderResources(0, n, inputs);
      ctx->Draw(3, 0);
      ID3D11ShaderResourceView *empty[4] {};
      ctx->PSSetShaderResources(0, n, empty);
      ctx->OMSetRenderTargets(0, nullptr, nullptr);
      if (blend) {
        ctx->OMSetBlendState(nullptr, nullptr, ~0u);
      }
      constants = nullptr;
      ctx->PSSetConstantBuffers(6, 1, &constants);
    }

  public:
    bool initialize(ID3D11Device *device, ID3DBlob *split, ID3DBlob *overlay, ID3DBlob *collect, ID3DBlob *select) {
      *this = {};
      D3D11_BLEND_DESC blend {};
      auto &target = blend.RenderTarget[0];
      target.BlendEnable = TRUE;
      target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
      target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
      target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
      target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = sizeof(models::depth_tensor_content_rect_t);
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      return split && overlay && collect && select &&
             SUCCEEDED(device->CreateComputeShader(collect->GetBufferPointer(), collect->GetBufferSize(), nullptr, &collect_)) &&
             SUCCEEDED(device->CreateComputeShader(select->GetBufferPointer(), select->GetBufferSize(), nullptr, &select_)) &&
             SUCCEEDED(device->CreateBuffer(&constants, nullptr, &field_)) &&
             make_words(device, 1u, plane_, &plane_view_) &&
             SUCCEEDED(device->CreatePixelShader(split->GetBufferPointer(), split->GetBufferSize(), nullptr, &split_)) &&
             SUCCEEDED(device->CreatePixelShader(overlay->GetBufferPointer(), overlay->GetBufferSize(), nullptr, &overlay_)) &&
             SUCCEEDED(device->CreateBlendState(&blend, &over_));
    }

    ID3D11ShaderResourceView *split(
      ID3D11Device *device, ID3D11DeviceContext *ctx, ID3D11VertexShader *vs,
      ID3D11SamplerState *sampler, ID3D11Texture2D *picture, ID3D11ShaderResourceView *source,
      ID3D11ShaderResourceView *matte, ID3D11ShaderResourceView *before,
      const models::given_text_mask_t &text, models::input_color_space space,
      float fit_x, float fit_y, std::uint64_t frame, pair_t &pair,
      const models::depth_input_region_t &region = {}, bool diagnostic = false
    ) {
      pair.frame = 0;
      if (!over_ || !vs || !sampler || !matte || !picture || !source || !text.coverage || text.text_first >= text.text_end || text.text_first < text.top || text.text_end - text.top > text.rows) {
        return nullptr;
      }
      D3D11_TEXTURE2D_DESC desc {};
      picture->GetDesc(&desc);
      if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1 || text.text_end > desc.Height || !(fit_x > 0 && fit_y > 0) || (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) || !pair.ensure(device, desc)) {
        return nullptr;
      }

      const bool window = region.authority == models::depth_analysis_authority_e::foreground_client;
      const UINT left = window ? region.left : 0, right = window ? region.right : desc.Width;
      const UINT top = window ? region.top : 0, bottom = window ? region.bottom : desc.Height;
      const UINT first = std::max(top, text.text_first), end = std::min(bottom, text.text_end);
      if (first >= end || left >= right || right > desc.Width || bottom > desc.Height ||
          (!window && region.authority != models::depth_analysis_authority_e::full_source)) {
        return nullptr;
      }
      pair.width = right - left;
      pair.rows = end - first;
      const UINT needed = pair.width * pair.rows;
      if (needed > capacity_) {
        const UINT rounded = (needed + 65535u) & ~65535u;
        if (!make_words(device, rounded, keys_)) return nullptr;
        capacity_ = rounded;
      }
      struct {
        std::array<float, 4> rect;
        UINT top, first, end, native;
        float white;
        UINT linear;
        float fit_x, fit_y;
        UINT left, top_edge, right, bottom;
      } data {text.rect, std::max(top, text.top), first, end, before ? 1u : 0u,
              space == models::input_color_space::scrgb_hdr ? text.sdr_white : 1.0f,
              models::input_color_space_is_linear(space) ? 1u : 0u, fit_x, fit_y, left, top, right, bottom};

      static_assert(sizeof(data) == 64);
      ctx->UpdateSubresource(pair.constants.Get(), 0, nullptr, &data, 0, 0);
      ctx->CopyResource(pair.scene.image.Get(), picture);
      const D3D11_VIEWPORT rows {0, float(first), float(desc.Width), float(end - first), 0, 1};
      ID3D11RenderTargetView *targets[] {pair.scene.rtv.Get(), pair.ink.rtv.Get(), nullptr};
      if (diagnostic) {
        // Live compositing samples only the current band. A full texture dump must
        // never expose stale ink from other frames outside it.
        constexpr float clear[4] {};
        ctx->ClearRenderTargetView(targets[1], clear);
        if (!pair.background_kind.rtv) {
          pair.scene.image->GetDesc(&desc);
          desc.Format = DXGI_FORMAT_R8_UINT;
          if (!pair.background_kind.create(device, desc)) pair.background_kind = {};
        }
        targets[2] = pair.background_kind.rtv.Get();
        if (targets[2]) ctx->ClearRenderTargetView(targets[2], clear);
      }
      ID3D11ShaderResourceView *inputs[] {source, matte, text.coverage, before};
      draw(ctx, vs, split_.Get(), pair.constants.Get(), sampler, rows, targets, targets[2] ? 3 : 2, inputs, 4, nullptr);
      pair.frame = frame;
      pair.native = before != nullptr;
      pair.diagnostic = diagnostic;
      return pair.scene.srv.Get();
    }

    void composite(ID3D11DeviceContext *ctx, ID3D11VertexShader *vs, ID3D11SamplerState *sampler, const D3D11_VIEWPORT &viewport, ID3D11RenderTargetView *target, const pair_t &pair,
                   ID3D11ShaderResourceView *base, ID3D11ShaderResourceView *matte,
                   const models::depth_tensor_content_rect_t &content) const {
      // Derive one signed P95 per draw from this matched scene, without a CPU readback.
      static_assert(sizeof(content) == 16);
      ctx->UpdateSubresource(field_.Get(), 0, nullptr, &content, 0, 0);
      constexpr UINT clear[4] {};
      ctx->ClearUnorderedAccessViewUint(plane_.Get(), clear);
      ID3D11Buffer *constants[] {pair.constants.Get(), field_.Get()};
      ID3D11ShaderResourceView *inputs[] {pair.ink.srv.Get(), base, matte};
      ID3D11UnorderedAccessView *outputs[] {keys_.Get(), plane_.Get()};
      ctx->CSSetConstantBuffers(6, 2, constants);
      ctx->CSSetShaderResources(0, 3, inputs);
      ctx->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
      ctx->CSSetShader(collect_.Get(), nullptr, 0);
      ctx->Dispatch((pair.width + 15u) / 16u, (pair.rows + 15u) / 16u, 1u);
      ctx->CSSetShader(select_.Get(), nullptr, 0);
      ctx->Dispatch(1u, 1u, 1u);
      ID3D11Buffer *no_constants[2] {};
      ID3D11ShaderResourceView *no_inputs[3] {};
      ID3D11UnorderedAccessView *no_outputs[2] {};
      ctx->CSSetUnorderedAccessViews(0, 2, no_outputs, nullptr);
      ctx->CSSetShaderResources(0, 3, no_inputs);
      ctx->CSSetConstantBuffers(6, 2, no_constants);
      ctx->CSSetShader(nullptr, nullptr, 0);
      ID3D11ShaderResourceView *overlay[] {pair.ink.srv.Get(), plane_view_.Get()};
      draw(ctx, vs, overlay_.Get(), pair.constants.Get(), sampler, viewport, &target, 1, overlay, 2, over_.Get());
    }
  };
}  // namespace platf::dxgi::game_text_layers
