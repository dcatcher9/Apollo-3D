/**
 * @file tests/unit/test_sbs_bench_readback.cpp
 * @brief Validate the conditions for reusing a D3D11 staging allocation.
 */
#include "src/sbs_bench_readback.h"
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
