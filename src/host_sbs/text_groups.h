/**
 * @file src/host_sbs/text_groups.h
 * @brief Subtitles, titles and logos: each text one flat piece of the picture's own letters, laid
 *        over the finished scene by the ordinary draw.
 *
 * The scene is not changed by a text. For every picture the passes find the texts in its mask,
 * read which depth the scene has under each, compare them with the texts of a moment ago, and write
 * what include/host_sbs_letters.hlsl looks up. All of it stays on the GPU, nothing is read back.
 *
 *   rows, seed, link, flatten, filter       which letters belong to one text
 *   collect, histogram, quantiles, order    the scene under each text, and the text's number
 *   begin, compare, decide, settle, remember  its depth and place over time
 *   list, wipe, edge, fill                  the letters' soft edge, what is behind them, who sees them
 */
#pragma once

#include "compute_state_guard.h"
#include "eye_field.h"
#include "resolution.h"
#include "shader_cache.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>

namespace models::host_sbs_text_groups {
  using Microsoft::WRL::ComPtr;

  // Count distinct covered depth texels after connectivity, independent of
  // source resolution, bounding-box whitespace and repeated pixel samples.
  inline constexpr UINT minimum_depth_cells = 128u;

  /**
   * The texts of the last picture on blocks of 4 x 4 depth cells. For a cell d the block is d / 4
   * and its bit 4 * (d.y % 4) + d.x % 4; the text is groups[block] if coverage[block] has that bit.
   * Borrowed until the next dispatch.
   */
  struct view_t {
    ID3D11ShaderResourceView *groups {};
    ID3D11ShaderResourceView *coverage {};
    UINT columns {}, rows {};
  };

  /** The picture that is about to be drawn. */
  struct draw_t {
    std::array<ID3D11ShaderResourceView *, 6> inputs;  ///< t0..t5: source, Base, state, matte, band, identity
    ID3D11Buffer *geometry, *subtitle;  ///< b2, b3
    ID3D11SamplerState *sampler;  ///< s0
    std::uint64_t clock_us;  ///< when the observation was made that the mask belongs to
    std::uint32_t colour_mode;  ///< models::input_color_space of the source
  };

  class pass_t {
  public:
    using program_loader_t = std::function<ComPtr<ID3D11ComputeShader>(const host_sbs_shader_cache::shader_spec &)>;

    /** Loads the programs, only from the shader sources this program was built with. */
    bool initialize(ID3D11Device *device, const std::filesystem::path &root) {
      namespace cache = host_sbs_shader_cache;
      const auto sources = cache::snapshot_sources(root, programs);
      if (!device || !sources) {
        return false;
      }
      closure_ = cache::source_closure_sha256(sources);
      return closure_ == cache::text_group_planes_source_closure_sha256 && create(device, [&](const cache::shader_spec &spec) {
               ComPtr<ID3D11ComputeShader> shader;
               if (const auto code = cache::get(sources, spec)) {
                 device->CreateComputeShader(code->data(), code->size(), nullptr, &shader);
               }
               return shader;
             });
    }

    /** Takes the programs from the caller. */
    bool create(ID3D11Device *device, const program_loader_t &load) {
      if (!device || layout_) {
        return false;
      }
      for (std::size_t i = 0; i < programs.size(); ++i) {
        if (!(shaders_[i] = load(programs[i]))) {
          return false;
        }
      }
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = sizeof(layout_constants_t);
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &layout_));
    }

    const std::string &closure() const {
      return closure_;
    }

    /** t8..t11 of the draw: LetterMap, LetterInk, LetterBehind, LetterShift of the last dispatch. */
    std::array<ID3D11ShaderResourceView *, 4> letters() const {
      return {planes_.map.srv.Get(), planes_.ink.srv.Get(), planes_.behind.srv.Get(), planes_.shifts.srv.Get()};
    }

    /**
     * Prepares the letters of one picture. Every call is one step in the memory of its texts.
     *
     * Without `draw` only the grouping runs, on the matte exactly as given. That form has no
     * converter caller; the grouping rules are tested through it, apart from depth and colour
     * (HostSbsTextMaskGpuTest.GroupsFollowInkAcrossSpacesAndRowsWithoutFillingTheGaps).
     */
    view_t dispatch(ID3D11DeviceContext *context, ID3D11ShaderResourceView *matte, UINT width, UINT height,
                    depth_tensor_shape_t field, depth_tensor_content_rect_t content, const draw_t *draw = nullptr) {
      if (!context || !layout_ || !matte || !subtitle_analysis_field_valid(width, height, field, content) ||
          width > depth_coordinate_v2::text_band_max_extent || height > depth_coordinate_v2::text_band_max_extent) {
        return {};
      }
      // The scene is flat without the two fields that the renderer looks it up through.
      const auto fields = host_sbs_eye_field::companions(draw ? draw->inputs[1] : nullptr);
      if (draw && !fields) {
        return {};
      }
      const extent_t extent {width, height, field, draw && draw->colour_mode != 0u};
      if (planes_.extent != extent) {
        planes_t next;
        if (!next.create(context, extent)) {
          return {};
        }
        planes_ = std::move(next);
      }

      auto constants = planes_.layout;
      const std::uint64_t clock = draw ? draw->clock_us : 0u;
      constants.origin[0] = content.left;
      constants.origin[1] = content.top;
      constants.extent[0] = content.width();
      constants.extent[1] = content.height();
      constants.clock[0] = UINT(clock);
      constants.clock[1] = UINT(clock >> 32u);
      context->UpdateSubresource(layout_.Get(), 0u, nullptr, &constants, 0u, 0u);
      const auto groups_of = [](UINT count, UINT each) {
        return (count + each - 1u) / each;
      };
      // Both lists start empty: the passes before them say how much there is to do. Blocks,
      // neighbourhoods, then tiles of the picture, of the memory and of the letter map.
      const UINT blocks_down = constants.blocks[1];
      const UINT tiles[15] {0u, groups_of(blocks_down, 16u), 1u, 0u, groups_of(blocks_down, 32u), 1u, 0u, 1u, 1u, 0u, 1u, 1u, 0u, 1u, 1u};
      context->UpdateSubresource(planes_.tile_sizes.buffer.Get(), 0u, nullptr, tiles, 0u, 0u);
      // Texts, chunks of keys, and the number of keys.
      const UINT texts[7] {0u, 1u, 1u, 0u, 1u, 1u, 0u};
      context->UpdateSubresource(planes_.text_sizes.buffer.Get(), 0u, nullptr, texts, 0u, 0u);

      using guard_t = host_sbs_compute_state::guard_t<16u, 8u, 4u>;
      const guard_t restore(context);
      guard_t::unbind(context);
      const auto output = [&](UINT slot, const auto &target) {
        context->CSSetUnorderedAccessViews(slot, 1u, target.uav.GetAddressOf(), nullptr);
      };
      const auto run = [&](stage_e stage, UINT groups) {
        context->CSSetShader(shaders_[stage].Get(), nullptr, 0u);
        context->Dispatch(groups, 1u, 1u);
      };
      const auto run_each = [&](stage_e stage, const words_t &sizes, UINT triple) {
        context->CSSetShader(shaders_[stage].Get(), nullptr, 0u);
        context->DispatchIndirect(sizes.buffer.Get(), 12u * triple);
      };
      // A list of sizes cannot be written while a dispatch reads it.
      const auto sizes_written = [&](const words_t *sizes) {
        ID3D11UnorderedAccessView *view = sizes ? sizes->uav.Get() : nullptr;
        context->CSSetUnorderedAccessViews(3u, 1u, &view, nullptr);
      };

      context->CSSetConstantBuffers(0u, 1u, layout_.GetAddressOf());
      context->CSSetShaderResources(3u, 1u, &matte);
      output(0u, planes_.components);
      output(1u, planes_.groups);
      output(2u, planes_.coverage);
      output(4u, planes_.store);
      output(5u, planes_.table);
      // A picture without text leaves no group of an earlier one.
      constexpr UINT zero[4] {};
      context->ClearUnorderedAccessViewUint(planes_.groups.uav.Get(), zero);
      context->ClearUnorderedAccessViewUint(planes_.coverage.uav.Get(), zero);

      ComPtr<ID3D11SamplerState> previous_sampler;
      if (draw) {
        context->CSGetSamplers(0u, 1u, &previous_sampler);
        context->CSSetSamplers(0u, 1u, &draw->sampler);
        ID3D11Buffer *buffers[] {draw->geometry, draw->subtitle};
        context->CSSetConstantBuffers(2u, 2u, buffers);
        context->CSSetShaderResources(0u, UINT(draw->inputs.size()), draw->inputs.data());
        context->CSSetShaderResources(host_sbs_eye_field::rows_pixel_slot, 1u, fields.rows.GetAddressOf());
        context->CSSetShaderResources(host_sbs_eye_field::eyes_pixel_slot, 1u, fields.eyes.GetAddressOf());
        run(begin, 1u);
      }
      sizes_written(&planes_.tile_sizes);
      run(draw ? rows : rows_unchecked, height);
      sizes_written(nullptr);
      run_each(seed, planes_.tile_sizes, 0u);
      run_each(link, planes_.tile_sizes, 1u);
      run_each(flatten, planes_.tile_sizes, 1u);
      sizes_written(&planes_.text_sizes);
      run_each(filter, planes_.tile_sizes, 1u);
      sizes_written(nullptr);
      if (draw) {
        run_each(collect, planes_.tile_sizes, 0u);
        for (unsigned digit = 0u; digit < sizeof(float); ++digit) {
          run_each(histogram, planes_.text_sizes, 1u);
          run_each(quantiles, planes_.text_sizes, 0u);
        }
        run_each(order, planes_.text_sizes, 0u);
        sizes_written(&planes_.tile_sizes);
        run(list, groups_of(planes_.most_tiles, 64u));
        sizes_written(nullptr);
        output(6u, planes_.memory);
        output(7u, planes_.shifts);
        run_each(compare, planes_.tile_sizes, 3u);
        run_each(decide, planes_.text_sizes, 0u);
        run(settle, 1u);
        run_each(remember, planes_.tile_sizes, 3u);
        output(6u, planes_.map);
        output(7u, planes_.ink);
        context->CSSetShaderResources(11u, 1u, planes_.shifts.srv.GetAddressOf());
        run_each(wipe, planes_.tile_sizes, 4u);
        run_each(edge, planes_.tile_sizes, 2u);
        output(7u, planes_.behind);
        run_each(extent.linear ? fill_linear : fill, planes_.tile_sizes, 2u);
        context->CSSetSamplers(0u, 1u, previous_sampler.GetAddressOf());
      }
      return {planes_.groups.srv.Get(), planes_.coverage.srv.Get(), constants.blocks[0], constants.blocks[1]};
    }

  private:
    static constexpr auto &programs = host_sbs_shader_cache::text_group_planes_specs;
    enum stage_e : unsigned {
      begin,
      rows,
      rows_unchecked,
      seed,
      link,
      flatten,
      filter,
      collect,
      histogram,
      quantiles,
      order,
      list,
      compare,
      decide,
      settle,
      remember,
      wipe,
      edge,
      fill,
      fill_linear,
      stage_count
    };
    static_assert(programs.size() == stage_count);

    /** Mirrors cbuffer Layout in include/host_sbs_text_groups_common.hlsl. */
    struct alignas(16) layout_constants_t {
      UINT picture[2];
      UINT blocks[2];
      UINT origin[2];
      UINT extent[2];
      UINT clock[2];
      UINT minimum_depth_cells;
      UINT holes_at;
      UINT blocks_at;
      UINT texts_at;
      UINT order_at;
      UINT keys_at;
      UINT chunks_at;
      UINT tiles_at;
      UINT memory_tiles_at;
      UINT map_tiles_at;
    };
    static_assert(sizeof(layout_constants_t) == 80u);

    /** What the planes were made for. */
    struct extent_t {
      UINT width = 0, height = 0;
      depth_tensor_shape_t field {};
      bool linear = false;  ///< the source has linear light, not display codes

      constexpr bool operator==(const extent_t &) const = default;
    };

    struct words_t {
      ComPtr<ID3D11Buffer> buffer;
      ComPtr<ID3D11UnorderedAccessView> uav;
      ComPtr<ID3D11ShaderResourceView> srv;
    };

    struct image_t {
      ComPtr<ID3D11UnorderedAccessView> uav;
      ComPtr<ID3D11ShaderResourceView> srv;
    };

    /** Everything whose size follows the picture, together with the memory of its texts. */
    struct planes_t {
      extent_t extent {};
      layout_constants_t layout {};
      UINT most_tiles = 0;  ///< of the picture, of the memory or of the letter map
      image_t components, groups, coverage, map, ink, behind, memory;
      words_t store, table, tile_sizes, text_sizes, shifts;

      bool create(ID3D11DeviceContext *context, const extent_t &wanted) {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        extent = wanted;
        const auto [width, height, field, linear] = wanted;
        const auto parts = [](UINT count, UINT each) {
          return (count + each - 1u) / each;
        };
        layout.picture[0] = width;
        layout.picture[1] = height;
        layout.blocks[0] = parts(UINT(field.width), 4u);
        layout.blocks[1] = parts(UINT(field.height), 4u);
        layout.minimum_depth_cells = minimum_depth_cells;
        const UINT most_texts = UINT(field.width * field.height) / minimum_depth_cells;
        // The same sizes as in the shaders' common header: a block has 4 words, a text 17, a chunk
        // of 4096 keys 513. Every tile has a state and a place in its list.
        const UINT point = std::max(1u, (height + 270u) / 540u);
        const UINT map_width = parts(width, 2u), map_height = 2u * parts(height, 2u);
        const UINT memory_width = parts(width, point), memory_height = parts(height, point);
        const UINT tiles = parts(width, 32u) * parts(height, 32u);
        const UINT memory_tiles = parts(memory_width, 16u) * parts(memory_height, 16u);
        const UINT map_tiles = parts(map_width, 32u) * parts(map_height, 32u);
        most_tiles = std::max({tiles, memory_tiles, map_tiles});
        const UINT pixel_words = parts(width, 32u) * height;
        UINT words = pixel_words;
        const auto take = [&words](UINT count) {
          return std::exchange(words, words + count);
        };
        layout.holes_at = take(pixel_words);
        layout.blocks_at = take(4u * layout.blocks[0] * layout.blocks[1]);
        layout.texts_at = take(17u * most_texts);
        layout.order_at = take(most_texts);
        layout.keys_at = take(width * height);
        layout.chunks_at = take(513u * (most_texts + width * height / 4096u));
        layout.tiles_at = take(2u * tiles);
        layout.memory_tiles_at = take(2u * memory_tiles);
        layout.map_tiles_at = take(2u * map_tiles);
        // 17 words for the step, 12 for each of 255 texts now and before, their fates and points,
        // and two counts for every pair of them.
        constexpr UINT table_texts = 255u;
        constexpr UINT table_words = 17u + 2u * 12u * table_texts + 2u * table_texts + 2u * table_texts * table_texts;

        const auto image = [&](image_t &out, UINT columns, UINT lines, DXGI_FORMAT format) {
          D3D11_TEXTURE2D_DESC desc {};
          desc.Width = columns;
          desc.Height = lines;
          desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1u;
          desc.Format = format;
          desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
          ComPtr<ID3D11Texture2D> texture;
          if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)) ||
              FAILED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &out.uav)) ||
              FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &out.srv))) {
            return false;
          }
          clear(context, out.uav.Get(), format != DXGI_FORMAT_R32_UINT);
          return true;
        };
        const auto buffer = [&](words_t &out, UINT count, bool sizes) {
          D3D11_BUFFER_DESC desc {};
          desc.ByteWidth = 4u * count;
          desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
          desc.MiscFlags = sizes ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS : 0u;
          D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
          view.Format = sizes ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32_UINT;
          view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
          view.Buffer.NumElements = count;
          view.Buffer.Flags = sizes ? D3D11_BUFFER_UAV_FLAG_RAW : 0u;
          if (FAILED(device->CreateBuffer(&desc, nullptr, &out.buffer)) ||
              FAILED(device->CreateUnorderedAccessView(out.buffer.Get(), &view, &out.uav))) {
            return false;
          }
          clear(context, out.uav.Get(), false);
          return true;
        };
        D3D11_BUFFER_DESC shift_desc {};
        shift_desc.ByteWidth = 16u * most_texts;
        shift_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        shift_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        shift_desc.StructureByteStride = 16u;
        // A parent and a count of covered cells per neighbourhood of 2 x 2 blocks.
        return image(components, 2u * parts(layout.blocks[0], 2u), parts(layout.blocks[1], 2u), DXGI_FORMAT_R32_UINT) &&
               image(groups, layout.blocks[0], layout.blocks[1], DXGI_FORMAT_R32_UINT) &&
               image(coverage, layout.blocks[0], layout.blocks[1], DXGI_FORMAT_R32_UINT) &&
               image(map, map_width, map_height, DXGI_FORMAT_R32_UINT) &&
               image(ink, width, height, DXGI_FORMAT_R8_UNORM) &&
               image(behind, width, height, linear ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM) &&
               image(memory, memory_width, memory_height, DXGI_FORMAT_R32_UINT) &&
               buffer(store, words, false) && buffer(table, table_words, false) &&
               buffer(tile_sizes, 15u, true) && buffer(text_sizes, 7u, true) &&
               SUCCEEDED(device->CreateBuffer(&shift_desc, nullptr, &shifts.buffer)) &&
               SUCCEEDED(device->CreateUnorderedAccessView(shifts.buffer.Get(), nullptr, &shifts.uav)) &&
               SUCCEEDED(device->CreateShaderResourceView(shifts.buffer.Get(), nullptr, &shifts.srv));
      }

    private:
      static void clear(ID3D11DeviceContext *context, ID3D11UnorderedAccessView *view, bool numbers) {
        constexpr UINT words[4] {};
        constexpr float values[4] {};
        if (numbers) {
          context->ClearUnorderedAccessViewFloat(view, values);
        } else {
          context->ClearUnorderedAccessViewUint(view, words);
        }
      }
    };

    planes_t planes_;
    std::array<ComPtr<ID3D11ComputeShader>, stage_count> shaders_;
    ComPtr<ID3D11Buffer> layout_;
    std::string closure_;
  };
}  // namespace models::host_sbs_text_groups
