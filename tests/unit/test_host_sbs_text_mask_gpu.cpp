/**
 * @file tests/unit/test_host_sbs_text_mask_gpu.cpp
 * @brief The native pass of the text mask model.
 */
#include <gtest/gtest.h>

#include "src/host_sbs_shader_cache.h"
#include "src/host_sbs_text_mask_gpu.h"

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
#include <tuple>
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
        matte_off += matte[i] != (alpha[i] >= text_mask::cutoff_alpha8 ? 1u : 0u);
      }
      EXPECT_EQ(outside, 0u) << "an opacity outside its two bounds, or a pixel of the last partial group left unwritten";
      EXPECT_EQ(matte_off, 0u);
      EXPECT_GT(*largest - *smallest, 16u) << "the small network gives every pixel the same share";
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

  // The native pass against the model it was exported from. The fixture (one real band, the network's
  // maps for it, the weight rows, the two masks PyTorch gives) is written by host_export.py; it is
  // large, so the test runs where SUNSHINE_TEXT_MASK_FIXTURE names its folder and is skipped elsewhere.
  TEST_F(HostSbsTextMaskGpuTest, TheNativePassGivesTheMasksTheModelGives) {
    const char *where = std::getenv("SUNSHINE_TEXT_MASK_FIXTURE");
    if (!where || !*where) {
      GTEST_SKIP() << "SUNSHINE_TEXT_MASK_FIXTURE is not set";
    }
    const std::filesystem::path root(where);
    std::ifstream meta(root / "fixture" / "meta.txt");
    std::uint32_t w = 0u, h = 0u, r3 = 0u, r4 = 0u, first = 0u, second = 0u, rows = 0u;
    ASSERT_TRUE(static_cast<bool>(meta >> w >> h >> r3 >> r4 >> first >> second >> rows));
    ASSERT_EQ(first, text_mask::hidden_first);
    ASSERT_EQ(second, text_mask::hidden_second);
    ASSERT_EQ(rows, text_mask::weight_rows);
    EXPECT_EQ(text_mask::neighbour_distances(w), (std::array<UINT, 2u> {r3, r4})) << "the host and the model disagree on the neighbour distances";
    const auto band = read_file<float>(root / "fixture" / "band_rgba_f32.bin");
    const auto maps = read_file<float>(root / "fixture" / "maps_f32.bin");
    const auto want_text = read_file<std::uint8_t>(root / "fixture" / "text_mask.u8");
    const auto want_logo = read_file<std::uint8_t>(root / "fixture" / "logo_mask.u8");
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

    // First as the host runs it for now, without the logo plane: the text mask is written, the logo
    // plane is left as it was. Then with it, for both masks.
    const std::vector<std::uint8_t> untouched(static_cast<std::size_t>(w) * h, 0x5au);
    context_->UpdateSubresource(pass.logo_mask_texture(), 0u, nullptr, untouched.data(), w, 0u);
    pass.resolve(context_.Get(), maps_srv.Get(), band_srv.Get());
    const auto text_alone = opacity();
    EXPECT_EQ(texels<std::uint8_t>(pass.logo_mask_texture(), 1u), untouched) << "the logo plane was written though it was not asked for";
    pass.resolve(context_.Get(), maps_srv.Get(), band_srv.Get(), true);
    const auto text = opacity();
    EXPECT_EQ(text, text_alone) << "the text mask depends on whether the logo plane is written";
    // The protection is the opacity at its cutoff, pixel for pixel, over the whole band.
    const auto matte = texels<std::uint32_t>(pass.text_matte_texture(), 1u);
    ASSERT_EQ(matte.size(), text.size());
    std::size_t matte_off = 0u;
    for (std::size_t i = 0u; i < text.size(); ++i) {
      matte_off += matte[i] != (text[i] >= text_mask::cutoff_alpha8 ? 1u : 0u);
    }
    EXPECT_EQ(matte_off, 0u);

    for (const auto &[name, got, want] : {std::tuple {"text", text, want_text}, std::tuple {"logo", texels<std::uint8_t>(pass.logo_mask_texture(), 1u), want_logo}}) {
      SCOPED_TRACE(name);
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
      std::cout << name << ": " << protected_pixels << " protected pixels, largest difference " << worst << ", off by more than one " << off_by_more_than_one << ", decisions at the cutoff that differ " << decisions << std::endl;
      // The shader and PyTorch add the same numbers in another order, and the band reaches the
      // shader in half precision: a few levels apart at a few pixels, and a value at the cutoff
      // may fall to either side.
      EXPECT_LE(worst, 6);
      EXPECT_LE(off_by_more_than_one, got.size() / 2000u);
      EXPECT_LE(decisions, protected_pixels / 2000u + 2u);
    }
  }
}  // namespace
