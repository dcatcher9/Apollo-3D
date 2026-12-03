/**
 * @file tests/unit/test_host_sbs_text_mask_gpu.cpp
 * @brief The text mask model's band preprocess and native pass.
 */
#include <gtest/gtest.h>

#include "src/host_sbs_resolution.h"
#include "src/host_sbs_shader_cache.h"
#include "src/host_sbs_text_mask_gpu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <d3d11.h>
#include <dxgi.h>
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

    // Moves the test to the first hardware adapter (not Microsoft's software one), if there is one.
    bool use_hardware_adapter() {
      ComPtr<IDXGIFactory1> factory;
      if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return false;
      }
      for (UINT index = 0u;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(index, &adapter))) {
          return false;
        }
        DXGI_ADAPTER_DESC1 description {};
        if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || description.VendorId == 0x1414u) {
          continue;
        }
        constexpr D3D_FEATURE_LEVEL levels[] {D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL actual {};
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        if (SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0u, levels, 1u, D3D11_SDK_VERSION, &device, &actual, &context))) {
          device_ = device;
          context_ = context;
          return true;
        }
      }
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

    // The weights of the model in the tree.
    static std::filesystem::path weights_file() {
      return std::filesystem::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "models" / "text_mask_small_weights.bin";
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

  TEST_F(HostSbsTextMaskGpuTest, NeighbourDistancesFollowTheCellAndRoundHalfToEven) {
    // 2400 / 960 is 2.5 and rounds to 2; 3840 / 960 is 4; 1.5 * 3056 / 960 is 4.775.
    EXPECT_EQ(text_mask::neighbour_distances(1280u), (std::array<UINT, 2u> {3u, 4u}));
    EXPECT_EQ(text_mask::neighbour_distances(1920u), (std::array<UINT, 2u> {3u, 4u}));
    EXPECT_EQ(text_mask::neighbour_distances(2400u), (std::array<UINT, 2u> {3u, 5u}));
    EXPECT_EQ(text_mask::neighbour_distances(3056u), (std::array<UINT, 2u> {4u, 6u}));
    EXPECT_EQ(text_mask::neighbour_distances(3840u), (std::array<UINT, 2u> {5u, 7u}));
  }

  TEST_F(HostSbsTextMaskGpuTest, AWeightsFileOfAnotherSizeIsRefused) {
    const auto stray = std::filesystem::temp_directory_path() / "sunshine-text-mask-short-weights.bin";
    {
      std::ofstream out(stray, std::ios::binary);
      out << "not the weights";
    }
    text_mask::pass_t pass;
    std::string error;
    const auto shader = mask_shader();
    ASSERT_TRUE(shader);
    EXPECT_FALSE(pass.initialize(device_.Get(), shader.Get(), stray, error));
    EXPECT_NE(error.find("weights"), std::string::npos) << error;
    std::filesystem::remove(stray);
  }

  // The small network with the weights in the tree, on a band whose size is no multiple of a
  // thread group. Where every cell gives the same two bounds, each pixel's opacity lies between
  // them, the network still tells the pixels apart, and the matte is the opacity at its cutoff.
  TEST_F(HostSbsTextMaskGpuTest, ThePackagedWeightsKeepEveryPixelBetweenItsBounds) {
    const std::uint32_t w = 1003u, h = 173u;
    std::mt19937 random(20261129u);
    std::uniform_real_distribution<float> colour(0.0f, 1.0f), feature(-2.0f, 2.0f);
    std::vector<float> band(static_cast<std::size_t>(w) * h * 4u);
    for (std::size_t i = 0u; i < band.size(); ++i) {
      band[i] = i % 4u == 3u ? 1.0f : colour(random);
    }
    const std::size_t cells = static_cast<std::size_t>(text_mask::map_width) * text_mask::map_height;
    const auto maps_with = [&](float lo_logit, float hi_logit) {
      std::vector<float> maps(text_mask::output_floats);
      for (auto &value : maps) {
        value = feature(random);
      }
      std::fill_n(maps.begin() + static_cast<std::ptrdiff_t>(cells), cells, lo_logit);
      std::fill_n(maps.begin() + static_cast<std::ptrdiff_t>(2u * cells), cells, hi_logit);
      // No logo anywhere, as the network gives outside the corners.
      std::fill_n(maps.begin() + static_cast<std::ptrdiff_t>(9u * cells), 2u * cells, -20.0f);
      return maps;
    };
    const auto sigmoid = [](float v) {
      return 1.0f / (1.0f + std::exp(-v));
    };

    text_mask::pass_t pass;
    std::string error;
    const auto shader = mask_shader();
    ASSERT_TRUE(shader);
    ASSERT_TRUE(pass.initialize(device_.Get(), shader.Get(), weights_file(), error)) << error;
    ASSERT_TRUE(pass.resize(w, h));
    ComPtr<ID3D11ShaderResourceView> band_srv;
    ASSERT_TRUE(picture(w, h, band, band_srv));

    {
      const float lo = -1.0f, hi = 2.0f;
      const auto maps = maps_with(lo, hi);
      ComPtr<ID3D11Buffer> buffer;
      ComPtr<ID3D11ShaderResourceView> maps_srv;
      ASSERT_TRUE(floats(maps.size(), maps.data(), buffer, maps_srv));
      pass.resolve(context_.Get(), maps_srv.Get(), band_srv.Get());
      const auto alpha = texels<std::uint32_t>(pass.text_alpha8_texture(), 1u);
      const auto matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
      ASSERT_EQ(alpha.size(), static_cast<std::size_t>(w) * h);
      ASSERT_EQ(matte.size(), alpha.size());
      const auto least = static_cast<std::uint32_t>(std::floor(sigmoid(lo) * 255.0f));
      const auto most = static_cast<std::uint32_t>(std::ceil(sigmoid(hi) * 255.0f));
      std::size_t outside = 0u, matte_off = 0u;
      const auto [smallest, largest] = std::minmax_element(alpha.begin(), alpha.end());
      for (std::size_t i = 0u; i < alpha.size(); ++i) {
        outside += alpha[i] < least || alpha[i] > most;
        matte_off += matte[i] != (alpha[i] >= text_mask::cutoff_alpha8 ? 1u : 0u);  // text only: 1
      }
      EXPECT_EQ(outside, 0u) << "an opacity outside its two bounds, or a pixel of the last partial group left unwritten";
      EXPECT_EQ(matte_off, 0u);
      EXPECT_GT(*largest - *smallest, 16u) << "the small network gives every pixel the same share";

      // The same maps with a certain logo in the top right corner. The protection is the greater
      // of the text's and the logo's opacity: the logo's inside it, the text's where no logo is,
      // and never less than the text's.
      constexpr std::uint32_t logo_left = 840u, logo_bottom = 48u;
      const float logo_logit = 3.0f;
      auto with_logo = maps;
      for (std::uint32_t cy = 0u; cy < text_mask::map_height; ++cy) {
        for (std::uint32_t cx = 0u; cx < text_mask::map_width; ++cx) {
          // The cell's centre in band pixels, (c + 0.5) * extent / grid, compared twice over.
          const bool logo = (2u * cx + 1u) * w >= 2u * logo_left * text_mask::map_width && (2u * cy + 1u) * h < 2u * logo_bottom * text_mask::map_height;
          if (logo) {
            with_logo[9u * cells + cy * text_mask::map_width + cx] = logo_logit;
            with_logo[10u * cells + cy * text_mask::map_width + cx] = logo_logit;
          }
        }
      }
      ComPtr<ID3D11Buffer> logo_buffer;
      ComPtr<ID3D11ShaderResourceView> logo_srv;
      ASSERT_TRUE(floats(with_logo.size(), with_logo.data(), logo_buffer, logo_srv));
      pass.resolve(context_.Get(), logo_srv.Get(), band_srv.Get());
      const auto both = texels<std::uint32_t>(pass.text_alpha8_texture(), 1u);
      const auto both_matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
      ASSERT_EQ(both.size(), alpha.size());
      const auto certain = static_cast<std::uint32_t>(std::lround(sigmoid(logo_logit) * 255.0f));
      ASSERT_GT(certain, most) << "the logo must be surer than any text pixel for this check";
      std::size_t lowered = 0u, logo_off = 0u, text_off = 0u, logo_matte_off = 0u;
      for (std::uint32_t y = 0u; y < h; ++y) {
        for (std::uint32_t x = 0u; x < w; ++x) {
          const std::size_t i = static_cast<std::size_t>(y) * w + x;
          lowered += both[i] < alpha[i];
          if (x >= logo_left + 2u && y + 2u < logo_bottom) {
            logo_off += both[i] != certain;
          } else if (x + 2u < logo_left || y >= logo_bottom + 2u) {
            text_off += both[i] != alpha[i];
          }
          // 1 where the text protects the pixel, 2 where only the logo does (it shares the plane, not the vote)
          const std::uint32_t want = alpha[i] >= text_mask::cutoff_alpha8 ? 1u : both[i] >= text_mask::cutoff_alpha8 ? 2u : 0u;
          logo_matte_off += both_matte[i] != want;
        }
      }
      EXPECT_EQ(lowered, 0u) << "a logo lowered a text opacity";
      EXPECT_EQ(logo_off, 0u) << "a pixel inside the logo is not the logo's opacity";
      EXPECT_EQ(text_off, 0u) << "a pixel away from the logo is not the text's opacity";
      EXPECT_EQ(logo_matte_off, 0u);
    }
    {
      // No cell can reach the cutoff: nothing is computed and nothing is protected.
      const auto maps = maps_with(-6.0f, -3.0f);
      ComPtr<ID3D11Buffer> buffer;
      ComPtr<ID3D11ShaderResourceView> maps_srv;
      ASSERT_TRUE(floats(maps.size(), maps.data(), buffer, maps_srv));
      pass.resolve(context_.Get(), maps_srv.Get(), band_srv.Get());
      const auto alpha = texels<std::uint32_t>(pass.text_alpha8_texture(), 1u);
      const auto matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
      EXPECT_TRUE(std::all_of(alpha.begin(), alpha.end(), [](auto v) {
        return v == 0u;
      }));
      EXPECT_TRUE(std::all_of(matte.begin(), matte.end(), [](auto v) {
        return v == 0u;
      }));
    }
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
    constexpr std::uint32_t grid_w = models::depth_coordinate_v2::text_mask_input_width;
    constexpr std::uint32_t grid_h = models::depth_coordinate_v2::text_mask_input_height;

    for (const auto &[w, h] : {std::pair {1920u, 1080u}, std::pair {1440u, 1080u}, std::pair {1080u, 1080u}, std::pair {1080u, 1920u}}) {
      SCOPED_TRACE(std::to_string(w) + "x" + std::to_string(h));
      const std::uint32_t rows = models::text_mask_source_crop_height(w, h);
      ASSERT_EQ(rows, h);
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
      // source_w, source_h, crop_top, crop_height, color_mode (0: display colour as it is), left, top, reserved
      const std::array<std::uint32_t, 8u> constants {w, h, h - rows, rows, 0u, 0u, 0u, 0u};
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
          for (std::uint32_t c = 0u; c < 3u; ++c) {
            differ += native[(static_cast<std::size_t>(y) * w + x) * 4u + c] != rgba[(static_cast<std::size_t>(top + y) * w + x) * 4u + c];
          }
        }
      }
      EXPECT_EQ(differ, 0u) << "the native band is not the picture's rows";
    }
  }

  // The native pass against the model it was exported from. The fixtures (three pictures, each with
  // the network's maps for it and the two masks PyTorch gives) are written by
  // export.py; they are large, so the test runs where SUNSHINE_TEXT_MASK_FIXTURE names their folder
  // and is skipped elsewhere.
  //
  // It runs on a hardware adapter. WARP's code generation for this pass's dynamically indexed
  // local arrays is wrong: the same compiled shader that matches PyTorch to one level on an RTX
  // differs on WARP by up to 15 levels in some lanes of each thread group, and by up to 224 when
  // only the last layer's loop is unrolled, though that changes nothing in what the shader computes.
  // The other tests here stay on WARP.
  TEST_F(HostSbsTextMaskGpuTest, TheNativePassGivesTheMasksTheModelGives) {
    const char *where = std::getenv("SUNSHINE_TEXT_MASK_FIXTURE");
    if (!where || !*where) {
      GTEST_SKIP() << "SUNSHINE_TEXT_MASK_FIXTURE is not set";
    }
    if (!use_hardware_adapter()) {
      GTEST_SKIP() << "no hardware adapter: WARP does not run this pass as compiled";
    }
    const std::filesystem::path root(where);
    // A 16:9 picture with a caption, a narrower picture the network reads stretched differently (the
    // native pass has to undo that, cell by cell), and a 16:9 picture with a corner logo, whose mask
    // the logo's own small network and features decide.
    for (const char *folder : {"fixture", "fixture-narrow", "fixture-logo"}) {
      SCOPED_TRACE(folder);
      const auto dir = root / folder;
      std::ifstream meta(dir / "meta.txt");
      std::uint32_t w = 0u, h = 0u, r3 = 0u, r4 = 0u, first = 0u, second = 0u, rows = 0u;
      ASSERT_TRUE(static_cast<bool>(meta >> w >> h >> r3 >> r4 >> first >> second >> rows));
      ASSERT_EQ(first, text_mask::hidden_first);
      ASSERT_EQ(second, text_mask::hidden_second);
      ASSERT_EQ(rows, text_mask::weight_rows);
      EXPECT_EQ(text_mask::neighbour_distances(w), (std::array<UINT, 2u> {r3, r4})) << "the host and the model disagree on the neighbour distances";
      const auto band = read_file<float>(dir / "band_rgba_f32.bin");
      const auto maps = read_file<float>(dir / "maps_f32.bin");
      const auto want_text = read_file<std::uint8_t>(dir / "text_mask.u8");
      const auto want_logo = read_file<std::uint8_t>(dir / "logo_mask.u8");
      ASSERT_EQ(band.size(), static_cast<std::size_t>(w) * h * 4u);
      ASSERT_EQ(maps.size(), static_cast<std::size_t>(text_mask::output_floats));
      ASSERT_EQ(want_text.size(), static_cast<std::size_t>(w) * h);
      ASSERT_EQ(want_logo.size(), want_text.size());

      text_mask::pass_t pass;
      std::string error;
      const auto shader = mask_shader();
      ASSERT_TRUE(shader);
      // The weights are the ones in the tree, so a packaged file of another model fails here.
      ASSERT_TRUE(pass.initialize(device_.Get(), shader.Get(), weights_file(), error)) << error;
      ASSERT_TRUE(pass.resize(w, h));
      ComPtr<ID3D11ShaderResourceView> band_srv, maps_srv;
      ComPtr<ID3D11Buffer> maps_buffer;
      ASSERT_TRUE(picture(w, h, band, band_srv));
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

      // The host's opacity is the protection: the greater of the text mask and the logo mask, as
      // the model's own prediction is.
      pass.resolve(context_.Get(), maps_srv.Get(), band_srv.Get());
      const auto got = opacity();
      // The protection is the opacity at its cutoff, pixel for pixel, over the whole band: 1 where
      // the text protects the pixel, 2 where only the logo does.
      const auto matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
      ASSERT_EQ(matte.size(), got.size());
      std::size_t matte_off = 0u;
      for (std::size_t i = 0u; i < got.size(); ++i) {
        const std::uint32_t want_matte = got[i] < text_mask::cutoff_alpha8 ? 0u : want_text[i] >= text_mask::cutoff_alpha8 ? 1u : 2u;
        matte_off += matte[i] != want_matte;
      }
      EXPECT_EQ(matte_off, 0u);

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
      // The shader and PyTorch add the same numbers in another order, and the band reaches the
      // shader in half precision: a few levels apart at a few pixels, and a value at the cutoff
      // may fall to either side.
      EXPECT_LE(worst, 6);
      EXPECT_LE(off_by_more_than_one, got.size() / 2000u);
      EXPECT_LE(decisions, protected_pixels / 2000u + 2u);
    }
  }
}  // namespace
