/**
 * @file src/host_sbs_text_mask_gpu.h
 * @brief The native pass of the text mask model: the network's maps to one opacity per band pixel.
 *
 * The network runs beside the depth model and its input is made with the depth model's
 * (`host_sbs_text_mask_preprocess_cs.hlsl`). This unit owns what comes after it: `resolve` reads the
 * network's planes and the band at native size, and writes one opacity per pixel of that band,
 * 0 to 255, and the matte: 1 where the opacity is at or above `cutoff_alpha8`. That matte is the
 * protection; no line or rectangle limits it. The logo plane the model also gives is written
 * only when asked for.
 */
#pragma once

#include "generated/depth_coordinate_v2_contract.h"
#include "host_sbs_compute_state_guard.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace models::host_sbs_text_mask {
  using Microsoft::WRL::ComPtr;

  // The numbers the passes and the host share; the shaders include the same file.
  namespace layout {
#define TEXT_PROTECTION_CONSTANT inline constexpr std::uint32_t
#include "src_assets/windows/assets/shaders/directx/include/host_sbs_text_protection_layout.hlsl"
#undef TEXT_PROTECTION_CONSTANT
  }  // namespace layout

  // The network's output, as the contract gives it: the line region, text lo, text hi, six
  // features, logo lo, logo hi.
  inline constexpr UINT map_width = depth_coordinate_v2::text_mask_output_width;
  inline constexpr UINT map_height = depth_coordinate_v2::text_mask_output_height;
  inline constexpr UINT output_planes = depth_coordinate_v2::text_mask_output_c;
  inline constexpr UINT output_floats = output_planes * map_width * map_height;
  static_assert(output_planes == 11u, "the native pass reads planes 1 to 10 of eleven");
  inline constexpr UINT cutoff_alpha8 = layout::TEXT_MASK_CUTOFF_ALPHA8;
  inline constexpr float skip = 0.1f;

  // The small per-pixel networks of the present model, and the rows of four floats they take in
  // the weights file: first layer, its biases, second layer, its biases, last layer, its bias;
  // once for text and once for logos. A file of another size belongs to another model.
  inline constexpr UINT hidden_first = 48u;
  inline constexpr UINT hidden_second = 24u;
  inline constexpr UINT rows_per_head = hidden_first * 15u + hidden_first / 4u + hidden_second * (hidden_first / 4u) + hidden_second / 4u + hidden_second / 4u + 1u;
  inline constexpr UINT weight_rows = 2u * rows_per_head;

  /**
   * The third and fourth neighbour distances of the native pass for a band of this width. They
   * follow the size of a cell in native pixels and are rounded half to even, as the model was
   * trained; another rounding would move a neighbour at a few widths.
   */
  inline std::array<UINT, 2u> neighbour_distances(UINT band_width) {
    const double cell = static_cast<double>(band_width) / static_cast<double>(map_width);
    const auto whole = [](double v) {
      return static_cast<UINT>(std::nearbyint(v));
    };
    return {std::max(3u, whole(cell) + 1u), std::max(4u, whole(1.5 * cell) + 1u)};
  }

  class pass_t {
    struct mask_constants_t {
      UINT band_width, band_height, radius_third, radius_fourth, hidden_first, hidden_second;
      float skip;
      UINT write_logo;
    };

    struct plane_t {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
    };

    using compute_state_t = host_sbs_compute_state::guard_t<3u, 3u, 1u>;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11ComputeShader> mask_shader_;
    ComPtr<ID3D11Buffer> weights_, mask_constants_;
    ComPtr<ID3D11ShaderResourceView> weights_srv_;
    plane_t text_, logo_, matte_;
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
     * Takes the compiled pass (`host_sbs_shader_cache::host_sbs_text_mask_resolve`) and loads the
     * per-pixel networks' weights. `error` says what was wrong when the result is false; the
     * pass is then unusable.
     */
    bool initialize(ID3D11Device *device, ID3D11ComputeShader *mask_shader, const std::filesystem::path &weights_file, std::string &error) {
      device_ = device;
      mask_shader_ = mask_shader;
      if (!mask_shader_) {
        error = "the text mask shader is missing";
        return false;
      }
      std::ifstream in(weights_file, std::ios::binary | std::ios::ate);
      const auto bytes = in ? static_cast<std::uint64_t>(in.tellg()) : 0u;
      if (bytes != static_cast<std::uint64_t>(weight_rows) * 4u * sizeof(float)) {
        error = "the text mask weights file is missing or is not of this model: " + weights_file.string();
        return false;
      }
      std::vector<float> rows(static_cast<std::size_t>(weight_rows) * 4u);
      in.seekg(0);
      in.read(reinterpret_cast<char *>(rows.data()), static_cast<std::streamsize>(bytes));
      if (!in || !std::all_of(rows.begin(), rows.end(), [](float v) {
            return std::isfinite(v);
          })) {
        error = "the text mask weights file could not be read whole or holds a value that is not finite";
        return false;
      }
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(bytes);
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = 4u * sizeof(float);
      D3D11_SUBRESOURCE_DATA data {};
      data.pSysMem = rows.data();
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = sizeof(mask_constants_t);
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (FAILED(device_->CreateBuffer(&desc, &data, &weights_)) ||
          FAILED(device_->CreateShaderResourceView(weights_.Get(), nullptr, &weights_srv_)) ||
          FAILED(device_->CreateBuffer(&constants, nullptr, &mask_constants_))) {
        error = "the text mask buffers could not be created";
        return false;
      }
      return true;
    }

    /** Makes the planes fit a band of this size; they keep their contents while the size stays. */
    bool resize(UINT band_width, UINT band_height) {
      if (band_width == width_ && band_height == height_ && text_.texture) {
        return true;
      }
      width_ = height_ = 0u;
      if (!mask_shader_ || band_width == 0u || band_height == 0u ||
          !plane(band_width, band_height, DXGI_FORMAT_R32_UINT, text_) ||
          !plane(band_width, band_height, DXGI_FORMAT_R8_UNORM, logo_) ||
          !plane(band_width, band_height, DXGI_FORMAT_R32_UINT, matte_)) {
        return false;
      }
      width_ = band_width;
      height_ = band_height;
      return true;
    }

    /**
     * The opacities from the network's maps (`output_floats` floats, plane after plane) and the
     * band at native size as display colour, of the size given to `resize`. The logo plane is
     * computed and written only with `write_logo`. With `indirect`, the groups are read from
     * that buffer at `indirect_offset` (`TEXT_MASK_TILE` pixels a side a group, or none), so a pass
     * before this one decides on the GPU whether the masks are made.
     */
    void resolve(ID3D11DeviceContext *context, ID3D11ShaderResourceView *maps, ID3D11ShaderResourceView *display_band, bool write_logo = false,
                 ID3D11Buffer *indirect = nullptr, UINT indirect_offset = 0u) {
      const auto distance = neighbour_distances(width_);
      const mask_constants_t values {width_, height_, distance[0], distance[1], hidden_first, hidden_second, skip, write_logo ? 1u : 0u};
      context->UpdateSubresource(mask_constants_.Get(), 0u, nullptr, &values, 0u, 0u);
      const compute_state_t restore(context);
      compute_state_t::unbind(context);
      context->CSSetShader(mask_shader_.Get(), nullptr, 0u);
      context->CSSetConstantBuffers(0u, 1u, mask_constants_.GetAddressOf());
      const std::array<ID3D11ShaderResourceView *, 3u> srvs {display_band, maps, weights_srv_.Get()};
      context->CSSetShaderResources(0u, 3u, srvs.data());
      const std::array<ID3D11UnorderedAccessView *, 3u> uavs {text_.uav.Get(), logo_.uav.Get(), matte_.uav.Get()};
      context->CSSetUnorderedAccessViews(0u, 3u, uavs.data(), nullptr);
      if (indirect) {
        context->DispatchIndirect(indirect, indirect_offset);
      } else {
        const auto tile = layout::TEXT_MASK_TILE;
        context->Dispatch((width_ + tile - 1u) / tile, (height_ + tile - 1u) / tile, 1u);
      }
    }

    /** The text opacity of each band pixel, 0 to 255 (R32_UINT), as `resolve` last wrote it. */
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

    /** The protection (R32_UINT): 1 where the opacity is at or above the cutoff. */
    ID3D11ShaderResourceView *text_matte() const {
      return matte_.srv.Get();
    }

    ID3D11Texture2D *text_matte_texture() const {
      return matte_.texture.Get();
    }

    /** The logo mask (R8_UNORM); written only by a `resolve` with `write_logo`. */
    ID3D11ShaderResourceView *logo_mask() const {
      return logo_.srv.Get();
    }

    ID3D11Texture2D *logo_mask_texture() const {
      return logo_.texture.Get();
    }
  };
}  // namespace models::host_sbs_text_mask
