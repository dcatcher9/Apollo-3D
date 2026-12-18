/**
 * @file src/host_sbs_text_groups.h
 * @brief Frame-local spatial groups of an already selected R32_UINT text matte.
 *
 * For a depth texel d, block = d / 4 and bit = 4 * (d.y % 4) + d.x % 4.
 * Its ID is groups[block] if coverage[block] contains that bit, zero otherwise.
 * The sparse IDs depend only on this frame. Keep the original matte for coverage.
 * The caller consumes the borrowed view before the next dispatch on this instance.
 */
#pragma once

#include "host_sbs_compute_state_guard.h"
#include "host_sbs_eye_field.h"
#include "host_sbs_resolution.h"
#include "host_sbs_shader_cache.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>

namespace models::host_sbs_text_groups {
  using Microsoft::WRL::ComPtr;

  // Count distinct covered depth texels after connectivity, independent of
  // source resolution, bounding-box whitespace and repeated pixel samples.
  inline constexpr UINT minimum_depth_cells = 128u;

  struct view_t {
    ID3D11ShaderResourceView *groups {};
    ID3D11ShaderResourceView *coverage {};
    UINT columns {}, rows {};
  };

  struct draw_t {
    std::array<ID3D11ShaderResourceView *, 6> inputs;
    ID3D11Buffer *geometry, *subtitle;
    ID3D11SamplerState *sampler;
    bool export_dense = false;
  };

  class pass_t {
    static constexpr auto &programs = host_sbs_shader_cache::text_group_planes_specs;
    enum stage_e : unsigned {
      seed, seed_large, link, flatten, filter, draw_seed, draw_seed_large, draw_flatten, draw_filter, rows_in, collect, histogram, quantiles, field_out
    };
    static_assert(programs.size() == field_out + 1);

    struct plane_storage_t {
      ComPtr<ID3D11Buffer> stats, args, dispatches;
      ComPtr<ID3D11UnorderedAccessView> stats_uav, args_uav, dispatches_uav, samples, eyes;
      ComPtr<ID3D11ShaderResourceView> result;
      depth_tensor_shape_t shape {};
      UINT width {}, height {};

      bool create(ID3D11Device *device, depth_tensor_shape_t field, UINT blocks, UINT w, UINT h) {
        width = w;
        height = h;
        const auto buffer = [&](UINT words, ComPtr<ID3D11UnorderedAccessView> &uav,
                                ComPtr<ID3D11Buffer> &storage, bool indirect = false) {
          D3D11_BUFFER_DESC desc {};
          desc.ByteWidth = 4u * words;
          desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | (indirect ? 0u : D3D11_BIND_SHADER_RESOURCE);
          if (indirect) {
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
          }
          D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
          view.Format = indirect ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32_UINT;
          view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
          view.Buffer.NumElements = words;
          view.Buffer.Flags = indirect ? D3D11_BUFFER_UAV_FLAG_RAW : 0u;
          return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &storage)) &&
                 SUCCEEDED(device->CreateUnorderedAccessView(storage.Get(), &view, &uav));
        };
        D3D11_TEXTURE2D_DESC desc {};
        desc.Width = width;
        desc.Height = height * 2u;
        desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1u;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11Buffer> scratch;
        const UINT cells = field.width * field.height;
        shape = field;
        const UINT row_start = width * height + blocks + cells / minimum_depth_cells;
        // Five radix state words per retained group, then one slot and
        // two 256-bin histograms per group or additional 4096 samples.
        const UINT capacity = cells / minimum_depth_cells;
        const UINT chunks = capacity + width * height / 4096u;
        const UINT words = row_start + height + 5u * capacity + 513u * chunks;
        D3D11_SHADER_RESOURCE_VIEW_DESC rows_desc {};
        rows_desc.Format = DXGI_FORMAT_R32_UINT;
        rows_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        rows_desc.Buffer.FirstElement = row_start;
        rows_desc.Buffer.NumElements = height;
        ComPtr<ID3D11ShaderResourceView> rows;
        return buffer(4u * (blocks + 1u), stats_uav, stats) &&
               buffer(7u, args_uav, args, true) &&
               buffer(12u, dispatches_uav, dispatches, true) &&
               buffer(words, samples, scratch) &&
               SUCCEEDED(device->CreateShaderResourceView(scratch.Get(), &rows_desc, &rows)) &&
               SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)) &&
               SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &eyes)) &&
               SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &result)) &&
               host_sbs_eye_field::attach(result.Get(), rows.Get());
      }
    };
    plane_storage_t planes_;
    std::array<ComPtr<ID3D11ComputeShader>, programs.size()> shaders_;
    ComPtr<ID3D11Buffer> layout_;
    ComPtr<ID3D11UnorderedAccessView> parent_, labels_, coverage_;
    ComPtr<ID3D11ShaderResourceView> view_, bits_;
    /// Mirror of `cbuffer Layout` in include/host_sbs_text_groups_common.hlsl, padded to a whole register.
    struct alignas(16) layout_constants_t {
      UINT picture[2];
      UINT blocks[2];
      UINT origin[2];
      UINT extent[2];
      UINT minimum_depth_cells;
      UINT capacity;
      float slopes[2];
      UINT export_dense;
      UINT padding[3];

      bool operator==(const layout_constants_t &) const = default;
    };
    static_assert(sizeof(layout_constants_t) == 64u);
    layout_constants_t layout_values_ {};
    view_t grid_ {};
    std::string closure_;

    bool resize(ID3D11DeviceContext *context, UINT columns, UINT rows) {
      if (grid_.columns == columns && grid_.rows == rows) {
        return true;
      }
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = columns;
      desc.Height = rows;
      desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1u;
      desc.Format = DXGI_FORMAT_R32_UINT;
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
      ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      ComPtr<ID3D11Texture2D> parent, labels, coverage;
      ComPtr<ID3D11UnorderedAccessView> parent_uav, labels_uav, coverage_uav;
      ComPtr<ID3D11ShaderResourceView> view, bits;
      // A parent and a covered-cell count per 2x2 block neighbourhood.
      auto scratch = desc;
      scratch.Width = 2u * ((columns + 1u) / 2u);
      scratch.Height = (rows + 1u) / 2u;
      if (FAILED(device->CreateTexture2D(&scratch, nullptr, &parent)) ||
          FAILED(device->CreateTexture2D(&desc, nullptr, &labels)) ||
          FAILED(device->CreateUnorderedAccessView(parent.Get(), nullptr, &parent_uav)) ||
          FAILED(device->CreateUnorderedAccessView(labels.Get(), nullptr, &labels_uav)) ||
          FAILED(device->CreateTexture2D(&desc, nullptr, &coverage)) ||
          FAILED(device->CreateUnorderedAccessView(coverage.Get(), nullptr, &coverage_uav)) ||
          FAILED(device->CreateShaderResourceView(coverage.Get(), nullptr, &bits)) ||
          FAILED(device->CreateShaderResourceView(labels.Get(), nullptr, &view))) {
        return false;
      }
      parent_ = std::move(parent_uav);
      labels_ = std::move(labels_uav);
      view_ = std::move(view);
      coverage_ = std::move(coverage_uav);
      bits_ = std::move(bits);
      grid_ = {view_.Get(), bits_.Get(), columns, rows};
      return true;
    }

  public:
    bool initialize(ID3D11Device *device, const std::filesystem::path &root) {
      namespace cache = host_sbs_shader_cache;
      const auto sources = cache::snapshot_sources(root, programs);
      if (!device || !sources || layout_) {
        return false;
      }
      closure_ = cache::source_closure_sha256(sources);
      if (closure_ != cache::text_group_planes_source_closure_sha256) {
        return false;
      }
      for (std::size_t i = 0; i < programs.size(); ++i) {
        const auto code = cache::get(sources, programs[i]);
        if (!code || FAILED(device->CreateComputeShader(code->data(), code->size(), nullptr, &shaders_[i]))) {
          return false;
        }
      }
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = sizeof(layout_values_);
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      return closure_.size() == 64u && SUCCEEDED(device->CreateBuffer(&desc, nullptr, &layout_));
    }

    const std::string &closure() const {
      return closure_;
    }

    ID3D11Buffer *stats() const { return planes_.stats.Get(); }
    ID3D11ShaderResourceView *eyes() const { return planes_.result.Get(); }

    // With draw operands this is the converter's pass: the matte is checked against the current
    // picture, grouped, and each group's eye field is written. Every converter passes them.
    // Without them only the grouping runs, on the matte exactly as given. That form has no
    // converter caller; the grouping rules are tested through it, apart from depth and colour
    // (HostSbsTextMaskGpuTest.GroupsFollowInkAcrossSpacesAndRowsWithoutFillingTheGaps).
    view_t dispatch(ID3D11DeviceContext *context, ID3D11ShaderResourceView *matte, UINT width, UINT height,
                    depth_tensor_shape_t field, depth_tensor_content_rect_t content, const draw_t *draw = nullptr) {
      if (!context || !layout_ || !matte || !subtitle_analysis_field_valid(width, height, field, content) ||
          width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
          !resize(context, (field.width + 3u) / 4u, (field.height + 3u) / 4u)) {
        return {};
      }
      if (draw && (planes_.shape != field || planes_.width != width || planes_.height != height)) {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        plane_storage_t next;
        if (width > depth_coordinate_v2::text_band_max_extent || height > depth_coordinate_v2::text_band_max_extent || !next.create(device.Get(), field, grid_.columns * grid_.rows, width, height)) {
          return {};
        }
        planes_ = std::move(next);
      }
      const layout_constants_t values {
        .picture = {width, height},
        .blocks = {grid_.columns, grid_.rows},
        .origin = {content.left, content.top},
        .extent = {content.width(), content.height()},
        .minimum_depth_cells = minimum_depth_cells,
        .capacity = UINT(field.width * field.height) / minimum_depth_cells,
        .slopes = {host_sbs_eye_field::covered_side_slope, float(depth_coordinate_v2::max_horizontal_slope)},
        .export_dense = UINT(draw && draw->export_dense),
        .padding = {},
      };
      if (values != layout_values_) {
        context->UpdateSubresource(layout_.Get(), 0u, nullptr, &values, 0u, 0u);
        layout_values_ = values;
      }
      using guard_t = host_sbs_compute_state::guard_t<16u, 7u, 4u>;
      const guard_t restore(context);
      guard_t::unbind(context);
      ID3D11UnorderedAccessView *outputs[] {parent_.Get(), labels_.Get(), coverage_.Get()};
      context->CSSetConstantBuffers(0u, 1u, layout_.GetAddressOf());
      ComPtr<ID3D11SamplerState> previous_sampler;
      if (draw) {
        context->CSGetSamplers(0u, 1u, &previous_sampler);
        context->CSSetSamplers(0u, 1u, &draw->sampler);
        context->CSSetUnorderedAccessViews(6u, 1u, planes_.eyes.GetAddressOf(), nullptr);
        const UINT groups = (grid_.rows + 31u) / 32u;
        const UINT dispatches[] {0u, (grid_.rows + 3u) / 4u, 1u, 0u, groups, 1u,
                                 0u, (grid_.rows + 15u) / 16u, 1u, 0u, 1u, 1u};
        context->UpdateSubresource(planes_.dispatches.Get(), 0u, nullptr, dispatches, 0u, 0u);
        const UINT args[] {0u, 1u, 1u, 0u, 0u, 1u, 1u};
        context->UpdateSubresource(planes_.args.Get(), 0u, nullptr, args, 0u, 0u);
        ID3D11Buffer *cb[] {draw->geometry, draw->subtitle};
        context->CSSetConstantBuffers(2u, 2u, cb);
        context->CSSetShaderResources(0u, UINT(draw->inputs.size()), draw->inputs.data());
        const auto eyes = host_sbs_eye_field::companion(draw->inputs[1]);
        context->CSSetShaderResources(host_sbs_eye_field::pixel_slot, 1u, eyes.GetAddressOf());
        ID3D11UnorderedAccessView *work[] {planes_.stats_uav.Get(), planes_.dispatches_uav.Get(), planes_.samples.Get()};
        context->CSSetUnorderedAccessViews(3u, 3u, work, nullptr);
      } else {
        context->CSSetShaderResources(0u, 1u, &matte);
      }
      context->CSSetUnorderedAccessViews(0u, 3u, outputs, nullptr);
      const auto run = [&](unsigned program, UINT blocks_per_group) {
        context->CSSetShader(shaders_[program].Get(), nullptr, 0u);
        context->Dispatch((grid_.columns + blocks_per_group - 1u) / blocks_per_group,
                          (grid_.rows + blocks_per_group - 1u) / blocks_per_group, 1u);
      };
      if (draw) {
        // The row scan is the only direct dispatch. No CPU fence or readback.
        // Clear exported grids so zero work cannot publish the preceding frame.
        constexpr UINT zero[4] {};
        context->ClearUnorderedAccessViewUint(labels_.Get(), zero);
        context->ClearUnorderedAccessViewUint(coverage_.Get(), zero);
        context->CSSetShader(shaders_[rows_in].Get(), nullptr, 0u);
        context->Dispatch(height, 1u, 1u);
        context->CSSetUnorderedAccessViews(4u, 1u, planes_.args_uav.GetAddressOf(), nullptr);
        const auto indirect = [&](unsigned program, UINT index) {
          context->CSSetShader(shaders_[program].Get(), nullptr, 0u);
          context->DispatchIndirect(planes_.dispatches.Get(), 12u * index);
        };
        const bool large = width * height >= content.width() * content.height();
        indirect(large ? draw_seed_large : draw_seed, large ? 0u : 2u);
        indirect(link, 1u);
        indirect(draw_flatten, 1u);
        indirect(draw_filter, 1u);
        ID3D11UnorderedAccessView *none = nullptr;
        context->CSSetUnorderedAccessViews(4u, 1u, &none, nullptr);
        indirect(collect, 2u);
        for (unsigned digit = 0u; digit < sizeof(float); ++digit) {
          context->CSSetShader(shaders_[histogram].Get(), nullptr, 0u);
          context->DispatchIndirect(planes_.args.Get(), 16u);
          context->CSSetShader(shaders_[quantiles].Get(), nullptr, 0u);
          context->DispatchIndirect(planes_.args.Get(), 0u);
        }
        if (draw->export_dense) {
          // Exporters require a complete pair of textures even on empty frames.
          context->CSSetShader(shaders_[field_out].Get(), nullptr, 0u);
          context->Dispatch(height, 1u, 1u);
        } else {
          indirect(field_out, 3u);
        }
        context->CSSetSamplers(0u, 1u, previous_sampler.GetAddressOf());
      } else {
        const bool large = width * height >= 3u * content.width() * content.height();
        run(large ? seed_large : seed, large ? 4u : 16u);
        run(link, 32u);
        run(flatten, 32u);
        run(filter, 32u);
      }
      return grid_;
    }
  };
}  // namespace models::host_sbs_text_groups
