/**
 * @file src/host_sbs_text_mask_gpu.h
 * @brief The native pass of the text mask model: the network's maps to one opacity per band pixel.
 *
 * The network runs beside the depth model and its input is made with the depth model's
 * (`host_sbs_text_mask_preprocess_cs.hlsl`). This unit owns what comes after it: `resolve` reads the
 * network's two planes, the text answer and the line answer, and writes one opacity per pixel of
 * the band at native size, 0 to 255, the greater of the two answers enlarged to it, and the matte:
 * 1 where the text's opacity is at or above `cutoff_alpha8`, 2 where only the line's is. That matte
 * is the protection; no line or rectangle limits it.
 */
#pragma once

#include "generated/depth_coordinate_v2_contract.h"
#include "host_sbs_compute_state_guard.h"

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <string>
#include <wrl/client.h>

namespace models::host_sbs_text_mask {
  using Microsoft::WRL::ComPtr;

  // The numbers the passes and the host share; the shaders include the same file.
  namespace layout {
#define TEXT_PROTECTION_CONSTANT inline constexpr std::uint32_t
#include "src_assets/windows/assets/shaders/directx/include/host_sbs_text_protection_layout.hlsl"
#undef TEXT_PROTECTION_CONSTANT
  }  // namespace layout

  // The network's output, as the contract gives it: the text answer, then the line answer, each a
  // probability per cell of the network's picture.
  inline constexpr UINT output_planes = depth_coordinate_v2::text_mask_output_c;
  // The planes are of the network's picture of this band (models::text_mask_shape_for), which is
  // never of more cells than the 16:9 one.
  inline constexpr UINT output_floats = output_planes * depth_coordinate_v2::text_mask_output_width * depth_coordinate_v2::text_mask_output_height;
  static_assert(output_planes == 2u, "the native pass reads the text plane and the line plane");
  inline constexpr UINT cutoff_alpha8 = layout::TEXT_MASK_CUTOFF_ALPHA8;

  class pass_t {
    struct mask_constants_t {
      UINT band_width, band_height, map_width, map_height;
    };

    struct plane_t {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
    };

    using compute_state_t = host_sbs_compute_state::guard_t<1u, 2u, 1u>;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11ComputeShader> mask_shader_;
    ComPtr<ID3D11Buffer> mask_constants_;
    plane_t text_, matte_;
    bool export_alpha8_ = false;
    UINT width_ = 0u, height_ = 0u;

    bool plane(UINT width, UINT height, DXGI_FORMAT format, plane_t &out) const {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
      desc.Format = format;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      out = {};
      return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &out.texture)) &&
             SUCCEEDED(device_->CreateShaderResourceView(out.texture.Get(), nullptr, &out.srv)) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(out.texture.Get(), nullptr, &out.uav));
    }

  public:
    /**
     * Takes the compiled pass (`host_sbs_shader_cache::host_sbs_text_mask_resolve`). `error` says
     * what was wrong when the result is false; the pass is then unusable.
     */
    bool initialize(ID3D11Device *device, ID3D11ComputeShader *mask_shader, std::string &error, bool export_alpha8 = true) {
      export_alpha8_ = export_alpha8;
      device_ = device;
      mask_shader_ = mask_shader;
      if (!mask_shader_) {
        error = "the text mask shader is missing";
        return false;
      }
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = sizeof(mask_constants_t);
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (FAILED(device_->CreateBuffer(&constants, nullptr, &mask_constants_))) {
        error = "the text mask constants could not be created";
        return false;
      }
      return true;
    }

    /** Makes the planes fit a band of this size; they keep their contents while the size stays. */
    bool resize(UINT band_width, UINT band_height) {
      if (band_width == width_ && band_height == height_ && matte_.texture) {
        return true;
      }
      width_ = height_ = 0u;
      if (!mask_shader_ || band_width == 0u || band_height == 0u ||
          (export_alpha8_ && !plane(band_width, band_height, DXGI_FORMAT_R32_UINT, text_)) ||
          !plane(band_width, band_height, DXGI_FORMAT_R32_UINT, matte_)) {
        return false;
      }
      width_ = band_width;
      height_ = band_height;
      return true;
    }

    /**
     * The opacities from the network's maps (planes of `map_width` by `map_height`, plane after
     * plane) for a band of the size given to `resize`. With `indirect`, the groups are read from that buffer at
     * `indirect_offset` (`TEXT_MASK_TILE` pixels a side a group, or none), so a pass before this
     * one decides on the GPU whether the mask is made.
     */
    void resolve(ID3D11DeviceContext *context, ID3D11ShaderResourceView *maps, UINT map_width, UINT map_height, ID3D11Buffer *indirect = nullptr, UINT indirect_offset = 0u) {
      const mask_constants_t values {width_, height_, map_width, map_height};
      context->UpdateSubresource(mask_constants_.Get(), 0u, nullptr, &values, 0u, 0u);
      const compute_state_t restore(context);
      compute_state_t::unbind(context);
      context->CSSetShader(mask_shader_.Get(), nullptr, 0u);
      context->CSSetConstantBuffers(0u, 1u, mask_constants_.GetAddressOf());
      context->CSSetShaderResources(0u, 1u, &maps);
      const std::array<ID3D11UnorderedAccessView *, 2u> uavs {text_.uav.Get(), matte_.uav.Get()};
      context->CSSetUnorderedAccessViews(0u, 2u, uavs.data(), nullptr);
      if (indirect) {
        context->DispatchIndirect(indirect, indirect_offset);
      } else {
        const auto tile = layout::TEXT_MASK_TILE;
        context->Dispatch((width_ + tile - 1u) / tile, (height_ + tile - 1u) / tile, 1u);
      }
    }

    /** The protection opacity of each band pixel, 0 to 255 (R32_UINT), as `resolve` last wrote it. */
    ID3D11ShaderResourceView *text_alpha8() const {
      return text_.srv.Get();
    }

    ID3D11Texture2D *text_alpha8_texture() const {
      return text_.texture.Get();
    }

    /** The size the planes were last made for. */
    [[nodiscard]] UINT width() const {
      return width_;
    }

    [[nodiscard]] UINT height() const {
      return height_;
    }

    /** The opacity and the protection as outputs, for a mask that is not made from the maps. */
    ID3D11UnorderedAccessView *text_alpha8_output() const {
      return text_.uav.Get();
    }

    ID3D11UnorderedAccessView *text_matte_output() const {
      return matte_.uav.Get();
    }

    /** The protection (R32_UINT): 1 where the text's opacity is at or above the cutoff, 2 where only the line's is. */
    ID3D11ShaderResourceView *text_matte() const {
      return matte_.srv.Get();
    }

    ID3D11Texture2D *text_matte_texture() const {
      return matte_.texture.Get();
    }
  };
}  // namespace models::host_sbs_text_mask
