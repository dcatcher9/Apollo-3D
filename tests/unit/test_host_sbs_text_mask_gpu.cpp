/**
 * @file tests/unit/test_host_sbs_text_mask_gpu.cpp
 * @brief The text mask model's band preprocess and native pass.
 */
#include <gtest/gtest.h>

#include "src/host_sbs/resolution.h"
#include "src/host_sbs/shader_cache.h"
#include "src/host_sbs/text_groups.h"
#include "src/host_sbs/text_mask_gpu.h"
#include "src/model_manager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <d3d11.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace text_mask = models::host_sbs_text_mask;

  template<class T>
  std::vector<T> read_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    std::vector<T> out;
    if (!in) {
      return out;
    }
    const auto bytes = static_cast<std::size_t>(in.tellg());
    out.resize(bytes / sizeof(T));
    in.seekg(0);
    in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size() * sizeof(T)));
    return out;
  }

  class HostSbsTextMaskGpuTest: public testing::Test {
  protected:
    void SetUp() override {
      constexpr D3D_FEATURE_LEVEL levels[] {D3D_FEATURE_LEVEL_11_0};
      D3D_FEATURE_LEVEL actual {};
      ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, levels, 1u, D3D11_SDK_VERSION, &device_, &actual, &context_)));
    }

    // The pass as the producer's shader set names it, compiled for this device.
    ComPtr<ID3D11ComputeShader> mask_shader() {
      namespace cache = models::host_sbs_shader_cache;
      const std::array specs {cache::host_sbs_text_mask_resolve};
      const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, specs);
      const auto code = sources ? cache::get(sources, cache::host_sbs_text_mask_resolve) : nullptr;
      ComPtr<ID3D11ComputeShader> shader;
      if (code && !code->empty()) {
        device_->CreateComputeShader(code->data(), code->size(), nullptr, &shader);
      }
      return shader;
    }

    bool picture(std::uint32_t width, std::uint32_t height, const std::vector<float> &rgba, ComPtr<ID3D11ShaderResourceView> &srv) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
      desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      D3D11_SUBRESOURCE_DATA data {};
      data.pSysMem = rgba.data();
      data.SysMemPitch = width * 16u;
      ComPtr<ID3D11Texture2D> texture;
      return SUCCEEDED(device_->CreateTexture2D(&desc, &data, &texture)) && SUCCEEDED(device_->CreateShaderResourceView(texture.Get(), nullptr, &srv));
    }

    // A structured buffer of floats: the network's output.
    bool floats(std::size_t count, const float *initial, ComPtr<ID3D11Buffer> &out, ComPtr<ID3D11ShaderResourceView> &srv) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(count * sizeof(float));
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = sizeof(float);
      D3D11_SUBRESOURCE_DATA data {};
      data.pSysMem = initial;
      return SUCCEEDED(device_->CreateBuffer(&desc, &data, &out)) && SUCCEEDED(device_->CreateShaderResourceView(out.Get(), nullptr, &srv));
    }

    // The texels of a texture, row after row, each of `texel_elements` values of type T.
    template<class T>
    std::vector<T> texels(ID3D11Texture2D *source, std::uint32_t texel_elements) {
      D3D11_TEXTURE2D_DESC desc {};
      source->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      std::vector<T> out;
      if (FAILED(device_->CreateTexture2D(&desc, nullptr, &staging))) {
        return out;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return out;
      }
      const std::size_t row = static_cast<std::size_t>(desc.Width) * texel_elements;
      out.resize(row * desc.Height);
      for (std::uint32_t y = 0u; y < desc.Height; ++y) {
        std::copy_n(reinterpret_cast<const T *>(static_cast<const std::uint8_t *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch), row, out.data() + static_cast<std::size_t>(y) * row);
      }
      context_->Unmap(staging.Get(), 0u);
      return out;
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
  };

  TEST_F(HostSbsTextMaskGpuTest, GroupsFollowInkAcrossSpacesAndRowsWithoutFillingTheGaps) {
    models::host_sbs_text_groups::pass_t pass;
    ASSERT_TRUE(pass.initialize(device_.Get(), SUNSHINE_SHADERS_DIR));
    const auto check = [&](UINT width, UINT height, models::depth_tensor_shape_t field,
                           models::depth_tensor_content_rect_t content) {
      std::vector<UINT> matte(width * height);
      const UINT scale = width >= 3080u ? 2u : 1u;
      const bool exact_cells = width == 1540u * scale;
      const auto rect = [&](UINT x, UINT y, UINT w, UINT h, UINT kind = 1u) {
        for (UINT row = y * scale; row < (y + h) * scale; ++row) {
          std::fill_n(matte.begin() + row * width + x * scale, w * scale, kind);
        }
      };
      // Two independently positioned corner labels, a title, and well below it a
      // bilingual caption with detached punctuation and a short decoration.
      rect(8, 4, 24, 12);
      rect(34, 16, 1, 1);
      rect(76, 88, 5, 2, 2u);
      rect(284, 4, 22, 13);
      rect(110, 65, 38, 27);
      rect(183, 65, 30, 27);
      rect(90, 204, 42, 20);
      rect(151, 204, 50, 20);
      rect(205, 220, 3, 4);
      rect(104, 231, 90, 13);
      rect(116, 247, 64, 2, 2u);
      // The first group is one depth cell below the cutoff. The second
      // touches the last (partial neighbourhood) cell and meets it exactly.
      // Run both at 1:1 and at four source pixels per depth cell.
      if (exact_cells) {
        rect(512, 512, 16, 8);
        rect(527, 519, 1, 1, 0u);
        rect(1524, 860, 16, 8);
      } else {
        matte.back() = 1u;
      }
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
      desc.Format = DXGI_FORMAT_R32_UINT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      ComPtr<ID3D11Texture2D> surface;
      ComPtr<ID3D11ShaderResourceView> input;
      ASSERT_TRUE(SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &surface)));
      ASSERT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(surface.Get(), nullptr, &input)));
      std::vector<UINT> last;
      for (int iteration = 0; iteration < 3; ++iteration) {
        if (iteration == 2) {
          std::fill(matte.begin(), matte.end(), 0u);
        }
        context_->UpdateSubresource(surface.Get(), 0, nullptr, matte.data(), width * sizeof(UINT), 0);
        const auto grid = pass.dispatch(context_.Get(), input.Get(), width, height, field, content);
        ASSERT_TRUE(grid.groups);
        ASSERT_TRUE(grid.coverage);
        EXPECT_EQ(grid.columns, (field.width + 3u) / 4u);
        EXPECT_EQ(grid.rows, (field.height + 3u) / 4u);
        ComPtr<ID3D11Resource> resource;
        ComPtr<ID3D11Texture2D> labels;
        grid.groups->GetResource(&resource);
        ASSERT_TRUE(SUCCEEDED(resource.As(&labels)));
        const auto ids = texels<UINT>(labels.Get(), 1);
        ASSERT_EQ(ids.size(), grid.columns * grid.rows);
        grid.coverage->GetResource(resource.ReleaseAndGetAddressOf());
        ASSERT_TRUE(SUCCEEDED(resource.As(&labels)));
        const auto bits = texels<UINT>(labels.Get(), 1);
        ASSERT_EQ(bits.size(), ids.size());
        if (iteration == 2) {
          EXPECT_TRUE(std::all_of(ids.begin(), ids.end(), [](UINT v) { return v == 0u; }));
          EXPECT_TRUE(bits == ids);
          continue;
        }
        if (iteration == 1) {
          EXPECT_TRUE(ids == last);
        }
        last = ids;
        const auto cell = [&](UINT x, UINT y) {
          const UINT dx = content.left + (2 * x + 1) * content.width() / (2 * width);
          const UINT dy = content.top + (2 * y + 1) * content.height() / (2 * height);
          return std::pair {(dy / 4) * grid.columns + dx / 4, 1u << ((dy % 4) * 4 + dx % 4)};
        };
        const auto at = [&](UINT x, UINT y) { return ids[cell(x * scale, y * scale).first]; };
        std::vector<UINT> occupied(ids.size());
        for (UINT y = 0; y < height; ++y) {
          for (UINT x = 0; x < width; ++x) {
            if (matte[y * width + x]) {
              const auto [index, bit] = cell(x, y);
              const bool tiny = exact_cells ?
                (x / scale >= 512 && x / scale < 528 && y / scale >= 512 && y / scale < 520) :
                (x == width - 1 && y == height - 1);
              if (tiny) {
                ASSERT_EQ(ids[index], 0u);
              } else {
                ASSERT_NE(ids[index], 0u);
                occupied[index] |= bit;
              }
            }
          }
        }
        EXPECT_TRUE(occupied == bits);
        for (std::size_t i = 0; i < ids.size(); ++i) {
          ASSERT_EQ(ids[i] != 0u, bits[i] != 0u);
        }
        EXPECT_EQ(at(8, 4), at(34, 16));
        EXPECT_EQ(at(76, 88), at(110, 65));
        EXPECT_EQ(at(110, 65), at(183, 65));
        EXPECT_EQ(at(90, 204), at(205, 220));
        EXPECT_EQ(at(90, 204), at(104, 231));
        EXPECT_EQ(at(90, 204), at(116, 247));
        EXPECT_EQ(at(142, 211), 0u);
        const auto corner = ids[cell(width - 1, height - 1).first];
        EXPECT_EQ(corner != 0u, exact_cells);
        std::array distinct {at(8, 4), at(284, 4), at(110, 65), at(90, 204), corner};
        std::sort(distinct.begin(), distinct.end());
        EXPECT_EQ(std::adjacent_find(distinct.begin(), distinct.end()), distinct.end());
      }
    };
    ASSERT_NO_FATAL_FAILURE(check(641, 361, {1540, 868}, {0, 0, 1282, 722}));
    ASSERT_NO_FATAL_FAILURE(check(641, 361, {1540, 868}, {126, 72, 1408, 794}));
    ASSERT_NO_FATAL_FAILURE(check(385, 769, {868, 1540}, {0, 0, 770, 1538}));
    ASSERT_NO_FATAL_FAILURE(check(1540, 868, {1540, 868}, {0, 0, 1540, 868}));
    ASSERT_NO_FATAL_FAILURE(check(3080, 1736, {1540, 868}, {0, 0, 1540, 868}));
    ASSERT_NO_FATAL_FAILURE(check(1920, 1080, {1540, 868}, {0, 0, 1540, 868}));
    ASSERT_NO_FATAL_FAILURE(check(3840, 2160, {1540, 868}, {0, 0, 1540, 868}));
  }

  // The network's picture of a picture is the trained shape nearest its own, as elements.net_size
  // chooses it in training and scoring.
  TEST(HostSbsTextMaskShapeTest, APictureIsReadAtTheTrainedShapeNearestItsOwn) {
    using shape = models::text_mask_shape_t;
    EXPECT_EQ(models::text_mask_shape_for(1920u, 1080u), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(3840u, 2160u), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(2560u, 1600u), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(1440u, 1080u), (shape {832, 608}));
    EXPECT_EQ(models::text_mask_shape_for(1080u, 1080u), (shape {704, 704}));
    EXPECT_EQ(models::text_mask_shape_for(1080u, 1440u), (shape {608, 832}));
    EXPECT_EQ(models::text_mask_shape_for(1080u, 1920u), (shape {544, 960}));
    EXPECT_EQ(models::text_mask_shape_for(2560u, 1080u), (shape {1088, 448}));
    EXPECT_EQ(models::text_mask_shape_for(3840u, 1080u), (shape {1344, 384}));
    EXPECT_EQ(models::text_mask_shape_for(5120u, 1080u), (shape {1344, 384}));
    EXPECT_EQ(models::text_mask_shape_for(0u, 1080u), (shape {960, 544}));
  }

  // A picture at the line between two shapes keeps the shape it had; one clearly nearer another
  // shape takes that one, and a shape the network does not have is not kept.
  TEST(HostSbsTextMaskShapeTest, APictureAtTheLineBetweenTwoShapesKeepsTheOneItHad) {
    using shape = models::text_mask_shape_t;
    // 1.56:1 is a little nearer 16:9 than 832x608, 1.55:1 a little nearer 832x608.
    EXPECT_EQ(models::text_mask_shape_for(1560u, 1000u), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(1550u, 1000u), (shape {832, 608}));
    EXPECT_EQ(models::text_mask_shape_for(1560u, 1000u, shape {832, 608}), (shape {832, 608}));
    EXPECT_EQ(models::text_mask_shape_for(1550u, 1000u, shape {960, 544}), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(1700u, 1000u, shape {832, 608}), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(1560u, 1000u, shape {1088, 448}), (shape {960, 544}));
    EXPECT_EQ(models::text_mask_shape_for(1560u, 1000u, shape {800, 600}), (shape {960, 544}));
  }

  // The engine's profiles are the shapes in the contract's order, and a context is warmed with 16:9's.
  TEST(HostSbsTextMaskShapeTest, EachShapeHasItsOwnEngineProfile) {
    int index = 0;
    for (const auto &known : models::depth_coordinate_v2::text_mask_picture_shapes) {
      EXPECT_EQ(models::text_mask_profile_for({static_cast<int>(known[0]), static_cast<int>(known[1])}), index++);
    }
    EXPECT_EQ(models::text_mask_profile_for({960, 544}), models::text_mask_engine_profile);
    EXPECT_EQ(models::text_mask_profile_for({800, 600}), -1);
  }

  // Each answer enlarged to a band whose size is no multiple of a thread group or of the grid: a
  // pixel is its four cells blended, the protection is the greater of the text's and the line's
  // opacity, and the matte is 1 where the text reaches the cutoff and 2 where only the line does.
  TEST_F(HostSbsTextMaskGpuTest, APixelIsItsCellsBlendedAndTheGreaterOfTextAndLine) {
    const std::uint32_t w = 1003u, h = 173u;
    // A shape other than the 16:9 one, so a pass that took the planes for 960 wide would fail.
    const std::uint32_t gw = 832u, gh = 608u;
    const std::size_t cells = static_cast<std::size_t>(gw) * gh;
    std::mt19937 random(20261210u);
    std::uniform_real_distribution<float> answer(0.0f, 1.0f);
    std::vector<float> maps(2u * cells);
    for (std::size_t i = 0u; i < cells; ++i) {
      // Text in the left half, lines in the right, and a strip of both.
      const std::uint32_t cx = static_cast<std::uint32_t>(i % gw);
      maps[i] = cx < gw / 2u + 40u ? answer(random) : 0.0f;
      maps[cells + i] = cx >= gw / 2u ? answer(random) : 0.0f;
    }
    text_mask::pass_t pass;
    std::string error;
    const auto shader = mask_shader();
    ASSERT_TRUE(shader);
    ASSERT_TRUE(pass.initialize(device_.Get(), shader.Get(), error)) << error;
    ASSERT_TRUE(pass.resize(w, h));
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> maps_srv;
    ASSERT_TRUE(floats(maps.size(), maps.data(), buffer, maps_srv));
    pass.resolve(context_.Get(), maps_srv.Get(), gw, gh);
    const auto alpha = texels<std::uint32_t>(pass.text_alpha8_texture(), 1u);
    const auto matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
    ASSERT_EQ(alpha.size(), static_cast<std::size_t>(w) * h);
    ASSERT_EQ(matte.size(), alpha.size());
    text_mask::pass_t live;
    ASSERT_TRUE(live.initialize(device_.Get(), shader.Get(), error, false)) << error;
    ASSERT_TRUE(live.resize(w, h));
    EXPECT_EQ(live.text_alpha8_texture(), nullptr);
    live.resolve(context_.Get(), maps_srv.Get(), gw, gh);
    EXPECT_EQ(texels<std::uint32_t>(live.text_matte_texture(), 1u), matte);
    const auto enlarged = [&](std::size_t plane, std::uint32_t x, std::uint32_t y) {
      const float gx = (static_cast<float>(x) + 0.5f) * static_cast<float>(gw) / static_cast<float>(w) - 0.5f;
      const float gy = (static_cast<float>(y) + 0.5f) * static_cast<float>(gh) / static_cast<float>(h) - 0.5f;
      const int x0 = static_cast<int>(std::floor(gx)), y0 = static_cast<int>(std::floor(gy));
      const float fx = gx - static_cast<float>(x0), fy = gy - static_cast<float>(y0);
      const auto at = [&](int cy, int cx) {
        return maps[plane * cells + static_cast<std::size_t>(std::clamp(cy, 0, static_cast<int>(gh) - 1)) * gw + static_cast<std::size_t>(std::clamp(cx, 0, static_cast<int>(gw) - 1))];
      };
      return (at(y0, x0) * (1.0f - fx) + at(y0, x0 + 1) * fx) * (1.0f - fy) + (at(y0 + 1, x0) * (1.0f - fx) + at(y0 + 1, x0 + 1) * fx) * fy;
    };
    std::size_t off = 0u, matte_off = 0u, text_only = 0u, line_only = 0u, unprotected = 0u;
    for (std::uint32_t y = 0u; y < h; ++y) {
      for (std::uint32_t x = 0u; x < w; ++x) {
        const std::size_t i = static_cast<std::size_t>(y) * w + x;
        const float text = enlarged(0u, x, y) * 255.0f, line = enlarged(1u, x, y) * 255.0f;
        // The shader adds the same four numbers in another order: a level apart where the sum is near a half.
        off += std::abs(static_cast<float>(alpha[i]) - std::max(text, line)) > 0.51f;
        // The matte away from the cutoff, where that order cannot move the decision.
        const float cut = static_cast<float>(text_mask::cutoff_alpha8) - 0.5f;
        if (std::abs(text - cut) > 0.01f && std::abs(line - cut) > 0.01f) {
          const std::uint32_t want = text >= cut ? 1u : line >= cut ? 2u : 0u;
          matte_off += matte[i] != want;
          text_only += want == 1u;
          line_only += want == 2u;
          unprotected += want == 0u;
        }
      }
    }
    EXPECT_EQ(off, 0u) << "an opacity that is not the greater answer enlarged, or a pixel of the last partial group left unwritten";
    EXPECT_EQ(matte_off, 0u);
    EXPECT_GT(text_only, 1000u);
    EXPECT_GT(line_only, 1000u);
    EXPECT_GT(unprotected, 1000u);
  }

  // The band as the network reads it: the whole picture, every cell the plain mean of the pixels it
  // covers, from floor(i * W / GW) to ceil((i + 1) * W / GW) across and from floor(j * H / GH) to
  // ceil((j + 1) * H / GH) down, GW x GH the network's input. That is PyTorch's "area" reduction, which
  // the model is trained on, whatever the picture's shape; and the native band beside it is the same rows.
  TEST_F(HostSbsTextMaskGpuTest, TheBandIsReadStretchedAsTheModelReadsIt) {
    namespace cache = models::host_sbs_shader_cache;
    const std::array specs {cache::host_sbs_text_mask_preprocess};
    const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, specs);
    const auto code = sources ? cache::get(sources, cache::host_sbs_text_mask_preprocess) : nullptr;
    ASSERT_TRUE(code && !code->empty());
    ComPtr<ID3D11ComputeShader> shader;
    ASSERT_TRUE(SUCCEEDED(device_->CreateComputeShader(code->data(), code->size(), nullptr, &shader)));

    // Cover all trained aspect ratios, uneven boundaries and a source smaller than the map.
    constexpr std::array pictures {
      std::pair {1920u, 1080u}, std::pair {1440u, 1080u}, std::pair {1080u, 1080u},
      std::pair {1080u, 1920u}, std::pair {749u, 997u}, std::pair {2039u, 857u},
      std::pair {1717u, 511u}, std::pair {641u, 359u},
    };
    for (const auto &[w, h] : pictures) {
      SCOPED_TRACE(std::to_string(w) + "x" + std::to_string(h));
      const std::uint32_t rows = models::text_mask_source_crop_height(w, h);
      ASSERT_EQ(rows, h);
      const auto shape = models::text_mask_shape_for(w, h);
      const std::uint32_t grid_w = static_cast<std::uint32_t>(shape.width), grid_h = static_cast<std::uint32_t>(shape.height);
      std::mt19937 random(w * 7919u + h);
      std::uniform_real_distribution<float> unit(0.f, 1.f);
      std::vector<float> rgba(static_cast<std::size_t>(w) * h * 4u);
      for (auto &v : rgba) {
        v = unit(random);
      }
      ComPtr<ID3D11ShaderResourceView> input;
      ASSERT_TRUE(picture(w, h, rgba, input));

      D3D11_BUFFER_DESC bd {};
      bd.ByteWidth = 3u * grid_w * grid_h * sizeof(float);
      bd.Usage = D3D11_USAGE_DEFAULT;
      bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      bd.StructureByteStride = sizeof(float);
      ComPtr<ID3D11Buffer> cells;
      ComPtr<ID3D11UnorderedAccessView> cells_uav;
      ASSERT_TRUE(SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &cells)));
      ASSERT_TRUE(SUCCEEDED(device_->CreateUnorderedAccessView(cells.Get(), nullptr, &cells_uav)));
      D3D11_TEXTURE2D_DESC td {};
      td.Width = w;
      td.Height = rows;
      td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1u;
      td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      td.Usage = D3D11_USAGE_DEFAULT;
      td.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      ComPtr<ID3D11Texture2D> band;
      ComPtr<ID3D11UnorderedAccessView> band_uav;
      ASSERT_TRUE(SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &band)));
      ASSERT_TRUE(SUCCEEDED(device_->CreateUnorderedAccessView(band.Get(), nullptr, &band_uav)));
      // source_w, source_h, crop_top, crop_height, color_mode (0: display colour as it is), left, top, reserved,
      // then the network's picture
      const std::array<std::uint32_t, 12u> constants {w, h, h - rows, rows, 0u, 0u, 0u, 0u, grid_w, grid_h, 0u, 0u};
      D3D11_BUFFER_DESC cd {};
      cd.ByteWidth = sizeof(constants);
      cd.Usage = D3D11_USAGE_IMMUTABLE;
      cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      D3D11_SUBRESOURCE_DATA cdata {constants.data(), 0u, 0u};
      ComPtr<ID3D11Buffer> cbuffer;
      ASSERT_TRUE(SUCCEEDED(device_->CreateBuffer(&cd, &cdata, &cbuffer)));

      context_->CSSetShader(shader.Get(), nullptr, 0u);
      ID3D11ShaderResourceView *srvs[] {input.Get()};
      ID3D11UnorderedAccessView *uavs[] {cells_uav.Get(), band_uav.Get()};
      ID3D11Buffer *cbs[] {cbuffer.Get()};
      context_->CSSetShaderResources(0u, 1u, srvs);
      context_->CSSetUnorderedAccessViews(0u, 2u, uavs, nullptr);
      context_->CSSetConstantBuffers(0u, 1u, cbs);
      context_->Dispatch(grid_w / 16u, grid_h / 16u, 1u);
      ID3D11UnorderedAccessView *none[2] {};
      context_->CSSetUnorderedAccessViews(0u, 2u, none, nullptr);

      bd.Usage = D3D11_USAGE_STAGING;
      bd.BindFlags = 0u;
      bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> staging;
      ASSERT_TRUE(SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &staging)));
      context_->CopyResource(staging.Get(), cells.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      ASSERT_TRUE(SUCCEEDED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
      const std::vector<float> got(static_cast<const float *>(mapped.pData), static_cast<const float *>(mapped.pData) + 3u * grid_w * grid_h);
      context_->Unmap(staging.Get(), 0u);

      const std::uint32_t top = h - rows;
      double worst = 0.;
      for (std::uint32_t j = 0u; j < grid_h; ++j) {
        const std::uint32_t y0 = j * rows / grid_h, y1 = ((j + 1u) * rows + grid_h - 1u) / grid_h;
        for (std::uint32_t i = 0u; i < grid_w; ++i) {
          const std::uint32_t x0 = i * w / grid_w, x1 = ((i + 1u) * w + grid_w - 1u) / grid_w;
          for (std::uint32_t c = 0u; c < 3u; ++c) {
            double sum = 0.;
            for (std::uint32_t y = y0; y < y1; ++y) {
              for (std::uint32_t x = x0; x < x1; ++x) {
                sum += rgba[(static_cast<std::size_t>(top + y) * w + x) * 4u + c];
              }
            }
            const double want = sum / ((x1 - x0) * (y1 - y0));
            worst = std::max(worst, std::abs(want - got[c * grid_w * grid_h + j * grid_w + i]));
          }
        }
      }
      EXPECT_LT(worst, 1e-5) << "the network's input is not the area mean of the band's rows";

      const auto native = texels<float>(band.Get(), 4u);
      ASSERT_EQ(native.size(), static_cast<std::size_t>(w) * rows * 4u);
      std::size_t differ = 0u;
      for (std::uint32_t y = 0u; y < rows; ++y) {
        for (std::uint32_t x = 0u; x < w; ++x) {
          differ += native[(static_cast<std::size_t>(y) * w + x) * 4u + 3u] != 1.f;
          for (std::uint32_t c = 0u; c < 3u; ++c) {
            differ += native[(static_cast<std::size_t>(y) * w + x) * 4u + c] != rgba[(static_cast<std::size_t>(top + y) * w + x) * 4u + c];
          }
        }
      }
      EXPECT_EQ(differ, 0u) << "the native band is not the picture's rows";
    }
  }

  // The native pass against the model it was exported from. The fixtures (three pictures, each with
  // the network's maps for it and the two masks PyTorch gives) are written by export_simple.py;
  // they are large, so the test runs where SUNSHINE_TEXT_MASK_FIXTURE names their folder and is
  // skipped elsewhere.
  TEST_F(HostSbsTextMaskGpuTest, TheNativePassGivesTheMasksTheModelGives) {
    const char *where = std::getenv("SUNSHINE_TEXT_MASK_FIXTURE");
    if (!where || !*where) {
      GTEST_SKIP() << "SUNSHINE_TEXT_MASK_FIXTURE is not set";
    }
    const std::filesystem::path root(where);
    // A 16:9 picture with a caption, a narrower picture the network reads stretched differently (the
    // native pass has to undo that, cell by cell), and a 16:9 picture with a corner logo.
    for (const char *folder : {"fixture", "fixture-narrow", "fixture-logo"}) {
      SCOPED_TRACE(folder);
      const auto dir = root / folder;
      std::ifstream meta(dir / "meta.txt");
      std::uint32_t w = 0u, h = 0u, gw = 0u, gh = 0u;
      ASSERT_TRUE(static_cast<bool>(meta >> w >> h >> gw >> gh));
      EXPECT_EQ(models::text_mask_shape_for(w, h), (models::text_mask_shape_t {static_cast<int>(gw), static_cast<int>(gh)})) << "the host and the model disagree on the network's picture";
      const auto maps = read_file<float>(dir / "maps_f32.bin");
      const auto want_text = read_file<std::uint8_t>(dir / "text_mask.u8");
      const auto want_logo = read_file<std::uint8_t>(dir / "line_mask.u8");
      ASSERT_EQ(maps.size(), static_cast<std::size_t>(2u) * gw * gh);
      ASSERT_EQ(want_text.size(), static_cast<std::size_t>(w) * h);
      ASSERT_EQ(want_logo.size(), want_text.size());

      text_mask::pass_t pass;
      std::string error;
      const auto shader = mask_shader();
      ASSERT_TRUE(shader);
      ASSERT_TRUE(pass.initialize(device_.Get(), shader.Get(), error)) << error;
      ASSERT_TRUE(pass.resize(w, h));
      ComPtr<ID3D11ShaderResourceView> maps_srv;
      ComPtr<ID3D11Buffer> maps_buffer;
      ASSERT_TRUE(floats(maps.size(), maps.data(), maps_buffer, maps_srv));
      // The opacity as the eight bits the fixture holds.
      const auto opacity = [&] {
        const auto wide = texels<std::uint32_t>(pass.text_alpha8_texture(), 1u);
        std::vector<std::uint8_t> out(wide.size());
        std::size_t above = 0u;
        for (std::size_t i = 0u; i < wide.size(); ++i) {
          above += wide[i] > 255u;
          out[i] = static_cast<std::uint8_t>(std::min<std::uint32_t>(wide[i], 255u));
        }
        EXPECT_EQ(above, 0u) << "an opacity above 255";
        return out;
      };

      // The host's opacity is the protection: the greater of the text mask and the line mask.
      pass.resolve(context_.Get(), maps_srv.Get(), gw, gh);
      const auto got = opacity();
      // The protection is the opacity at its cutoff, pixel for pixel, over the whole band: 1 where
      // the text protects the pixel, 2 where only the line does. A value at the cutoff may fall to
      // either side (the shader and PyTorch add the same four numbers in another order).
      const auto matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
      ASSERT_EQ(matte.size(), got.size());
      std::size_t matte_off = 0u;
      for (std::size_t i = 0u; i < got.size(); ++i) {
        const std::uint32_t want_matte = got[i] < text_mask::cutoff_alpha8 ? 0u : want_text[i] >= text_mask::cutoff_alpha8 ? 1u : 2u;
        matte_off += matte[i] != want_matte;
      }
      EXPECT_LE(matte_off, got.size() / 100000u + 2u);

      std::vector<std::uint8_t> want(want_text.size());
      std::transform(want_text.begin(), want_text.end(), want_logo.begin(), want.begin(), [](std::uint8_t a, std::uint8_t b) {
        return std::max(a, b);
      });
      ASSERT_EQ(got.size(), want.size());
      std::size_t off_by_more_than_one = 0u, decisions = 0u, protected_pixels = 0u;
      int worst = 0;
      for (std::size_t i = 0u; i < got.size(); ++i) {
        const int d = std::abs(static_cast<int>(got[i]) - static_cast<int>(want[i]));
        worst = std::max(worst, d);
        off_by_more_than_one += d > 1;
        decisions += (got[i] >= text_mask::cutoff_alpha8) != (want[i] >= text_mask::cutoff_alpha8);
        protected_pixels += want[i] >= text_mask::cutoff_alpha8;
      }
      std::cout << "protection: " << protected_pixels << " protected pixels, largest difference " << worst << ", off by more than one " << off_by_more_than_one << ", decisions at the cutoff that differ " << decisions << std::endl;
      // The shader and PyTorch add the same four numbers in another order: a level apart at a few
      // pixels, and a value at the cutoff may fall to either side.
      EXPECT_LE(worst, 1);
      EXPECT_LE(decisions, protected_pixels / 20000u + 2u);
    }
  }
}  // namespace
