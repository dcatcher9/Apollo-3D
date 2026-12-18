/** Executes the actual adaptive Host state, candidate, quantile and horizontal shaders on D3D11 WARP. */
#include "../tests_common.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>
#include <string>
#include <vector>
#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/v2_gpu_executor.h>
#include <src/generated/sbs_adaptive_state_contract.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

namespace {
  namespace v2 = models::depth_coordinate_v2;
  using Microsoft::WRL::ComPtr;

  struct gain_buffer_t {
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
  };

  class HostSbsAdaptiveCameraGpuTest: public ::testing::Test {
  protected:
    static constexpr UINT width = 64u;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> state_shader, map_shader, horizontal_shader;
    ComPtr<ID3D11Buffer> constants, depth_constants, owner_constants;
    gain_buffer_t state, stats, health, raw, minmax, owner;
    ComPtr<ID3D11Texture2D> candidate, final, exclusion;
    ComPtr<ID3D11UnorderedAccessView> candidate_uav, final_uav;
    ComPtr<ID3D11ShaderResourceView> candidate_srv, exclusion_srv;
    v2::constants_t config {};
    sbs_adaptive_state::words_t health_words = sbs_adaptive_state::initial_words;
    v2::state_words_t words = v2::state_initial_words;

    bool buffer(const void *data, UINT bytes, UINT stride, UINT flags, gain_buffer_t &out) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = bytes;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = flags;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = stride;
      D3D11_SUBRESOURCE_DATA initial {data, 0u, 0u};
      return SUCCEEDED(device->CreateBuffer(&desc, data ? &initial : nullptr, &out.buffer)) &&
        (!(flags & D3D11_BIND_SHADER_RESOURCE) ||
          SUCCEEDED(device->CreateShaderResourceView(out.buffer.Get(), nullptr, &out.srv))) &&
        (!(flags & D3D11_BIND_UNORDERED_ACCESS) ||
          SUCCEEDED(device->CreateUnorderedAccessView(out.buffer.Get(), nullptr, &out.uav)));
    }

    bool cbuffer(const void *data, UINT bytes, ComPtr<ID3D11Buffer> &out) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = bytes;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      D3D11_SUBRESOURCE_DATA initial {data, 0u, 0u};
      return SUCCEEDED(device->CreateBuffer(&desc, &initial, &out));
    }

    bool compile(const char *name, ComPtr<ID3D11ComputeShader> &out, const char *entrypoint = "main") {
      ComPtr<ID3DBlob> code, errors;
      const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / name;
      const auto status = D3DCompileFromFile(path.c_str(), nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE, entrypoint, "cs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
      if (FAILED(status)) {
        ADD_FAILURE() << name << ": " << (errors ?
          static_cast<const char *>(errors->GetBufferPointer()) : "no compiler diagnostic");
        return false;
      }
      return SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
        nullptr, &out));
    }

    void unbind() {
      ID3D11ShaderResourceView *srvs[6] {};
      ID3D11UnorderedAccessView *uavs[3] {};
      context->CSSetShaderResources(0u, 6u, srvs);
      context->CSSetUnorderedAccessViews(0u, 3u, uavs, nullptr);
    }

    void SetUp() override {
      D3D_FEATURE_LEVEL level {};
      const D3D_FEATURE_LEVEL requested[] {D3D_FEATURE_LEVEL_11_0};
      ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u,
        requested, 1u, D3D11_SDK_VERSION, &device, &level, &context)));
      ASSERT_TRUE(compile("depth_coordinate_v2_state_resolve_cs.hlsl", state_shader));
      ASSERT_TRUE(compile("depth_coordinate_v2_map_cs.hlsl", map_shader));
      ASSERT_TRUE(compile("depth_coordinate_v2_limit_cs.hlsl", horizontal_shader));
      config.raw_coordinate_scale = v2::model_calibrations.front().raw_coordinate_scale;
      config.collapse_abs_epsilon = v2::collapse_abs_epsilon;
      config.requested_gain = v2::requested_gain_for_config(2.0f);
      config.max_horizontal_slope = v2::max_horizontal_slope;
      config.direct_container_limit = v2::direct_container_limit;
      config.convergence_curve_default = v2::convergence_curve_default;
      config.joint_plane_mode = 3u;
      ASSERT_TRUE(cbuffer(&config, sizeof(config), constants));
      std::array<std::uint32_t, 16u> depth {};
      depth[0] = width;
      depth[1] = 1u;
      depth[11] = width;
      depth[12] = 1u;
      ASSERT_TRUE(cbuffer(depth.data(), sizeof(depth), depth_constants));
      const std::array<std::uint32_t, 20u> zero_owner {};
      ASSERT_TRUE(cbuffer(zero_owner.data(), sizeof(zero_owner), owner_constants));
      const std::array<float, v2::frame_stats_float_count> zero_stats {};
      const std::array<float, 4u> zero_minmax {};
      const std::array<float, width> zero_raw {};
      ASSERT_TRUE(buffer(words.data(), sizeof(words), 16u,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, state));
      ASSERT_TRUE(buffer(zero_stats.data(), sizeof(zero_stats), 16u,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, stats));
      ASSERT_TRUE(buffer(health_words.data(), sizeof(health_words), 16u, D3D11_BIND_SHADER_RESOURCE, health));
      ASSERT_TRUE(buffer(zero_minmax.data(), sizeof(zero_minmax), 16u, D3D11_BIND_SHADER_RESOURCE, minmax));
      ASSERT_TRUE(buffer(zero_raw.data(), sizeof(zero_raw), 4u, D3D11_BIND_SHADER_RESOURCE, raw));
      ASSERT_TRUE(buffer(zero_owner.data(), sizeof(zero_owner), 4u, D3D11_BIND_UNORDERED_ACCESS, owner));
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = 1u;
      desc.MipLevels = desc.ArraySize = 1u;
      desc.SampleDesc.Count = 1u;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.Format = DXGI_FORMAT_R32_FLOAT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &candidate)));
      ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &final)));
      ASSERT_TRUE(SUCCEEDED(device->CreateUnorderedAccessView(candidate.Get(), nullptr, &candidate_uav)));
      ASSERT_TRUE(SUCCEEDED(device->CreateUnorderedAccessView(final.Get(), nullptr, &final_uav)));
      ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(candidate.Get(), nullptr, &candidate_srv)));
      desc.Format = DXGI_FORMAT_R32_UINT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const std::array<std::uint32_t, width> zeros {};
      D3D11_SUBRESOURCE_DATA data {zeros.data(), sizeof(zeros), 0u};
      ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, &data, &exclusion)));
      ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(exclusion.Get(), nullptr, &exclusion_srv)));
    }

    void read_state() {
      D3D11_BUFFER_DESC desc {};
      state.buffer->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> staging;
      ASSERT_TRUE(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)));
      context->CopyResource(staging.Get(), state.buffer.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      ASSERT_TRUE(SUCCEEDED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
      std::memcpy(words.data(), mapped.pData, sizeof(words));
      context->Unmap(staging.Get(), 0u);
    }

    float scalar(std::size_t index) const { return std::bit_cast<float>(words[index]); }

    std::array<float, v2::frame_stats_float_count> measure_quantiles(
        const std::array<float, width> &values) {
      namespace executor = models::host_sbs_v2_gpu;
      std::array<float, v2::frame_stats_float_count> result {};
      ComPtr<ID3D11ComputeShader> moments_shader, frame_shader, histogram_shader, quantile_shader;
      if (!compile("depth_coordinate_v2_moments_cs.hlsl", moments_shader) ||
          !compile("depth_coordinate_v2_frame_resolve_cs.hlsl", frame_shader) ||
          !compile("depth_coordinate_v2_histogram_cs.hlsl", histogram_shader) ||
          !compile("depth_coordinate_v2_quantiles_cs.hlsl", quantile_shader)) return result;
      const std::array<std::uint32_t, 12u> partial_words {};
      const std::array<std::uint32_t, 512u> histogram_words {};
      const std::array<std::uint32_t, 256u> normalization_histogram_words {};
      gain_buffer_t partials, histogram, normalization_histogram;
      if (!buffer(partial_words.data(), sizeof(partial_words), 16u,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, partials) ||
          !buffer(histogram_words.data(), sizeof(histogram_words), 16u,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, histogram) ||
          !buffer(normalization_histogram_words.data(), sizeof(normalization_histogram_words), 4u,
            D3D11_BIND_UNORDERED_ACCESS, normalization_histogram)) return result;
      D3D11_BUFFER_DESC normalization_desc {};
      normalization_desc.ByteWidth = 16u;
      normalization_desc.Usage = D3D11_USAGE_DEFAULT;
      normalization_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      normalization_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
      ComPtr<ID3D11Buffer> normalization;
      ComPtr<ID3D11UnorderedAccessView> normalization_uav;
      if (FAILED(device->CreateBuffer(&normalization_desc, nullptr, &normalization))) return result;
      D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      view.Buffer.NumElements = 4u;
      view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      if (FAILED(device->CreateUnorderedAccessView(normalization.Get(), &view, &normalization_uav)))
        return result;
      std::array<std::uint32_t, 16u> depth {};
      depth[0] = width;
      depth[1] = 1u;
      depth[5] = 256u;
      depth[11] = width;
      depth[12] = 1u;
      context->UpdateSubresource(depth_constants.Get(), 0u, nullptr, depth.data(), 0u, 0u);
      context->UpdateSubresource(constants.Get(), 0u, nullptr, &config, 0u, 0u);
      context->UpdateSubresource(raw.buffer.Get(), 0u, nullptr, values.data(), 0u, 0u);
      const executor::moments_frame_command_t command {
        .constants = {depth_constants.Get(), constants.Get()},
        .moments_shader = moments_shader.Get(),
        .frame_resolve_shader = frame_shader.Get(),
        .raw_depth = raw.srv.Get(),
        .analysis_domain = exclusion_srv.Get(),
        .partials_output = partials.uav.Get(),
        .partials = partials.srv.Get(),
        .frame_stats_output = stats.uav.Get(),
        .minmax_raw_output = normalization_uav.Get(),
        .moments_dispatch = executor::dispatch_command_t::direct(1u, 1u, 1u),
        .frame_resolve_dispatch = executor::dispatch_command_t::direct(1u, 1u, 1u),
        .histogram_shader = histogram_shader.Get(),
        .quantile_shader = quantile_shader.Get(),
        .frame_stats = stats.srv.Get(),
        .histogram_output = histogram.uav.Get(),
        .histogram = histogram.srv.Get(),
        .normalization_histogram_output = normalization_histogram.uav.Get(),
      };
      if (!executor::record_moments_frame(context.Get(), command)) {
        ADD_FAILURE() << "shared executor rejected native quantile test";
        return result;
      }
      D3D11_BUFFER_DESC staging_desc {};
      stats.buffer->GetDesc(&staging_desc);
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = staging_desc.MiscFlags = staging_desc.StructureByteStride = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &staging))) return result;
      context->CopyResource(staging.Get(), stats.buffer.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return result;
      std::memcpy(result.data(), mapped.pData, sizeof(result));
      context->Unmap(staging.Get(), 0u);
      return result;
    }

    std::string state_diagnostic() const {
      std::ostringstream out;
      out << " state_words=";
      for (auto word : words) out << word << ',';
      out << " expected_seal=" << v2::camera_center_integrity_for_state_words(words)
          << " tail_valid=" << v2::adaptive_camera_tail_is_valid(words);
      return out.str();
    }

    void observe(std::uint64_t timestamp_us, float low, float high,
                 bool collapsed = false, bool quantile_valid = true, float near_share = 0.5f) {
      config.joint_observation_timestamp_low = static_cast<std::uint32_t>(timestamp_us);
      config.joint_observation_timestamp_high = static_cast<std::uint32_t>(timestamp_us >> 32u);
      context->UpdateSubresource(constants.Get(), 0u, nullptr, &config, 0u, 0u);
      // Exact two-layer moments let coverage change without moving either surface.
      const float far_share = 1.0f - near_share;
      std::array<float, v2::frame_stats_float_count> frame {low * far_share + high * near_share,
        collapsed ? 0.0f : (high - low) * std::sqrt(near_share * far_share),
        low, high, float(width), float(width), 1.0f, 0.0f};
      {
        frame[v2::frame_stat_percentile_low] = low;
        frame[v2::frame_stat_percentile_high] = high;
        frame[v2::frame_stat_percentile_valid] = quantile_valid ? 1.0f : 0.0f;
        frame[v2::frame_stat_percentile_bin_width] = (high - low) / 256.0f;
      }
      context->UpdateSubresource(stats.buffer.Get(), 0u, nullptr, frame.data(), 0u, 0u);
      context->UpdateSubresource(health.buffer.Get(), 0u, nullptr, health_words.data(), 0u, 0u);
      ID3D11Buffer *cb = constants.Get();
      context->CSSetConstantBuffers(1u, 1u, &cb);
      ID3D11ShaderResourceView *srvs[] {stats.srv.Get(), health.srv.Get()};
      context->CSSetShaderResources(0u, 2u, srvs);
      ID3D11UnorderedAccessView *uav = state.uav.Get();
      context->CSSetUnorderedAccessViews(0u, 1u, &uav, nullptr);
      context->CSSetShader(state_shader.Get(), nullptr, 0u);
      context->Dispatch(1u, 1u, 1u);
      unbind();
      read_state();
    }

    void seed(float low = 0.0f, float high = 4.0f, std::uint64_t first_us = 100000u) {
      observe(first_us, low, high);
      ASSERT_EQ(scalar(v2::frame_valid), 1.0f);
      ASSERT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
    }

    std::vector<float> map_and_limit(float value, bool horizontal = false) {
      std::array<float, width> values;
      values.fill(value);
      return map_field(values, map_shader.Get(), exclusion_srv.Get(), horizontal);
    }

    std::vector<float> map_field(
      const std::array<float, width> &values,
      ID3D11ComputeShader *shader,
      ID3D11ShaderResourceView *analysis_domain,
      bool horizontal = false
    ) {
      context->UpdateSubresource(raw.buffer.Get(), 0u, nullptr, values.data(), 0u, 0u);
      ID3D11Buffer *cbs[] {depth_constants.Get(), constants.Get(), owner_constants.Get()};
      context->CSSetConstantBuffers(0u, 3u, cbs);
      ID3D11ShaderResourceView *srvs[] {raw.srv.Get(), state.srv.Get(), analysis_domain,
        minmax.srv.Get(), nullptr, health.srv.Get()};
      context->CSSetShaderResources(0u, 6u, srvs);
      ID3D11UnorderedAccessView *uavs[] {candidate_uav.Get(), nullptr, owner.uav.Get()};
      context->CSSetUnorderedAccessViews(0u, 3u, uavs, nullptr);
      context->CSSetShader(shader, nullptr, 0u);
      context->Dispatch((width + 15u) / 16u, 1u, 1u);
      unbind();
      ID3D11Texture2D *source = candidate.Get();
      if (horizontal) {
        ID3D11ShaderResourceView *input = candidate_srv.Get();
        ID3D11UnorderedAccessView *output = final_uav.Get();
        context->CSSetShaderResources(0u, 1u, &input);
        context->CSSetUnorderedAccessViews(0u, 1u, &output, nullptr);
        context->CSSetShader(horizontal_shader.Get(), nullptr, 0u);
        context->Dispatch(1u, 1u, 1u);
        unbind();
        source = final.Get();
      }
      D3D11_TEXTURE2D_DESC desc {};
      source->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return {};
      context->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return {};
      std::vector<float> result(width);
      std::memcpy(result.data(), mapped.pData, width * sizeof(float));
      context->Unmap(staging.Get(), 0u);
      return result;
    }
  };
}

TEST_F(HostSbsAdaptiveCameraGpuTest, CompactDomainClampsPaddedMapAndCoordinateExactly) {
  namespace gpu = models::host_sbs_v2_gpu;
  seed(-2.0f, 4.0f);
  constexpr UINT left = 5u, right = width - 9u;
  std::array<std::uint32_t, 16u> depth {};
  depth[0] = width;
  depth[1] = 1u;
  depth[9] = left;
  depth[11] = right;
  depth[12] = 1u;
  context->UpdateSubresource(depth_constants.Get(), 0u, nullptr, depth.data(), 0u, 0u);
  std::array<std::uint32_t, width> mask {};
  std::array<float, width> values {};
  for (UINT x = 0u; x < width; ++x) {
    mask[x] = x < left || x >= right ? 1u : 0u;
    values[x] = mask[x] ? 123.0f : static_cast<float>(x) / 8.0f - 2.0f;
  }
  values[left + 1u] = -0.0f;
  values[left + 2u] = std::numeric_limits<float>::infinity();
  values[left + 3u] = std::numeric_limits<float>::quiet_NaN();
  context->UpdateSubresource(exclusion.Get(), 0u, nullptr, mask.data(), sizeof(mask), 0u);

  gain_buffer_t compact;
  gpu::analysis_domain_record_t domain {
    .valid = 1u, .width = width, .height = 1u, .left = left, .right = right, .bottom = 1u,
  };
  ASSERT_TRUE(buffer(&domain, sizeof(domain), sizeof(domain), D3D11_BIND_SHADER_RESOURCE, compact));
  ComPtr<ID3D11ComputeShader> compact_map, coordinate, compact_coordinate;
  ASSERT_TRUE(compile("depth_coordinate_v2_map_cs.hlsl", compact_map, "domain_main"));
  ASSERT_TRUE(compile("depth_coordinate_v2_map_cs.hlsl", coordinate, "coordinate_main"));
  ASSERT_TRUE(compile("depth_coordinate_v2_map_cs.hlsl", compact_coordinate, "domain_coordinate_main"));
  for (const auto &[control_shader, compact_shader] : {
         std::pair {map_shader.Get(), compact_map.Get()}, std::pair {coordinate.Get(), compact_coordinate.Get()}}) {
    const auto expected = map_field(values, control_shader, exclusion_srv.Get());
    const auto actual = map_field(values, compact_shader, compact.srv.Get());
    ASSERT_EQ(expected.size(), width);
    ASSERT_EQ(actual.size(), width);
    EXPECT_EQ(std::memcmp(expected.data(), actual.data(), sizeof(values)), 0);
    EXPECT_NE(actual.front(), actual.back());
    EXPECT_EQ(actual.front(), actual[left]);
    EXPECT_EQ(actual.back(), actual[right - 1u]);
  }

  ++domain.left; // Still a valid rectangle, but it belongs to different depth constants.
  context->UpdateSubresource(compact.buffer.Get(), 0u, nullptr, &domain, 0u, 0u);
  for (auto *shader : {compact_map.Get(), compact_coordinate.Get()}) {
    const auto rejected = map_field(values, shader, compact.srv.Get());
    ASSERT_EQ(rejected.size(), width);
    EXPECT_TRUE(std::all_of(rejected.begin(), rejected.end(), [](float x) {
      return std::bit_cast<std::uint32_t>(x) == 0u;
    }));
  }
}

TEST_F(HostSbsAdaptiveCameraGpuTest, CapsCurrentNearPixelsWhileOnlyScaleAdapts) {
  seed(0.0f, 4.0f, 850000u);
  const float old_gain = scalar(v2::inverse_scale);
  observe(950000u, 0.0f, 400.0f);
  EXPECT_NEAR(scalar(v2::inverse_scale), old_gain * std::exp(-std::log(2.0f) * .1f), 2.0e-7f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 200.0f);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  for (const bool horizontal : {false, true}) {
    const auto field = map_and_limit(400.0f, horizontal);
    ASSERT_EQ(field.size(), width);
    for (float value : field) {
      EXPECT_TRUE(std::isfinite(value));
      EXPECT_LE(std::abs(value), v2::direct_container_limit);
      EXPECT_FLOAT_EQ(value, v2::direct_container_limit);
    }
  }
}

TEST_F(HostSbsAdaptiveCameraGpuTest, ForegroundCoverageMovesZeroWithoutChangingRelief) {
  observe(100000u, 0.0f, 8.0f, false, true, 0.75f);
  ASSERT_EQ(scalar(v2::frame_valid), 1.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 5.0f);  // mean 6, midpoint 4
  EXPECT_FLOAT_EQ(scalar(v2::gain_seed_mean_zero), 5.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), 0.25f);
  const auto near_field = map_and_limit(8.0f);
  const auto far_field = map_and_limit(0.0f);
  ASSERT_EQ(near_field.size(), width);
  ASSERT_EQ(far_field.size(), width);
  EXPECT_NEAR(near_field.front(), 0.75f * config.requested_gain, 1e-7f);
  EXPECT_NEAR(near_field.front() - far_field.front(), 2.0f * config.requested_gain, 1e-7f);

  observe(200000u, 0.0f, 8.0f, false, true, 0.875f);
  EXPECT_FLOAT_EQ(scalar(v2::gain_target_zero), 6.0f);  // correction capped at one
  EXPECT_FLOAT_EQ(scalar(v2::center), 6.0f);
  observe(300000u, 0.0f, 8.0f, false, true, 0.25f);
  EXPECT_FLOAT_EQ(scalar(v2::gain_target_zero), 2.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 2.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), 0.25f);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
}

TEST_F(HostSbsAdaptiveCameraGpuTest, GapAndBadClocksEarnNoCatchupAcrossLowWordRollover) {
  const std::uint64_t first = 0xffffffffull - 350000ull;
  seed(0.0f, 4.0f, first);
  const auto last = first;
  float held_gain = scalar(v2::inverse_scale);
  EXPECT_EQ(words[v2::gain_last_observation_high], 0u);
  observe(last + 300000u, 0.0f, 40.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 20.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held_gain);
  observe(last + 400000u, 0.0f, 40.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 20.0f);
  EXPECT_LT(scalar(v2::inverse_scale), held_gain);
  const float held_zero = scalar(v2::center);
  held_gain = scalar(v2::inverse_scale);
  EXPECT_NE(words[v2::gain_last_observation_high], 0u);
  for (const auto clock : {std::uint64_t(0u), last + 400000u, last + 399999u}) {
    observe(clock, 20.0f, 60.0f);
    EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.0f);
    EXPECT_FLOAT_EQ(scalar(v2::center), held_zero);
    EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held_gain);
    EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  }
  observe(last + 500000u, 0.0f, 40.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), held_zero);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held_gain);
  observe(last + 600000u, 0.0f, 40.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), held_zero);
  EXPECT_LT(scalar(v2::inverse_scale), held_gain);
}

TEST_F(HostSbsAdaptiveCameraGpuTest, CollapseFailsFlatAndSignedDepthRetainsCamera) {
  seed(-2.0f, 4.0f); // Finite negative values remain part of the mean zero.
  EXPECT_FLOAT_EQ(scalar(v2::center), 1.0f);
  const float held = scalar(v2::inverse_scale);
  observe(950000u, 0.0f, 4.0f, true);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held);
  const auto field = map_and_limit(2.0f);
  ASSERT_EQ(field.size(), width);
  EXPECT_TRUE(std::all_of(field.begin(), field.end(), [](float value) { return value == 0.0f; }));
  observe(1050000u, -4.0f, -2.0f);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 1.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
}

TEST_F(HostSbsAdaptiveCameraGpuTest, TailTamperingCannotAuthorizeOrPreservePseudoCamera) {
  seed();
  const auto valid = words;
  for (std::size_t index = v2::gain_last_observation_low; index < v2::state_float_count; ++index) {
    auto corrupt = valid;
    corrupt[index] ^= 1u;
    EXPECT_FALSE(v2::parallax_state_words_are_authenticated(corrupt, config.raw_coordinate_scale, 3u)) << index;
  }
  words[v2::gain_pending_floor_ratio_bits] = 1u;
  words[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(words);
  EXPECT_FALSE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  context->UpdateSubresource(state.buffer.Get(), 0u, nullptr, words.data(), 0u, 0u);
  observe(950000u, 0.0f, 8.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), 0.25f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 4.0f);
  EXPECT_EQ(words[v2::gain_seed_count], 1u);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
}

TEST_F(HostSbsAdaptiveCameraGpuTest, MissingQuantileAuthorityCannotFallBackToExtrema) {
  seed();
  const float held_zero = scalar(v2::center), held_inverse = scalar(v2::inverse_scale);
  observe(200000u, -100.0f, 100.0f, false, false);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), held_zero);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held_inverse);
  const auto field = map_and_limit(100.0f);
  ASSERT_EQ(field.size(), width);
  EXPECT_TRUE(std::all_of(field.begin(), field.end(), [](float value) { return value == 0.0f; }));
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  observe(300000u, -100.0f, 100.0f);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 1.0f);
  // Valid percentiles restore current placement immediately. Scale only rearms.
  EXPECT_FLOAT_EQ(scalar(v2::center), 0.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), held_inverse);
}

TEST_F(HostSbsAdaptiveCameraGpuTest, RemovedCameraModesCannotAuthorizeGeometry) {
  for (const std::uint32_t mode : {0u, 1u, 2u, 4u, 0xffffffffu}) {
    config.joint_plane_mode = mode;
    observe(100000u, 0.0f, 4.0f);
    EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.0f);
    EXPECT_EQ(words[v2::renderer_authorization_bits], 0u);
    const auto field = map_and_limit(3.0f);
    ASSERT_EQ(field.size(), width);
    EXPECT_TRUE(std::all_of(field.begin(), field.end(), [](float value) { return value == 0.0f; }));
  }
}

TEST_F(HostSbsAdaptiveCameraGpuTest, HorizontalPadChangesShallowReliefOnOneObservation) {
  seed(0.0f, 2.0f);
  const auto initial = map_and_limit(2.0f, true);
  ASSERT_EQ(initial.size(), width);
  EXPECT_NEAR(initial.front(), 0.00375f, 1e-7f);
  std::uint64_t now = 100000u;
  for (const float strength : {3.5f, 1.5f, 2.5f, 3.0f, 2.0f}) {
    SCOPED_TRACE(strength);
    config.coordinate_reserved1 = config.requested_gain;
    config.requested_gain = v2::requested_gain_for_config(strength);
    // Only one refreshed root is available after a pause.
    now += 500000u;
    observe(now, 0.0f, 2.0f);
    ASSERT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
    EXPECT_EQ(words[v2::gain_seed_first_low], 100000u);
    const float floor = 3.0f - 0.5f * strength;
    EXPECT_NEAR(scalar(v2::inverse_scale), 1.0f / floor, 2e-6f);
    EXPECT_FLOAT_EQ(scalar(v2::center), 1.0f);
    const auto near_field = map_and_limit(2.0f, true);
    ASSERT_EQ(near_field.size(), width);
    EXPECT_NEAR(near_field.front(), config.requested_gain / floor, 1e-7f);
    if (strength == 3.5f) {
      EXPECT_NEAR(near_field.front() / initial.front(), 2.8f, 1e-5f);
    }
  }
}

TEST_F(HostSbsAdaptiveCameraGpuTest, PadFloorSurvivesInvalidObservationsUntilOneValidFrame) {
  seed(0.f, 2.f);
  config.coordinate_reserved1 = config.requested_gain;
  config.requested_gain = v2::requested_gain_for_config(3.5f);
  observe(200000u, 0.f, 2.f, false, false);
  config.coordinate_reserved1 = 0.f;
  observe(300000u, 0.f, 2.f, false, false);
  ASSERT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), .5f);
  EXPECT_NE(words[v2::gain_pending_floor_ratio_bits], 0u);
  observe(900000u, 0.f, 2.f);
  ASSERT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  EXPECT_NEAR(scalar(v2::inverse_scale), .8f, 2e-6f);
  EXPECT_EQ(words[v2::gain_pending_floor_ratio_bits], 0u);
}

TEST_F(HostSbsAdaptiveCameraGpuTest, WideSceneKeepsDivisorAndVerticalPadOnlyTranslates) {
  seed(0.0f, 8.0f);
  config.coordinate_reserved1 = config.requested_gain;
  config.requested_gain = v2::requested_gain_for_config(3.5f);
  observe(120000u, 0.0f, 8.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), 0.25f);
  const auto near_field = map_and_limit(8.0f, true);
  ASSERT_EQ(near_field.size(), width);
  EXPECT_NEAR(near_field.front(), config.requested_gain, 1e-7f);
  config.coordinate_reserved1 = 0.0f;
  config.coordinate_reserved0 = 0.4f;
  observe(140000u, 0.0f, 8.0f);
  const auto shifted = map_and_limit(8.0f, true);
  const auto far_field = map_and_limit(0.0f, true);
  ASSERT_EQ(shifted.size(), width);
  ASSERT_EQ(far_field.size(), width);
  EXPECT_NEAR(shifted.front(), 1.4f * config.requested_gain, 1e-7f);
  EXPECT_NEAR(shifted.front() - far_field.front(), 2.0f * config.requested_gain, 1e-7f);
  config.coordinate_reserved0 = 0.8f;
  observe(160000u, 0.0f, 8.0f);
  const auto closer = map_and_limit(8.0f, true);
  ASSERT_EQ(closer.size(), width);
  EXPECT_NEAR(closer.front() - near_field.front(), 2.f * (shifted.front() - near_field.front()), 1e-7f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), 0.25f);
  config.coordinate_reserved0 = 0.81f;
  observe(180000u, 0.0f, 8.0f);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.0f);
}

TEST_F(HostSbsAdaptiveCameraGpuTest, HostMeanAdapterStartsImmediatelyWithModelAmplitudePrior) {
  config.joint_plane_mode = 3u;
  observe(100000u, 10.0f, 14.0f);
  ASSERT_FLOAT_EQ(scalar(v2::frame_valid), 1.0f);
  EXPECT_EQ(words[v2::gain_seed_count], 1u);
  EXPECT_FLOAT_EQ(scalar(v2::center), 12.0f);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), 1.0f / config.raw_coordinate_scale);
  EXPECT_FLOAT_EQ(scalar(v2::gain_display_limit), v2::direct_container_limit);
  ASSERT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  auto zero = map_and_limit(12.0f);
  ASSERT_EQ(zero.size(), width);
  EXPECT_FLOAT_EQ(zero.front(), 0.0f);
  auto foreground = map_and_limit(13.0f);
  ASSERT_EQ(foreground.size(), width);
  EXPECT_NEAR(foreground.front(), config.requested_gain / config.raw_coordinate_scale, 1.0e-7f);
}

TEST_F(HostSbsAdaptiveCameraGpuTest, UniformDepthOffsetsCancelOnTheSameFrameEvenAfterAGap) {
  config.joint_plane_mode = 3u;
  observe(100000u, 0.0f, 4.0f);
  const auto original = map_and_limit(3.0f);
  ASSERT_EQ(original.size(), width);
  observe(200000u, 10.0f, 14.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 12.0f);
  EXPECT_EQ(map_and_limit(13.0f), original);
  observe(600000u, 100.0f, 104.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 102.0f);
  EXPECT_EQ(map_and_limit(103.0f), original);
  observe(700000u, 100.0f, 104.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 102.0f);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
  observe(700000u, 200.0f, 204.0f);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 0.0f);
  EXPECT_FLOAT_EQ(scalar(v2::center), 102.0f);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
}

TEST_F(HostSbsAdaptiveCameraGpuTest, HostMeanAdapterIsLinearUntilHardRepresentationLimit) {
  config.joint_plane_mode = 3u;
  observe(100000u, 0.0f, 4.0f);
  const float inverse = scalar(v2::inverse_scale);
  const float original_zero = scalar(v2::center);
  // Place the samples at normalized coordinates +2, +3 and -2 for the calibrated divisor.
  const float divisor = std::max(2.0f, config.raw_coordinate_scale);
  ASSERT_FLOAT_EQ(inverse, 1.0f / divisor);
  const float foreground_depth = original_zero + 2.0f * divisor;
  const float nearer_depth = original_zero + 3.0f * divisor;
  const auto foreground = map_and_limit(foreground_depth);
  const auto nearer = map_and_limit(nearer_depth);
  const auto background = map_and_limit(original_zero - 2.0f * divisor);
  ASSERT_EQ(foreground.size(), width);
  ASSERT_EQ(nearer.size(), width);
  ASSERT_EQ(background.size(), width);
  EXPECT_NEAR(foreground.front(), config.requested_gain * 2.0f, 1.0e-8f);
  EXPECT_NEAR(nearer.front(), config.requested_gain * 3.0f, 1.0e-8f);
  EXPECT_NEAR(background.front(), -config.requested_gain * 2.0f, 1.0e-8f);
  EXPECT_GT(nearer.front(), foreground.front());
  const float separation = nearer.front() - foreground.front();

  // A genuine next-clock observation moves zero while its spread, D and artistic gain stay fixed.
  // This must translate uncapped disparities equally, preserving foreground separation.
  observe(200000u, 10.0f, 14.0f);
  ASSERT_GT(scalar(v2::center), original_zero);
  EXPECT_FLOAT_EQ(scalar(v2::inverse_scale), inverse);
  const auto shifted_foreground = map_and_limit(foreground_depth);
  const auto shifted_nearer = map_and_limit(nearer_depth);
  ASSERT_EQ(shifted_foreground.size(), width);
  ASSERT_EQ(shifted_nearer.size(), width);
  EXPECT_NEAR(shifted_nearer.front() - shifted_foreground.front(), separation, 1.0e-8f);
  const float expected_translation =
    -config.requested_gain * (scalar(v2::center) - original_zero) * inverse;
  EXPECT_NEAR(shifted_foreground.front() - foreground.front(), expected_translation, 1.0e-8f);
  EXPECT_NEAR(shifted_nearer.front() - nearer.front(), expected_translation, 1.0e-8f);

  for (const bool horizontal : {false, true}) {
    const auto capped_near = map_and_limit(1000.0f, horizontal);
    const auto capped_far = map_and_limit(-1000.0f, horizontal);
    ASSERT_EQ(capped_near.size(), width);
    ASSERT_EQ(capped_far.size(), width);
    for (UINT index = 0u; index < width; ++index) {
      EXPECT_FLOAT_EQ(capped_near[index], v2::direct_container_limit);
      EXPECT_FLOAT_EQ(capped_far[index], -v2::direct_container_limit);
    }
  }
  EXPECT_FLOAT_EQ(scalar(v2::gain_display_limit), v2::direct_container_limit);

  // Shift raw and zero together on a fresh genuine acquisition; their coordinate is unchanged.
  words = v2::state_initial_words;
  context->UpdateSubresource(state.buffer.Get(), 0u, nullptr, words.data(), 0u, 0u);
  observe(300000u, 10.0f, 14.0f);
  const auto translated_coordinate = map_and_limit(foreground_depth + 10.0f);
  ASSERT_EQ(translated_coordinate.size(), width);
  EXPECT_NEAR(translated_coordinate.front(), foreground.front(), 1.0e-8f);
  observe(400000u, -14.0f, -10.0f);
  EXPECT_FLOAT_EQ(scalar(v2::frame_valid), 1.0f);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(words, config.raw_coordinate_scale, 3u));
}

TEST_F(HostSbsAdaptiveCameraGpuTest, NativeHostQuantilesExcludeSparseTailsAndAdmitSignedDepth) {
  config.joint_plane_mode = 3u;
  std::array<float, width> values {};
  for (UINT index = 0u; index < width; ++index) values[index] = index < width / 2u ? 10.0f : 14.0f;
  values[0] = -10.0f;
  values[width - 1u] = 30.0f;
  auto measured = measure_quantiles(values);
  ASSERT_FLOAT_EQ(measured[v2::frame_stat_valid], 1.0f);
  ASSERT_FLOAT_EQ(measured[v2::frame_stat_percentile_valid], 1.0f);
  const float bin = measured[v2::frame_stat_percentile_bin_width];
  EXPECT_GE(measured[v2::frame_stat_percentile_low], 10.0f - bin);
  EXPECT_LE(measured[v2::frame_stat_percentile_low], 10.0f);
  EXPECT_GE(measured[v2::frame_stat_percentile_high], 14.0f);
  EXPECT_LE(measured[v2::frame_stat_percentile_high], 14.0f + bin);
  EXPECT_GT(measured[v2::frame_stat_percentile_low], measured[v2::frame_stat_minimum]);
  EXPECT_LT(measured[v2::frame_stat_percentile_high], measured[v2::frame_stat_maximum]);
  for (UINT index = 0u; index < width; ++index) values[index] = index < width / 2u ? -14.0f : -10.0f;
  measured = measure_quantiles(values);
  ASSERT_FLOAT_EQ(measured[v2::frame_stat_percentile_valid], 1.0f);
  EXPECT_FLOAT_EQ(measured[v2::frame_stat_mean], -12.0f);
  EXPECT_LE(measured[v2::frame_stat_percentile_high], -10.0f);
}

TEST_F(HostSbsAdaptiveCameraGpuTest, NativeHostQuantilesFailClosedOnNonfiniteContent) {
  config.joint_plane_mode = 3u;
  std::array<float, width> values {};
  values.fill(12.0f);
  values[0] = std::numeric_limits<float>::quiet_NaN();
  const auto measured = measure_quantiles(values);
  EXPECT_FLOAT_EQ(measured[v2::frame_stat_valid], 0.0f);
  EXPECT_FLOAT_EQ(measured[v2::frame_stat_percentile_valid], 0.0f);
  EXPECT_FLOAT_EQ(measured[v2::frame_stat_percentile_low], 0.0f);
  EXPECT_FLOAT_EQ(measured[v2::frame_stat_percentile_high], 0.0f);
  EXPECT_FLOAT_EQ(measured[v2::frame_stat_percentile_bin_width], 0.0f);
}
