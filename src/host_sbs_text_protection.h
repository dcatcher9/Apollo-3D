/**
 * @file src/host_sbs_text_protection.h
 * @brief The subtitle protection of one completed observation: the text mask and its plane.
 *
 * There are no lines and no rectangles. The text mask network's maps and the band give one
 * matte for the whole band (`host_sbs_text_mask_gpu.h`); every pixel of it is protected. The
 * depth under those pixels gives the plane the text is held at
 * (`host_sbs_text_plane_cs.hlsl`). One `dispatch` queues all of it behind the completed root:
 *
 *   begin    reads the root: held, or the mask network ran for this observation, or not
 *   mask     the matte, when the network ran
 *   count    the scene under the protected pixels, by plane level
 *   resolve  the plane over time and the condition the draw reads
 *
 * Nothing waits and nothing is read back: every decision is taken on the GPU.
 */
#pragma once

#include "host_sbs_compute_state_guard.h"
#include "host_sbs_text_mask_gpu.h"
#include "model_manager.h"

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <string>
#include <wrl/client.h>

namespace models::host_sbs_text_protection {
  using Microsoft::WRL::ComPtr;
  namespace layout = host_sbs_text_mask::layout;

  inline constexpr std::string_view weights_path = "models/text_mask_small_weights.bin";
  // The per-pixel weights that belong to the packaged mask network; another file is refused.
  inline constexpr std::string_view weights_sha256 = "75c8847532afac749d0b3d04925dd8b5c87ab08c2a6d2e80b4db46b732e1b9e9";

  // The step record begin writes: state and reason, then the groups of the mask and the count pass.
  inline constexpr UINT step_bytes = layout::TEXT_STEP_BYTES;
  inline constexpr UINT step_mask_arguments = layout::TEXT_STEP_MASK_ARGUMENTS;
  inline constexpr UINT step_count_arguments = layout::TEXT_STEP_COUNT_ARGUMENTS;
  inline constexpr UINT step_current = layout::TEXT_STEP_CURRENT;
  // Covered, invalid, and one bucket per plane level and one above the last.
  inline constexpr UINT count_words = layout::TEXT_COUNT_WORDS;

  /** What one dispatch reads of the estimator's completed observation. */
  struct frame_t {
    UINT source_width = 0u, source_height = 0u;  // the analysed picture
    UINT band_height = 0u;  // its bottom rows the mask is of
    UINT field_width = 0u, field_height = 0u;
    std::array<UINT, 4u> content {};  // the picture's cells in the field, half open
    std::uint64_t frame = 0u, analysis_generation = 0u, observation_us = 0u, token = 0u;
    UINT postprocess_mode = 0u, expected_work = 0u;
    bool input_domain_reset = false;
    // The band (display colour, native size) and the mask network's output. Without either,
    // the observation publishes its plane state with nothing protected.
    ID3D11ShaderResourceView *band = nullptr;
    ID3D11ShaderResourceView *maps = nullptr;
    ID3D11ShaderResourceView *root = nullptr;  // the conditional root, raw view
    ID3D11Buffer *root_arguments = nullptr;  // the same buffer, for its indirect arguments
    UINT observation_arguments = 0u;  // byte offset of the "an observation completed" groups
    ID3D11ShaderResourceView *scene_state = nullptr, *depth_health = nullptr, *base_field = nullptr;
    ID3D11Buffer *depth_constants = nullptr, *coordinate_constants = nullptr;
    // The estimator's own records, written here.
    ID3D11UnorderedAccessView *plane_state = nullptr, *identity = nullptr, *condition = nullptr;
  };

  struct views_t {
    ComPtr<ID3D11ShaderResourceView> matte, alpha8;
    ComPtr<ID3D11Buffer> step;
  };

  class protection_t {
    using compute_state_t = host_sbs_compute_state::guard_t<5u, 5u, 3u>;

    struct buffer_t {
      ComPtr<ID3D11Buffer> data;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
    };

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11ComputeShader> begin_, count_, resolve_;
    host_sbs_text_mask::pass_t mask_;
    buffer_t step_, counts_;
    ComPtr<ID3D11Buffer> constants_;
    bool mask_ready_ = false;
    bool dispatched_ = false;

    bool structured(buffer_t &out, UINT words) const {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = words * 4u;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = 4u;
      return SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &out.data)) &&
             SUCCEEDED(device_->CreateShaderResourceView(out.data.Get(), nullptr, &out.srv)) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(out.data.Get(), nullptr, &out.uav));
    }

    bool raw_arguments(buffer_t &out, UINT bytes) const {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = bytes;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
      const std::array<UINT, step_bytes / 4u> zero {};
      const D3D11_SUBRESOURCE_DATA data {zero.data(), 0u, 0u};
      D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      view.Buffer.NumElements = bytes / 4u;
      view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      return SUCCEEDED(device_->CreateBuffer(&desc, &data, &out.data)) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(out.data.Get(), &view, &out.uav));
    }

  public:
    /** The four compiled passes, in the order the producer's shader set lists them. */
    struct passes_t {
      ID3D11ComputeShader *begin = nullptr, *mask = nullptr, *count = nullptr, *resolve = nullptr;
    };

    /**
     * Takes the compiled passes and loads the mask's weights from `assets_dir`. False when the
     * plane passes or their buffers are missing: nothing can be published then. A mask that
     * cannot be made (`mask_ready()` false, `error` says why) leaves the plane passes usable;
     * they then publish that nothing is protected.
     */
    bool prepare(ID3D11Device *device, const passes_t &passes, const std::filesystem::path &assets_dir, std::string &error) {
      device_ = device;
      begin_ = passes.begin;
      count_ = passes.count;
      resolve_ = passes.resolve;
      if (!begin_ || !count_ || !resolve_) {
        error = "the text plane shaders are missing";
        return false;
      }
      const auto weights = assets_dir / weights_path;
      if (file_sha256_hex(weights) != weights_sha256) {
        error = "the text mask weights file is missing or is not the packaged one: " + weights.string();
      } else {
        mask_ready_ = mask_.initialize(device, passes.mask, weights, error);
      }
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = 96u;
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (!raw_arguments(step_, step_bytes) || !structured(counts_, count_words) ||
          FAILED(device_->CreateBuffer(&constants, nullptr, &constants_))) {
        error = "the text protection buffers could not be created";
        return false;
      }
      return true;
    }

    [[nodiscard]] bool ready() const {
      return resolve_ && constants_;
    }

    /** The mask pass has its shader and weights. */
    [[nodiscard]] bool mask_ready() const {
      return mask_ready_;
    }

    /** Queues the observation's protection. False when a resource it needs is missing. */
    bool dispatch(ID3D11DeviceContext *context, const frame_t &f) {
      if (!ready() || !f.root || !f.root_arguments || !f.scene_state || !f.depth_health ||
          !f.base_field || !f.depth_constants || !f.coordinate_constants || !f.plane_state || !f.identity ||
          !f.condition) {
        return false;
      }
      const bool mask = mask_ready_ && f.band && f.maps && mask_.resize(f.source_width, f.band_height);
      const auto lo = [](std::uint64_t v) {
        return static_cast<UINT>(v);
      };
      const auto hi = [](std::uint64_t v) {
        return static_cast<UINT>(v >> 32u);
      };
      const std::array<UINT, 24u> values {
        f.field_width, f.field_height, 0u, 0u,
        f.source_width, f.source_height, 0u, f.input_domain_reset ? 1u : 0u,
        lo(f.frame), hi(f.frame), lo(f.analysis_generation), hi(f.analysis_generation),
        f.content[0], f.content[1], f.content[2], f.content[3],
        lo(f.observation_us), hi(f.observation_us), lo(f.token), hi(f.token),
        f.postprocess_mode, f.expected_work, mask ? 1u : 0u, 0u
      };
      context->UpdateSubresource(constants_.Get(), 0u, nullptr, values.data(), 0u, 0u);
      {
        const compute_state_t restore(context);
        compute_state_t::unbind(context);
        ID3D11Buffer *const buffers[3] {f.depth_constants, f.coordinate_constants, constants_.Get()};
        context->CSSetConstantBuffers(0u, 3u, buffers);
        const std::array<ID3D11ShaderResourceView *, 5u> root_only {nullptr, nullptr, nullptr, nullptr, f.root};
        context->CSSetShaderResources(0u, 5u, root_only.data());
        const std::array<ID3D11UnorderedAccessView *, 5u> begin_outputs {step_.uav.Get(), counts_.uav.Get(), nullptr, f.identity, nullptr};
        context->CSSetUnorderedAccessViews(0u, 5u, begin_outputs.data(), nullptr);
        context->CSSetShader(begin_.Get(), nullptr, 0u);
        context->Dispatch(1u, 1u, 1u);
        compute_state_t::unbind(context);
      }
      // The mask restores the compute state itself.
      if (mask) {
        mask_.resolve(context, f.maps, f.band, false, step_.data.Get(), step_mask_arguments);
      }
      {
        const compute_state_t restore(context);
        compute_state_t::unbind(context);
        ID3D11Buffer *const buffers[3] {f.depth_constants, f.coordinate_constants, constants_.Get()};
        context->CSSetConstantBuffers(0u, 3u, buffers);
        if (mask) {
          const std::array<ID3D11ShaderResourceView *, 5u> count_inputs {nullptr, nullptr, f.base_field, mask_.text_matte(), nullptr};
          context->CSSetShaderResources(0u, 5u, count_inputs.data());
          const std::array<ID3D11UnorderedAccessView *, 5u> count_outputs {nullptr, counts_.uav.Get(), nullptr, nullptr, nullptr};
          context->CSSetUnorderedAccessViews(0u, 5u, count_outputs.data(), nullptr);
          context->CSSetShader(count_.Get(), nullptr, 0u);
          context->DispatchIndirect(step_.data.Get(), step_count_arguments);
          compute_state_t::unbind(context);
        }

        context->CSSetConstantBuffers(0u, 3u, buffers);
        const std::array<ID3D11ShaderResourceView *, 5u> resolve_inputs {f.scene_state, f.depth_health, nullptr, nullptr, nullptr};
        context->CSSetShaderResources(0u, 5u, resolve_inputs.data());
        // The identity is begin's: resolve does not touch it.
        const std::array<ID3D11UnorderedAccessView *, 5u> resolve_outputs {
          step_.uav.Get(), counts_.uav.Get(), f.plane_state, nullptr, f.condition
        };
        context->CSSetUnorderedAccessViews(0u, 5u, resolve_outputs.data(), nullptr);
        context->CSSetShader(resolve_.Get(), nullptr, 0u);
        context->DispatchIndirect(f.root_arguments, f.observation_arguments);
        compute_state_t::unbind(context);
      }
      dispatched_ = true;
      return true;
    }

    /** The matte of the last observation that published, once a mask was dispatched. */
    [[nodiscard]] views_t views() const {
      if (!dispatched_ || !mask_ready_) {
        return {};
      }
      return {mask_.text_matte(), mask_.text_alpha8(), step_.data};
    }
  };
}  // namespace models::host_sbs_text_protection
