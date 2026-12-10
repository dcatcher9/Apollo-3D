/**
 * @file src/host_sbs_text_protection.h
 * @brief The subtitle protection of one completed observation: the text mask and its plane.
 *
 * There are no lines and no rectangles. The text mask network's maps and the band give one
 * matte for the whole band, its text and its corner logos together (`host_sbs_text_mask_gpu.h`);
 * every pixel of it is protected. The depth under those pixels gives the plane the text is held at
 * (`host_sbs_text_plane_cs.hlsl`). A mask the host is given instead, a text game's own text,
 * becomes the same matte for the rows its text is in when its frame is submitted
 * (`observe_given`, `host_sbs_text_given_mask_cs.hlsl`); everything after the matte is the
 * same. One `dispatch` queues all of it behind the completed root:
 *
 *   begin    reads the root: held, or the mask network ran for this observation, or not;
 *            and whether the observation's depth is its own or a kept one
 *   mask     the matte, when the network ran (a given mask already has its matte)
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
#include <bit>
#include <cstdint>
#include <d3d11.h>
#include <filesystem>
#include <optional>
#include <string>
#include <wrl/client.h>

namespace models::host_sbs_text_protection {
  using Microsoft::WRL::ComPtr;
  namespace layout = host_sbs_text_mask::layout;

  inline constexpr std::string_view weights_path = "models/text_mask_small_weights.bin";
  // The per-pixel weights that belong to the packaged mask network; another file is refused.
  inline constexpr std::string_view weights_sha256 = "2c30e59f460ad31646f53abcbe2e00358f27a6c6f985f4bd1051868c29025a26";

  // The step record begin writes: state and reason, then the groups of the mask and the count pass.
  inline constexpr UINT step_bytes = layout::TEXT_STEP_BYTES;
  inline constexpr UINT step_mask_arguments = layout::TEXT_STEP_MASK_ARGUMENTS;
  inline constexpr UINT step_count_arguments = layout::TEXT_STEP_COUNT_ARGUMENTS;
  inline constexpr UINT step_current = layout::TEXT_STEP_CURRENT;
  // Covered, invalid, one bucket per plane level and one above the last, for the text and for the
  // pixels only a logo protects, and how each compares with the previous observation's matte.
  inline constexpr UINT count_words = layout::TEXT_COUNT_WORDS;
  // The count pass keeps the previous matte one word a count group's row of 16 pixels (text in the
  // low half, logo in the high half).
  static_assert(layout::TEXT_COUNT_TILE == 16u);
  static_assert(layout::TEXT_LAST_MATTE_ROW_WORDS == (models::depth_coordinate_v2::text_band_max_extent + 15u) / 16u);
  static_assert(layout::TEXT_LAST_MATTE_WORDS == layout::TEXT_LAST_MATTE_ROW_WORDS * models::depth_coordinate_v2::text_band_max_extent);
  static_assert(layout::TEXT_COUNT_SAME == 209u && layout::TEXT_COUNT_FRESH == 210u && layout::TEXT_COUNT_KEPT == 211u);
  static_assert(layout::TEXT_COUNT_PREVIOUS + 1u == layout::TEXT_COUNT_LOGO);
  static_assert(layout::TEXT_COUNT_BUCKETS + 2u == layout::TEXT_COUNT_SAME);
  static_assert(layout::TEXT_COUNT_LOGO + 2u + layout::TEXT_COUNT_BUCKETS == layout::TEXT_COUNT_LOGO_SAME);
  static_assert(layout::TEXT_COUNT_LOGO_KEPT == layout::TEXT_COUNT_LOGO_SAME + 1u &&
                layout::TEXT_COUNT_LOGO_PREVIOUS == layout::TEXT_COUNT_LOGO_SAME + 2u &&
                layout::TEXT_COUNT_WORDS == layout::TEXT_COUNT_LOGO_SAME + 3u);
  static_assert(layout::TEXT_MATTE_TEXT == 1u && layout::TEXT_MATTE_LOGO == 2u);
  static_assert(layout::TEXT_LAST_MATTE_KEY == layout::TEXT_LAST_MATTE_WORDS);
  static_assert(layout::TEXT_LAST_MATTE_BUFFER_WORDS == layout::TEXT_LAST_MATTE_WORDS + 4u);

  /** What one dispatch reads of the estimator's completed observation. */
  struct frame_t {
    UINT source_width = 0u, source_height = 0u;  // the analysed picture
    UINT band_height = 0u;  // the rows the mask is of: all, or a given mask's
    UINT field_width = 0u, field_height = 0u;
    std::array<UINT, 4u> content {};  // the picture's cells in the field, half open
    std::uint64_t frame = 0u, analysis_generation = 0u, observation_us = 0u, token = 0u;
    UINT postprocess_mode = 0u, expected_work = 0u;
    bool input_domain_reset = false;
    // The mask is a given one, made for these rows of the analysed picture by `observe_given`
    // when the frame was submitted. Then `band_height` and `maps` are not read.
    bool given = false;
    UINT given_top = 0u, given_rows = 0u;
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
    ComPtr<ID3D11ComputeShader> begin_, count_, resolve_;
    ComPtr<ID3D11ComputeShader> given_observe_, given_judge_, given_matte_;
    host_sbs_text_mask::pass_t mask_;
    buffer_t step_, counts_, last_matte_, given_verdict_, given_cells_;
    ComPtr<ID3D11Buffer> constants_, given_constants_;
    bool mask_ready_ = false;
    bool dispatched_ = false;
    bool last_matte_clear_ = false;  // the previous matte starts empty: the first text is a new line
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
    /** The four compiled passes, in the order the producer's shader set lists them. */
    struct passes_t {
      ID3D11ComputeShader *begin = nullptr, *mask = nullptr, *count = nullptr, *resolve = nullptr;
    };

    /** The three compiled passes of a given mask, in the order its shader group lists them. */
    struct given_passes_t {
      ID3D11ComputeShader *observe = nullptr, *judge = nullptr, *matte = nullptr;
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
      constants.ByteWidth = 112u;
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (!raw_arguments(step_, step_bytes) || !structured(counts_, count_words) ||
          !structured(last_matte_, layout::TEXT_LAST_MATTE_BUFFER_WORDS) ||
          FAILED(device_->CreateBuffer(&constants, nullptr, &constants_))) {
        error = "the text protection buffers could not be created";
        return false;
      }
      last_matte_clear_ = false;  // a new record: cleared before its first use
      return true;
    }

    [[nodiscard]] bool ready() const {
      return resolve_ && constants_;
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
      constants.ByteWidth = 64u;
      constants.Usage = D3D11_USAGE_DEFAULT;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (!structured(given_verdict_, 3u) || !structured(given_cells_, given_cell_words) ||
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
      const std::array<UINT, 16u> values {
        g.source_width, g.source_height, g.source_left, g.source_top,
        g.top, g.rows, g.text_first, g.text_end,
        std::bit_cast<UINT>(g.rect[0]), std::bit_cast<UINT>(g.rect[1]), std::bit_cast<UINT>(g.rect[2]), std::bit_cast<UINT>(g.rect[3]),
        g.colour_mode, std::bit_cast<UINT>(g.sdr_white), 0u, 0u
      };
      context->UpdateSubresource(given_constants_.Get(), 0u, nullptr, values.data(), 0u, 0u);
      if (g.coverage) {
        const UINT zero[4] {};
        context->ClearUnorderedAccessViewUint(given_verdict_.uav.Get(), zero);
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
      // A given mask is usable when it was made for exactly these rows; the network's when its
      // pass and inputs are there.
      const bool mask = f.given ?
        given_made_ && f.band && given_top_ == f.given_top && given_rows_ == f.given_rows &&
          mask_.width() == f.source_width && mask_.height() == f.given_rows :
        mask_ready_ && f.band && f.maps && mask_.resize(f.source_width, f.band_height);
      const auto lo = [](std::uint64_t v) {
        return static_cast<UINT>(v);
      };
      const auto hi = [](std::uint64_t v) {
        return static_cast<UINT>(v >> 32u);
      };
      const std::array<UINT, 28u> values {
        f.field_width, f.field_height, 0u, 0u,
        f.source_width, f.source_height, 0u, f.input_domain_reset ? 1u : 0u,
        lo(f.frame), hi(f.frame), lo(f.analysis_generation), hi(f.analysis_generation),
        f.content[0], f.content[1], f.content[2], f.content[3],
        lo(f.observation_us), hi(f.observation_us), lo(f.token), hi(f.token),
        f.postprocess_mode, f.expected_work, mask ? 1u : 0u, f.given ? layout::TEXT_SOURCE_GIVEN : layout::TEXT_SOURCE_NETWORK,
        f.given ? f.given_top : 0u, f.given ? f.given_rows : 0u, 0u, 0u
      };
      context->UpdateSubresource(constants_.Get(), 0u, nullptr, values.data(), 0u, 0u);
      if (!last_matte_clear_) {
        const UINT zero[4] {};
        context->ClearUnorderedAccessViewUint(last_matte_.uav.Get(), zero);
        last_matte_clear_ = true;
      }
      {
        const compute_state_t restore(context);
        compute_state_t::unbind(context);
        ID3D11Buffer *const buffers[3] {f.depth_constants, f.coordinate_constants, constants_.Get()};
        context->CSSetConstantBuffers(0u, 3u, buffers);
        // The scene state names the depth a kept observation was made against.
        const std::array<ID3D11ShaderResourceView *, 5u> begin_inputs {f.scene_state, nullptr, nullptr, nullptr, f.root};
        context->CSSetShaderResources(0u, 5u, begin_inputs.data());
        // Begin also keeps the band the previous matte is of.
        const std::array<ID3D11UnorderedAccessView *, 6u> begin_outputs {step_.uav.Get(), counts_.uav.Get(), nullptr, f.identity, nullptr, last_matte_.uav.Get()};
        context->CSSetUnorderedAccessViews(0u, 6u, begin_outputs.data(), nullptr);
        context->CSSetShader(begin_.Get(), nullptr, 0u);
        context->Dispatch(1u, 1u, 1u);
        compute_state_t::unbind(context);
      }
      // The mask restores the compute state itself. A given mask already has its matte.
      if (mask && !f.given) {
        mask_.resolve(context, f.maps, f.band, step_.data.Get(), step_mask_arguments);
      }
      {
        const compute_state_t restore(context);
        compute_state_t::unbind(context);
        ID3D11Buffer *const buffers[3] {f.depth_constants, f.coordinate_constants, constants_.Get()};
        context->CSSetConstantBuffers(0u, 3u, buffers);
        if (mask) {
          const std::array<ID3D11ShaderResourceView *, 5u> count_inputs {nullptr, nullptr, f.base_field, mask_.text_matte(), nullptr};
          context->CSSetShaderResources(0u, 5u, count_inputs.data());
          // The count pass also keeps this matte, for the next observation to tell a new line by.
          const std::array<ID3D11UnorderedAccessView *, 6u> count_outputs {nullptr, counts_.uav.Get(), nullptr, nullptr, nullptr, last_matte_.uav.Get()};
          context->CSSetUnorderedAccessViews(0u, 6u, count_outputs.data(), nullptr);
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
      if (!dispatched_ || mask_.width() == 0u) {
        return {};
      }
      return {mask_.text_matte(), mask_.text_alpha8(), step_.data};
    }
  };
}  // namespace models::host_sbs_text_protection
