/**
 * @file src/host_sbs_text_protection.h
 * @brief Publish a network or Game 3D matte with its observation and depth owner.
 */
#pragma once

#include "host_sbs_compute_state_guard.h"
#include "host_sbs_text_mask_gpu.h"
#include "model_manager.h"

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <optional>
#include <string>
#include <wrl/client.h>

namespace models::host_sbs_text_protection {
  using Microsoft::WRL::ComPtr;
  namespace layout = host_sbs_text_mask::layout;

  // The step record begin writes: state and reason, then the groups of the mask.
  inline constexpr UINT step_bytes = layout::TEXT_STEP_BYTES;
  inline constexpr UINT step_mask_arguments = layout::TEXT_STEP_MASK_ARGUMENTS;
  inline constexpr UINT step_current = layout::TEXT_STEP_CURRENT;

  /** What one dispatch reads of the estimator's completed observation. */
  struct frame_t {
    UINT source_width = 0u, source_height = 0u;  // the analysed picture
    UINT band_height = 0u;  // the rows the mask is of: all, or a given mask's
    UINT field_width = 0u, field_height = 0u;
    std::array<UINT, 4u> content {};  // the picture's cells in the field, half open
    std::uint64_t frame = 0u, analysis_generation = 0u, observation_us = 0u, token = 0u;
    UINT postprocess_mode = 0u, expected_work = 0u;
    // The mask is a given one, made for these rows of the analysed picture by `observe_given`
    // when the frame was submitted. Then `band_height` and `maps` are not read.
    bool given = false;
    UINT given_top = 0u, given_rows = 0u;
    // The band (display colour, native size) and the mask network's output. Without either,
    // the observation publishes an unavailable identity.
    ID3D11ShaderResourceView *band = nullptr;
    ID3D11ShaderResourceView *maps = nullptr;
    UINT map_width = 0u, map_height = 0u;  // the size of the network's picture of this frame
    ID3D11ShaderResourceView *root = nullptr;  // the conditional root, raw view
    ID3D11ShaderResourceView *scene_state = nullptr, *depth_health = nullptr;
    ID3D11Buffer *depth_constants = nullptr, *coordinate_constants = nullptr;
    // The estimator's own records, written here.
    ID3D11UnorderedAccessView *identity = nullptr;
  };

  struct views_t {
    ComPtr<ID3D11ShaderResourceView> matte, alpha8;
    ComPtr<ID3D11Buffer> step;
  };

  /**
   * A mask the host is given for one submitted frame: the coverage of the text a Game 3D text
   * game's helper reports, placed on the analysed picture.
   */
  struct given_t {
    ID3D11ShaderResourceView *picture = nullptr;  // the captured texture the analysed picture lies in
    // The helper's text, premultiplied; alpha is coverage. Null when nothing is given for the
    // frame: its mask is then empty over the rows, and `text_first` equals `text_end`.
    ID3D11ShaderResourceView *coverage = nullptr;
    ID3D11SamplerState *sampler = nullptr;  // linear, clamped
    ID3D11UnorderedAccessView *band = nullptr;  // the picture's copy under the rows, of their size
    UINT source_width = 0u, source_height = 0u;  // the analysed picture
    UINT source_left = 0u, source_top = 0u;  // where it lies in the captured texture
    UINT top = 0u, rows = 0u;  // the rows of the analysed picture the matte covers
    UINT text_first = 0u, text_end = 0u;  // the rows the helper's text is current in
    std::array<float, 4u> rect {};  // the game's picture in analysed-picture pixels: left, top, 1/width, 1/height
    UINT colour_mode = 0u;
    float sdr_white = 0.0f;  // of an HDR capture, in scRGB units
  };

  // The given mask's record of its stretches: its cells, then one word for the text as a whole
  // (the shader's GivenCells).
  inline constexpr UINT given_cell_words =
    layout::TEXT_GIVEN_ROW_LIMIT * layout::TEXT_GIVEN_BLOCK_LIMIT * layout::TEXT_GIVEN_CELL_WORDS + 1u;

  class protection_t {
    using compute_state_t = host_sbs_compute_state::guard_t<5u, 6u, 3u>;

    struct buffer_t {
      ComPtr<ID3D11Buffer> data;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
    };

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11ComputeShader> begin_;
    ComPtr<ID3D11ComputeShader> given_observe_, given_judge_, given_matte_;
    host_sbs_text_mask::pass_t mask_;
    buffer_t step_, given_verdict_, given_cells_;
    ComPtr<ID3D11Buffer> constants_, given_constants_;

    /// Mirror of `cbuffer TextObservation` in host_sbs_text_identity_cs.hlsl.
    struct alignas(16) observation_constants_t {
      UINT field[4];  ///< field width, height, 0, 0
      UINT source[4];  ///< source width, height, 0, 0
      UINT frame[4];  ///< source frame low/high, analysis generation low/high
      UINT content[4];  ///< the picture's cells in the field, half open
      UINT observation[4];  ///< source time low/high, transaction token low/high
      UINT request[4];  ///< postprocess mode, expected work, 1 when the mask can be used, the mask's source
      UINT rows[4];  ///< a given mask's first row and row count in the analysed picture, 0, 0
    };
    static_assert(sizeof(observation_constants_t) == 112u);

    /// Mirror of `cbuffer GivenMaskConstants` in host_sbs_text_given_mask_cs.hlsl.
    struct alignas(16) given_mask_constants_t {
      UINT source[4];  ///< the analysed picture: width, height, and its left, top in the captured texture
      UINT rows[4];  ///< the matte's first row and row count, the current text's first and end row
      float rect[4];  ///< the game's picture in analysed-picture pixels: left, top, 1/width, 1/height
      UINT colour_mode;
      float sdr_white;  ///< SDR white of an HDR capture, scRGB
      UINT padding[2];
    };
    static_assert(sizeof(given_mask_constants_t) == 64u);
    bool mask_ready_ = false;
    bool dispatched_ = false;
    // The rows the matte in `mask_` was last made for by `observe_given`, or none.
    bool given_made_ = false;
    UINT given_top_ = 0u, given_rows_ = 0u;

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
    /** The two compiled passes, in the order the producer's shader set lists them. */
    struct passes_t {
      ID3D11ComputeShader *begin = nullptr, *mask = nullptr;
    };

    /** The three compiled passes of a given mask, in the order its shader group lists them. */
    struct given_passes_t {
      ID3D11ComputeShader *observe = nullptr, *judge = nullptr, *matte = nullptr;
    };

    bool prepare(ID3D11Device *device, const passes_t &passes, std::string &error, bool export_alpha8 = false) {
      device_ = device;
      begin_ = passes.begin;
      if (!begin_) {
        error = "the text identity shader is missing";
        return false;
      }
      mask_ready_ = mask_.initialize(device, passes.mask, error, export_alpha8);
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = sizeof(observation_constants_t);
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (!raw_arguments(step_, step_bytes) ||
          FAILED(device_->CreateBuffer(&constants, nullptr, &constants_))) {
        error = "the text protection buffers could not be created";
        return false;
      }
      return true;
    }

    [[nodiscard]] bool ready() const {
      return begin_ && constants_;
    }

    /**
     * Takes the passes of a given mask and makes their buffers. A given mask is written into the
     * mask pass's own planes, so it needs that pass: where the mask cannot be made, no text is
     * protected, given or found.
     */
    bool prepare_given(const given_passes_t &passes) {
      if (!ready() || !mask_ready_ || !passes.observe || !passes.judge || !passes.matte) {
        return false;
      }
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = sizeof(given_mask_constants_t);
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (!structured(given_verdict_, 4u) || !structured(given_cells_, given_cell_words) ||
          FAILED(device_->CreateBuffer(&constants, nullptr, &given_constants_))) {
        given_constants_.Reset();
        return false;
      }
      given_observe_ = passes.observe;
      given_judge_ = passes.judge;
      given_matte_ = passes.matte;
      return true;
    }

    [[nodiscard]] bool given_ready() const {
      return given_matte_ && given_constants_;
    }

    /** The rows the matte was last made for by `observe_given`, while the planes still have them. */
    [[nodiscard]] std::optional<std::array<UINT, 2u>> given_rows(const UINT source_width) const {
      if (!given_made_ || mask_.width() != source_width || mask_.height() != given_rows_) {
        return std::nullopt;
      }
      return std::array<UINT, 2u> {given_top_, given_rows_};
    }

    /**
     * Makes the matte of a given mask for the frame being submitted: which stretches of the
     * text the picture shows, the matte and opacity of the rows, and the picture's copy under
     * them. With no coverage the matte is empty: the frame has a mask, and no text.
     * `dispatch` for the same frame then says `given` with the same rows. False when the
     * matte could not be made; the frame then has no mask.
     */
    bool observe_given(ID3D11DeviceContext *context, const given_t &g) {
      given_made_ = false;
      if (!given_ready() || !g.picture || !g.sampler || !g.band || g.rows == 0u ||
          (g.coverage ? g.text_end <= g.text_first : g.text_end != g.text_first) ||
          !mask_.resize(g.source_width, g.rows)) {
        return false;
      }
      const given_mask_constants_t values {
        .source = {g.source_width, g.source_height, g.source_left, g.source_top},
        .rows = {g.top, g.rows, g.text_first, g.text_end},
        .rect = {g.rect[0], g.rect[1], g.rect[2], g.rect[3]},
        .colour_mode = g.colour_mode,
        .sdr_white = g.sdr_white,
        .padding = {},
      };
      context->UpdateSubresource(given_constants_.Get(), 0u, nullptr, &values, 0u, 0u);
      const UINT zero[4] {};
      context->ClearUnorderedAccessViewUint(given_verdict_.uav.Get(), zero);
      if (g.coverage) {
        context->ClearUnorderedAccessViewUint(given_cells_.uav.Get(), zero);
      }
      ComPtr<ID3D11SamplerState> previous_sampler;
      context->CSGetSamplers(0u, 1u, &previous_sampler);
      {
        const compute_state_t restore(context);
        compute_state_t::unbind(context);
        context->CSSetConstantBuffers(0u, 1u, given_constants_.GetAddressOf());
        context->CSSetSamplers(0u, 1u, &g.sampler);
        const std::array<ID3D11ShaderResourceView *, 5u> inputs {g.picture, g.coverage, nullptr, nullptr, nullptr};
        context->CSSetShaderResources(0u, 5u, inputs.data());
        const std::array<ID3D11UnorderedAccessView *, 5u> outputs {
          given_verdict_.uav.Get(), given_cells_.uav.Get(), mask_.text_matte_output(), mask_.text_alpha8_output(), g.band
        };
        context->CSSetUnorderedAccessViews(0u, 5u, outputs.data(), nullptr);
        if (g.coverage) {
          context->CSSetShader(given_observe_.Get(), nullptr, 0u);
          context->Dispatch((g.source_width + 15u) / 16u, (g.rows + 15u) / 16u, 1u);
          // One group judges one block of columns; columns past the record are left to the whole text.
          context->CSSetShader(given_judge_.Get(), nullptr, 0u);
          context->Dispatch(
            std::min((g.source_width + layout::TEXT_GIVEN_BLOCK_COLUMNS - 1u) / layout::TEXT_GIVEN_BLOCK_COLUMNS, layout::TEXT_GIVEN_BLOCK_LIMIT),
            1u,
            1u
          );
        }
        // The matte reads the record only inside the text's rows, which an empty mask has none of.
        context->CSSetShader(given_matte_.Get(), nullptr, 0u);
        context->Dispatch((g.source_width + layout::TEXT_MASK_TILE - 1u) / layout::TEXT_MASK_TILE,
                          (g.rows + layout::TEXT_MASK_TILE - 1u) / layout::TEXT_MASK_TILE, 1u);
        compute_state_t::unbind(context);
      }
      context->CSSetSamplers(0u, 1u, previous_sampler.GetAddressOf());
      given_made_ = true;
      given_top_ = g.top;
      given_rows_ = g.rows;
      return true;
    }

    /** Borrow only within this submission, before another observation can reuse the planes. */
    ID3D11ShaderResourceView *given_matte() const {
      return given_made_ ? mask_.text_matte() : nullptr;
    }

    /** The mask pass has its shader and weights. */
    [[nodiscard]] bool mask_ready() const {
      return mask_ready_;
    }

    /** Queues the observation's protection. False when a resource it needs is missing. */
    bool dispatch(ID3D11DeviceContext *context, const frame_t &f) {
      if (!ready() || !f.root || !f.scene_state || !f.depth_health ||
          !f.depth_constants || !f.coordinate_constants || !f.identity) {
        return false;
      }
      // A given mask is usable when it was made for exactly these rows; the network's when its
      // pass and inputs are there.
      const bool mask = f.given ?
        given_made_ && f.band && given_top_ == f.given_top && given_rows_ == f.given_rows &&
          mask_.width() == f.source_width && mask_.height() == f.given_rows :
        mask_ready_ && f.band && f.maps && f.map_width != 0u && f.map_height != 0u && mask_.resize(f.source_width, f.band_height);
      const auto lo = [](std::uint64_t v) {
        return static_cast<UINT>(v);
      };
      const auto hi = [](std::uint64_t v) {
        return static_cast<UINT>(v >> 32u);
      };
      const observation_constants_t values {
        .field = {f.field_width, f.field_height, 0u, 0u},
        .source = {f.source_width, f.source_height, 0u, 0u},
        .frame = {lo(f.frame), hi(f.frame), lo(f.analysis_generation), hi(f.analysis_generation)},
        .content = {f.content[0], f.content[1], f.content[2], f.content[3]},
        .observation = {lo(f.observation_us), hi(f.observation_us), lo(f.token), hi(f.token)},
        .request = {f.postprocess_mode, f.expected_work, mask ? 1u : 0u, f.given ? layout::TEXT_SOURCE_GIVEN : layout::TEXT_SOURCE_NETWORK},
        .rows = {f.given ? f.given_top : 0u, f.given ? f.given_rows : 0u, 0u, 0u},
      };
      context->UpdateSubresource(constants_.Get(), 0u, nullptr, &values, 0u, 0u);
      {
        const compute_state_t restore(context);
        compute_state_t::unbind(context);
        ID3D11Buffer *const buffers[3] {f.depth_constants, f.coordinate_constants, constants_.Get()};
        context->CSSetConstantBuffers(0u, 3u, buffers);
        // The scene state names the depth a kept observation was made against.
        ID3D11ShaderResourceView *inputs[] {f.scene_state, f.depth_health, f.given ? given_verdict_.srv.Get() : nullptr, f.root};
        context->CSSetShaderResources(0u, 4u, inputs);
        ID3D11UnorderedAccessView *outputs[] {step_.uav.Get(), f.identity};
        context->CSSetUnorderedAccessViews(0u, 2u, outputs, nullptr);
        context->CSSetShader(begin_.Get(), nullptr, 0u);
        context->Dispatch(1u, 1u, 1u);
        compute_state_t::unbind(context);
      }
      // The mask restores the compute state itself. A given mask already has its matte.
      if (mask && !f.given) {
        mask_.resolve(context, f.maps, f.map_width, f.map_height, step_.data.Get(), step_mask_arguments);
      }
      dispatched_ = true;
      return true;
    }

    /** The matte of the last observation that published, once a mask was dispatched. */
    [[nodiscard]] views_t views() const {
      if (!dispatched_ || mask_.width() == 0u) {
        return {};
      }
      return {mask_.text_matte(), mask_.text_alpha8(), step_.data};
    }
  };
}  // namespace models::host_sbs_text_protection
