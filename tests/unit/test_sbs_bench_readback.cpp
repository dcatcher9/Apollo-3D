/**
 * @file tests/unit/test_sbs_bench_readback.cpp
 * @brief What the harness reads back from the card, and when a D3D11 staging allocation is reused.
 */
#include "src/sbs_bench_readback.h"

#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

TEST(SbsBenchReadback, CopiesOnlyMatchingTextureLayouts) {
  D3D11_TEXTURE2D_DESC source {};
  source.Width = 256;
  source.Height = 144;
  source.MipLevels = 1;
  source.ArraySize = 1;
  source.Format = DXGI_FORMAT_R32_FLOAT;
  source.SampleDesc.Count = 1;
  auto stage = source;
  stage.Usage = D3D11_USAGE_STAGING;
  stage.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  EXPECT_TRUE(sbs_bench::readback::compatible(stage, source));
  for (auto field : {&D3D11_TEXTURE2D_DESC::Width, &D3D11_TEXTURE2D_DESC::Height,
                     &D3D11_TEXTURE2D_DESC::MipLevels, &D3D11_TEXTURE2D_DESC::ArraySize}) {
    auto changed = source;
    ++(changed.*field);
    EXPECT_FALSE(sbs_bench::readback::compatible(stage, changed));
  }
  source.Format = DXGI_FORMAT_R32_UINT;
  EXPECT_FALSE(sbs_bench::readback::compatible(stage, source));
  source.Format = stage.Format;
  source.SampleDesc.Count = 2;
  EXPECT_FALSE(sbs_bench::readback::compatible(stage, source));
}

TEST(SbsBenchReadback, RejectsStaleBufferSize) {
  D3D11_BUFFER_DESC source {};
  source.ByteWidth = 1024;
  source.StructureByteStride = 16;
  D3D11_BUFFER_DESC stage {};
  stage.ByteWidth = 1024;
  EXPECT_TRUE(sbs_bench::readback::compatible(stage, source));
  stage.ByteWidth = 512;
  EXPECT_FALSE(sbs_bench::readback::compatible(stage, source));
}

TEST(SbsBenchReadback, HandsOutPackedTexelsAndWords) {
  using Microsoft::WRL::ComPtr;
  namespace readback = sbs_bench::readback;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ASSERT_HRESULT_SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, nullptr, 0u,
                                             D3D11_SDK_VERSION, &device, nullptr, &context));

  // Three texels of two numbers are 24 bytes, so a staging row is longer than its texels.
  const std::vector<float> places {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f, 11.0f};
  D3D11_TEXTURE2D_DESC texture_desc {};
  texture_desc.Width = 3u;
  texture_desc.Height = 2u;
  texture_desc.MipLevels = texture_desc.ArraySize = texture_desc.SampleDesc.Count = 1u;
  texture_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
  texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D3D11_SUBRESOURCE_DATA texels {places.data(), 24u, 0u};
  ComPtr<ID3D11Texture2D> texture, texture_stage;
  ComPtr<ID3D11ShaderResourceView> view;
  ASSERT_HRESULT_SUCCEEDED(device->CreateTexture2D(&texture_desc, &texels, &texture));
  ASSERT_HRESULT_SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
  const auto read = [&](ID3D11ShaderResourceView *source, const DXGI_FORMAT format) {
    return readback::texels<float>(device.Get(), context.Get(), source, format, texture_stage);
  };
  EXPECT_EQ(read(view.Get(), DXGI_FORMAT_R32G32_FLOAT), places);
  EXPECT_TRUE(read(view.Get(), DXGI_FORMAT_R32_FLOAT).empty());
  EXPECT_TRUE(read(nullptr, DXGI_FORMAT_R32G32_FLOAT).empty());

  const std::array<std::uint32_t, 4> words {1u, 2u, 3u, 4u};
  D3D11_BUFFER_DESC buffer_desc {};
  buffer_desc.ByteWidth = buffer_desc.StructureByteStride = sizeof(words);
  buffer_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  const D3D11_SUBRESOURCE_DATA contents {words.data(), 0u, 0u};
  ComPtr<ID3D11Buffer> buffer, buffer_stage;
  ASSERT_HRESULT_SUCCEEDED(device->CreateBuffer(&buffer_desc, &contents, &buffer));
  std::array<std::uint32_t, 4> words_read {};
  EXPECT_TRUE(readback::read_words(device.Get(), context.Get(), buffer.Get(), buffer_stage, words_read));
  EXPECT_EQ(words_read, words);
  std::array<std::uint32_t, 3> too_few {};
  EXPECT_FALSE(readback::read_words(device.Get(), context.Get(), buffer.Get(), buffer_stage, too_few));
}
