/**
 * @file tests/unit/test_host_sbs_near_identical_detector_gpu_fixture.h
 * @brief The D3D11 fixture and inputs of the near-identical detector GPU tests.
 */

#pragma once

#include <gtest/gtest.h>

#include <src/cuda_conditional_graph.h>
#include <src/host_sbs/shader_cache.h>
#include <src/prod_zipdepth_convex2x.h>
#include <src/video_depth_estimator.h>
#include <tests/fixtures/host_sbs_depth_state.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <src/generated/sbs_adaptive_state_contract.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;

  constexpr UINT field_width = 112u;
  constexpr UINT field_height = 96u;
  constexpr UINT field_texels = field_width * field_height;
  constexpr UINT tile_group_width = (field_width + 15u) / 16u;
  constexpr UINT tile_group_height = (field_height + 15u) / 16u;
  constexpr UINT tile_group_count = tile_group_width * tile_group_height;
  constexpr models::depth_tensor_content_rect_t content {0u, 0u, 97u, 81u};
  constexpr UINT subtitle_field_width = 770u;
  constexpr UINT subtitle_field_height = 434u;
  constexpr UINT subtitle_tile_group_width =
    (subtitle_field_width + 15u) / 16u;
  constexpr UINT subtitle_tile_group_height =
    (subtitle_field_height + 15u) / 16u;
  constexpr models::depth_tensor_content_rect_t subtitle_content {
    0u, 0u, subtitle_field_width, subtitle_field_height,
  };
  constexpr std::uint64_t baseline_frame_id = 0x12345678ffffffffull;
  constexpr std::uint64_t current_frame_id = 0x1234567900000000ull;
  constexpr std::uint64_t domain_tag = 0xfedcba9876543210ull;
  constexpr std::uint64_t request_token = 0x13579bdf2468ace0ull;
  constexpr std::uint64_t owner_observation_timestamp_us = 1'000'000u;
  constexpr std::uint64_t current_observation_timestamp_us =
    owner_observation_timestamp_us + 99'999u;

  using decision_words_t =
    std::array<std::uint32_t, models::near_identical_gpu_decision_word_count>;
  using tile_evidence_t = std::array<std::uint32_t, 4>;
  using tile_records_t = std::array<tile_evidence_t, tile_group_count>;

  // What the history pass finds in its outputs, so that a test can tell a word it left alone.
  constexpr float held_float = -73.25f;
  constexpr std::uint32_t held_uint = 0xa5a5c3c3u;

  struct history_request_t {
    std::uint64_t frame_id = baseline_frame_id;
    std::uint64_t observation_timestamp_us = owner_observation_timestamp_us;
    models::depth_tensor_content_rect_t tensor_content = content;
    std::array<float, sbs_adaptive_state::word_count> health = sbs_adaptive_state::initial_values;
    std::uint32_t stream_frame_delta = 0u;
    std::uint32_t expected_work = 0u;
    bool skip_input = false;
    // Dispatch from the groups of the decision record, as the host does for a root the GPU decides.
    bool from_decision = false;
  };

  struct history_result_t {
    std::vector<float> previous_model_input;
    std::array<std::uint32_t, models::near_identical_history_owner_word_count> owner {};
    std::array<float, sbs_adaptive_state::word_count> health {};
  };

  constexpr std::size_t word(const models::near_identical_gpu_decision_word_e value) {
    return models::near_identical_gpu_decision_word_index(value);
  }

  tile_records_t classify_model_inputs(
    const std::span<const float> current,
    const std::span<const float> previous,
    const models::depth_tensor_content_rect_t tensor_content,
    const std::span<const std::uint32_t> exclusion = {}
  ) {
    tile_records_t records {};
    if (current.size() != 3u * field_texels || previous.size() != current.size() ||
        (!exclusion.empty() && exclusion.size() != field_texels)) {
      return records;
    }
    constexpr std::array standard_deviation {0.229f, 0.224f, 0.225f};
    for (UINT y = 0u; y < field_height; ++y) {
      for (UINT x = 0u; x < field_width; ++x) {
        const auto index = static_cast<std::size_t>(y) * field_width + x;
        const bool admitted =
          x >= tensor_content.left && x < tensor_content.right &&
          y >= tensor_content.top && y < tensor_content.bottom &&
          (exclusion.empty() || exclusion[index] == 0u);
        if (!admitted) {
          continue;
        }
        auto &tile = records[(y / 16u) * tile_group_width + x / 16u];
        ++tile[0];
        bool finite = true;
        float maximum_delta = 0.0f;
        for (UINT channel = 0u; channel < 3u; ++channel) {
          const auto channel_index = index + channel * field_texels;
          finite = finite && std::isfinite(current[channel_index]) &&
                   std::isfinite(previous[channel_index]);
          maximum_delta = std::max(
            maximum_delta,
            std::abs(current[channel_index] - previous[channel_index]) *
              standard_deviation[channel]
          );
        }
        if (!finite) {
          ++tile[3];
        } else {
          tile[1] += maximum_delta >= 1.0f / 64.0f ? 1u : 0u;
          tile[2] += maximum_delta >= 0.20f ? 1u : 0u;
        }
      }
    }
    return records;
  }

  // The tagged depth-health state at its CPU-initialized values.
  std::array<float, sbs_adaptive_state::word_count> health_state() {
    return sbs_adaptive_state::initial_values;
  }

  class near_identical_gpu_fixture_t {
  public:
    enum class initialize_result_e {ready, d3d_unavailable, failed};

    initialize_result_e initialize(std::string &error, const bool hardware = false) {
      constexpr D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
      D3D_FEATURE_LEVEL actual {};
      const auto status = D3D11CreateDevice(
        nullptr,
        hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
        nullptr,
        0u,
        requested,
        static_cast<UINT>(std::size(requested)),
        D3D11_SDK_VERSION,
        &device_,
        &actual,
        &context_
      );
      if (FAILED(status) || actual < D3D_FEATURE_LEVEL_11_0) {
        error = "Selected D3D11 feature level 11 device is unavailable";
        return initialize_result_e::d3d_unavailable;
      }
      const std::filesystem::path shader_path =
        SUNSHINE_SHADERS_DIR "/host_sbs_near_identical_detector_cs.hlsl";
      const std::filesystem::path preprocess_path =
        SUNSHINE_SHADERS_DIR "/rgb_to_nchw_cs.hlsl";
      const std::filesystem::path fused_preprocess_path =
        SUNSHINE_SHADERS_DIR "/rgb_to_nchw_near_identical_cs.hlsl";
      const std::filesystem::path history_path =
        SUNSHINE_SHADERS_DIR "/depth_field_history_cs.hlsl";
      if (!compile(preprocess_path, "main", preprocess_shader_, error) ||
          !compile_specialized_oracle(error) ||
          !compile(fused_preprocess_path, "fused_main", fused_preprocess_shader_, error) ||
          !compile(fused_preprocess_path, "fused_tiled_main", tiled_preprocess_shader_, error) ||
          !compile(fused_preprocess_path, "fused_domain_main", domain_preprocess_shader_, error) ||
          !compile(fused_preprocess_path, "fused_tiled_domain_main", tiled_domain_preprocess_shader_, error) ||
          !compile(history_path, "main", history_shader_, error) ||
          !compile(shader_path, "resolve_main", resolve_shader_, error) ||
          !compile(shader_path, "finalize_main", finalize_shader_, error)) {
        return initialize_result_e::failed;
      }

      D3D11_BUFFER_DESC constants_desc {};
      constants_desc.ByteWidth = 16u * sizeof(std::uint32_t);
      constants_desc.Usage = D3D11_USAGE_DEFAULT;
      constants_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &depth_constants_))) {
        error = "could not create depth constant buffer";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 20u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &detector_constants_))) {
        error = "could not create detector constant buffers";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 4u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &source_region_constants_))) {
        error = "could not create source-region constant buffer";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 8u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &text_mask_constants_))) {
        error = "could not create text mask finalizer constant buffer";
        return initialize_result_e::failed;
      }
      const auto create_fused_mode = [&] (
                                       const std::uint32_t enabled,
                                       ComPtr<ID3D11Buffer> &buffer
                                     ) {
        const std::array<std::uint32_t, 4u> constants {enabled, 0u, 0u, 0u};
        D3D11_BUFFER_DESC desc {};
        desc.ByteWidth = static_cast<UINT>(sizeof(constants));
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA data {constants.data(), 0u, 0u};
        return SUCCEEDED(device_->CreateBuffer(&desc, &data, &buffer));
      };
      if (!create_fused_mode(0u, fused_force_constants_) ||
          !create_fused_mode(1u, fused_compare_constants_)) {
        error = "could not create fused preprocess mode buffers";
        return initialize_result_e::failed;
      }
      if (!create_structured_output(
            tile_group_count,
            4u * sizeof(std::uint32_t),
            tile_buffer_,
            tile_srv_,
            tile_uav_
          ) ||
          !create_structured_output(
            static_cast<UINT>(models::near_identical_history_owner_word_count),
            sizeof(std::uint32_t),
            history_owner_buffer_,
            history_owner_srv_,
            history_owner_uav_
          )) {
        error = "could not create near-identical GPU buffers";
        return initialize_result_e::failed;
      }
      if (!create_raw_decision_buffer()) {
        error = "could not create near-identical GPU buffers";
        return initialize_result_e::failed;
      }
      if (!create_history_resources(error)) {
        return initialize_result_e::failed;
      }
      D3D11_BUFFER_DESC staging_desc {};
      decision_buffer_->GetDesc(&staging_desc);
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      if (FAILED(device_->CreateBuffer(&staging_desc, nullptr, &decision_staging_))) {
        error = "could not create decision staging buffer";
        return initialize_result_e::failed;
      }
      return initialize_result_e::ready;
    }

    struct preprocess_result_t {
      std::vector<float> tensor;
      std::vector<std::uint32_t> exclusion;
      tile_records_t tiles {};
    };

    bool run_history(
      const std::span<const float> current_model_input,
      const models::depth_coordinate_v2::state_words_t &state,
      history_result_t &result,
      std::string &error,
      const history_request_t &request = {}
    ) {
      if (current_model_input.size() != 3u * field_texels) {
        error = "invalid history input shape";
        return false;
      }
      const std::vector<float> held_model(3u * field_texels, held_float);
      std::array<std::uint32_t, models::near_identical_history_owner_word_count> held_owner {};
      held_owner.fill(held_uint);
      const auto upload = [this](const ComPtr<ID3D11Buffer> &buffer, const auto &values) {
        context_->UpdateSubresource(buffer.Get(), 0u, nullptr, values.data(), 0u, 0u);
      };
      upload(state_buffer_, state);
      upload(current_model_buffer_, current_model_input);
      upload(previous_model_buffer_, held_model);
      upload(history_owner_buffer_, held_owner);
      upload(health_buffer_, request.health);

      update_depth_constants(request.tensor_content);
      update_detector_constants(
        request.skip_input ? models::near_identical_history_skip_input : 0u,
        0u, 0u, request.frame_id, 0u, 0u, request.observation_timestamp_us,
        request.stream_frame_delta, request.expected_work
      );
      ID3D11Buffer *constants[2] = {depth_constants_.Get(), detector_constants_.Get()};
      ID3D11ShaderResourceView *inputs[2] = {state_srv_.Get(), current_model_srv_.Get()};
      ID3D11UnorderedAccessView *outputs[3] = {
        previous_model_uav_.Get(), history_owner_uav_.Get(), health_uav_.Get(),
      };
      context_->CSSetShader(history_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 2u, inputs);
      context_->CSSetUnorderedAccessViews(0u, 3u, outputs, nullptr);
      if (request.from_decision) {
        context_->DispatchIndirect(
          decision_buffer_.Get(), models::near_identical_gpu_infer_grid16_byte_offset
        );
      } else {
        context_->Dispatch(tile_group_width, tile_group_height, 1u);
      }
      unbind(2u, 3u, 2u);
      return read_buffer(
               previous_model_buffer_.Get(), result.previous_model_input, 3u * field_texels, error
             ) &&
             read_buffer(history_owner_buffer_.Get(), result.owner, error) &&
             read_buffer(health_buffer_.Get(), result.health, error);
    }

    bool run_preprocess_and_tile_evidence(
      const bool fused,
      const std::span<const std::array<float, 4>> source,
      const UINT source_width,
      const UINT source_height,
      const std::array<std::uint32_t, 4> source_region,
      const models::depth_tensor_content_rect_t tensor_content,
      const std::span<const float> previous,
      preprocess_result_t &result,
      std::string &error,
      const bool evidence_enabled = true,
      const bool tiled = false,
      const bool compact_domain = false,
      const bool invalid_content_reserved = false
    ) {
      if (source.size() != static_cast<std::size_t>(source_width) * source_height ||
          previous.size() != 3u * field_texels || (compact_domain && !fused)) {
        error = "invalid preprocess parity input size";
        return false;
      }

      D3D11_TEXTURE2D_DESC input_desc {};
      input_desc.Width = source_width;
      input_desc.Height = source_height;
      input_desc.MipLevels = 1u;
      input_desc.ArraySize = 1u;
      input_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      input_desc.SampleDesc.Count = 1u;
      input_desc.Usage = D3D11_USAGE_IMMUTABLE;
      input_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      D3D11_SUBRESOURCE_DATA input_data {
        source.data(), source_width * static_cast<UINT>(sizeof(source.front())), 0u
      };
      ComPtr<ID3D11Texture2D> input_texture;
      ComPtr<ID3D11ShaderResourceView> input_srv;
      if (FAILED(device_->CreateTexture2D(&input_desc, &input_data, &input_texture)) ||
          FAILED(device_->CreateShaderResourceView(
            input_texture.Get(), nullptr, &input_srv
          ))) {
        error = "could not create preprocess parity source texture";
        return false;
      }

      ComPtr<ID3D11Buffer> tensor_buffer;
      ComPtr<ID3D11ShaderResourceView> tensor_srv;
      ComPtr<ID3D11UnorderedAccessView> tensor_uav;
      ComPtr<ID3D11Buffer> previous_buffer;
      ComPtr<ID3D11ShaderResourceView> previous_srv;
      if (!create_structured_output(
            3u * field_texels,
            sizeof(float),
            tensor_buffer,
            tensor_srv,
            tensor_uav
          ) ||
          !create_structured_srv(
            previous, sizeof(float), previous_buffer, previous_srv
          )) {
        error = "could not create preprocess parity structured buffers";
        return false;
      }

      D3D11_TEXTURE2D_DESC exclusion_desc {};
      exclusion_desc.Width = field_width;
      exclusion_desc.Height = field_height;
      exclusion_desc.MipLevels = 1u;
      exclusion_desc.ArraySize = 1u;
      exclusion_desc.Format = DXGI_FORMAT_R32_UINT;
      exclusion_desc.SampleDesc.Count = 1u;
      exclusion_desc.Usage = D3D11_USAGE_DEFAULT;
      exclusion_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      ComPtr<ID3D11Texture2D> exclusion_texture;
      ComPtr<ID3D11UnorderedAccessView> exclusion_uav;
      if (FAILED(device_->CreateTexture2D(
            &exclusion_desc, nullptr, &exclusion_texture
          )) ||
          FAILED(device_->CreateUnorderedAccessView(
            exclusion_texture.Get(), nullptr, &exclusion_uav
          ))) {
        error = "could not create preprocess parity exclusion texture";
        return false;
      }

      update_depth_constants(tensor_content, field_width, field_height, invalid_content_reserved ? 1u : 0u);
      context_->UpdateSubresource(
        source_region_constants_.Get(), 0u, nullptr, source_region.data(), 0u, 0u
      );
      ID3D11Buffer *preprocess_constants[3] = {
        depth_constants_.Get(),
        fused ?
          (evidence_enabled ? fused_compare_constants_.Get() :
                              fused_force_constants_.Get()) :
          nullptr,
        source_region_constants_.Get(),
      };
      ID3D11ShaderResourceView *preprocess_inputs[2] = {
        input_srv.Get(), fused ? previous_srv.Get() : nullptr,
      };
      ID3D11UnorderedAccessView *preprocess_outputs[3] = {
        tensor_uav.Get(), compact_domain ? nullptr : exclusion_uav.Get(),
        fused ? tile_uav_.Get() : nullptr,
      };
      if (fused && !evidence_enabled) {
        tile_records_t stale_tiles {};
        for (auto &tile : stale_tiles) {
          tile = {0xA5A5A5A5u, 0x5A5A5A5Au, 0xDEADBEEFu, 0xFFFFFFFFu};
        }
        context_->UpdateSubresource(
          tile_buffer_.Get(), 0u, nullptr, stale_tiles.data(), 0u, 0u
        );
      }
      context_->CSSetConstantBuffers(0u, 3u, preprocess_constants);
      context_->CSSetShaderResources(0u, 2u, preprocess_inputs);
      context_->CSSetUnorderedAccessViews(0u, 3u, preprocess_outputs, nullptr);
      constexpr models::depth_tensor_shape_t shape {field_width, field_height};
      const auto content_area = static_cast<std::uint64_t>(tensor_content.width()) *
                                tensor_content.height();
      const bool specialize_padding =
        !fused && tensor_content.valid(shape) && !tensor_content.full(shape) &&
        (static_cast<std::uint64_t>(field_texels) - content_area) * 8u >= field_texels;
      if (specialize_padding) {
        context_->CSSetShader(oracle_content_shader_.Get(), nullptr, 0u);
        context_->Dispatch(
          (tensor_content.width() + 15u) / 16u,
          (tensor_content.height() + 15u) / 16u,
          1u
        );
        context_->CSSetShader(oracle_pad_shader_.Get(), nullptr, 0u);
        context_->Dispatch(tile_group_width, tile_group_height, 1u);
      } else {
        auto *producer = fused ?
                           (compact_domain ? (tiled ? tiled_domain_preprocess_shader_.Get() : domain_preprocess_shader_.Get()) :
                            (tiled ? tiled_preprocess_shader_.Get() : fused_preprocess_shader_.Get())) :
                           preprocess_shader_.Get();
        context_->CSSetShader(
          producer, nullptr, 0u
        );
        context_->Dispatch(tile_group_width, tile_group_height, 1u);
      }
      unbind(2u, 3u, 3u);

      if (!read_buffer(tensor_buffer.Get(), result.tensor, 3u * field_texels, error)) {
        return false;
      }
      // A compact entry leaves the mask alone, so it has none to report.
      if (compact_domain) {
        result.exclusion.clear();
      } else if (!read_texture_u32(exclusion_texture.Get(), result.exclusion, error)) {
        return false;
      }
      if (fused) {
        if (!read_buffer(tile_buffer_.Get(), result.tiles, error)) {
          return false;
        }
      } else {
        result.tiles = classify_model_inputs(
          result.tensor, previous, tensor_content, result.exclusion
        );
      }
      return true;
    }

    bool run_detector(
      const std::vector<float> &current,
      const std::vector<float> &previous,
      const std::array<float, sbs_adaptive_state::word_count> &depth_health_state,
      decision_words_t &decision,
      std::string &error,
      const std::uint32_t request_work = 0u,
      const std::uint64_t owner_frame_id = baseline_frame_id,
      const std::uint64_t owner_timestamp_us = owner_observation_timestamp_us,
      const std::uint64_t current_timestamp_us = current_observation_timestamp_us
    ) {
      if (current.size() != 3u * field_texels || previous.size() != current.size()) {
        error = "invalid model input size";
        return false;
      }
      update_depth_constants();
      initialize_transaction(request_work);
      history_result_t ignored;
      if (!run_history(
            current, host_sbs_test::depth_state(), ignored, error,
            {
              .frame_id = owner_frame_id,
              .observation_timestamp_us = owner_timestamp_us,
              .health = depth_health_state,
            }
          )) {
        return false;
      }

      update_detector_constants(
        1u,
        tile_group_width,
        tile_group_height,
        current_frame_id,
        baseline_frame_id,
        request_token,
        current_timestamp_us,
        0u,
        request_work
      );
      const auto tiles = classify_model_inputs(current, previous, content);
      context_->UpdateSubresource(
        tile_buffer_.Get(), 0u, nullptr, tiles.data(), 0u, 0u
      );

      ID3D11ShaderResourceView *resolve_inputs[4] = {
        nullptr, nullptr, tile_srv_.Get(), history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *resolve_outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      ID3D11Buffer *constants[2] = {depth_constants_.Get(), detector_constants_.Get()};
      context_->CSSetShader(resolve_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 4u, resolve_inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, resolve_outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 2u);
      return read_decision(decision, error);
    }

    bool resolve_seeded_tiles(
      const tile_records_t &tiles,
      decision_words_t &decision,
      std::string &error,
      const std::uint32_t groups_x = tile_group_width,
      const std::uint32_t groups_y = tile_group_height,
      const std::uint32_t group_count = tile_group_count,
      const std::uint64_t candidate_frame_id = current_frame_id,
      const std::uint64_t observation_timestamp_us = current_observation_timestamp_us,
      const std::uint32_t request_work = 0u,
      const std::uint32_t stream_frame_delta = 0u
    ) {
      context_->UpdateSubresource(
        tile_buffer_.Get(), 0u, nullptr, tiles.data(), 0u, 0u
      );
      initialize_transaction(request_work);
      update_detector_constants(
        1u,
        groups_x,
        groups_y,
        candidate_frame_id,
        baseline_frame_id,
        request_token,
        observation_timestamp_us,
        stream_frame_delta,
        request_work,
        group_count
      );
      ID3D11Buffer *constants[2] = {depth_constants_.Get(), detector_constants_.Get()};
      ID3D11ShaderResourceView *resolve_inputs[4] = {
        nullptr, nullptr, tile_srv_.Get(), history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *resolve_outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      context_->CSSetShader(resolve_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 4u, resolve_inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, resolve_outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 2u);
      return read_decision(decision, error);
    }

    bool resolve_with_tile_buffer_layout(
      const UINT elements,
      const UINT stride,
      decision_words_t &decision,
      std::string &error
    ) {
      ComPtr<ID3D11Buffer> tile_buffer;
      ComPtr<ID3D11ShaderResourceView> tile_srv;
      ComPtr<ID3D11UnorderedAccessView> tile_uav;
      if (!create_structured_output(
            elements, stride, tile_buffer, tile_srv, tile_uav
          )) {
        error = "could not create alternate evidence-tile buffer";
        return false;
      }
      initialize_transaction();
      update_detector_constants(
        1u,
        tile_group_width,
        tile_group_height,
        current_frame_id,
        baseline_frame_id,
        request_token,
        current_observation_timestamp_us,
        0u,
        0u,
        tile_group_count
      );
      ID3D11Buffer *constants[2] = {
        depth_constants_.Get(), detector_constants_.Get(),
      };
      ID3D11ShaderResourceView *resolve_inputs[4] = {
        nullptr, nullptr, tile_srv.Get(), history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *resolve_outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      context_->CSSetShader(resolve_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 4u, resolve_inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, resolve_outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 2u);
      return read_decision(decision, error);
    }

    bool publish_history_owner(
      std::string &error,
      const models::depth_coordinate_v2::state_words_t &state = host_sbs_test::depth_state()
    ) {
      history_result_t ignored;
      return run_history(std::vector<float>(3u * field_texels, 0.25f), state, ignored, error);
    }

    bool read_history_owner(
      std::array<std::uint32_t, models::near_identical_history_owner_word_count> &owner,
      std::string &error
    ) {
      return read_buffer(history_owner_buffer_.Get(), owner, error);
    }

    bool read_kept_dispatch(decision_words_t &out, std::string &error) {
      return read_buffer(kept_dispatch_.Get(), out, error);
    }

    bool finalize_depth_receipt(
      const models::near_identical_gpu_branch_e branch,
      const bool valid_receipt,
      decision_words_t &decision,
      std::string &error,
      const std::uint64_t constants_token = request_token
    ) {
      if (!read_decision(decision, error)) return false;
      const auto resolved = static_cast<std::uint32_t>(branch);
      decision[word(models::near_identical_gpu_decision_word_e::decision)] = resolved;
      decision[word(models::near_identical_gpu_decision_word_e::decision_cookie)] =
        resolved ^ models::near_identical_decision_cookie;
      const auto low = static_cast<std::uint32_t>(request_token);
      const auto high = static_cast<std::uint32_t>(request_token >> 32u);
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low)] = low;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high)] = high;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_magic)] =
        valid_receipt ? models::near_identical_receipt_magic :
                        models::near_identical_proposal_magic;
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, decision.data(), 0u, 0u
      );
      update_depth_constants();
      update_text_mask_constants();
      update_detector_constants(
        1u,
        tile_group_width,
        tile_group_height,
        current_frame_id,
        baseline_frame_id,
        constants_token,
        current_observation_timestamp_us,
        1u
      );
      ID3D11Buffer *constants[4] = {
        depth_constants_.Get(), detector_constants_.Get(), text_mask_constants_.Get(),
        depth_constants_.Get(),
      };
      ID3D11ShaderResourceView *inputs[4] = {
        nullptr, nullptr, nullptr, history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *outputs[6] = {
        kept_dispatch_uav_.Get(), nullptr, nullptr, decision_uav_.Get(), nullptr,
        nullptr,
      };
      context_->CSSetShader(finalize_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 4u, constants);
      context_->CSSetShaderResources(0u, 4u, inputs);
      context_->CSSetUnorderedAccessViews(0u, 6u, outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 6u, 4u);
      return read_decision(decision, error);
    }

    bool initialize_and_read_transaction(
      const std::uint32_t request_work,
      decision_words_t &decision,
      std::string &error
    ) {
      initialize_transaction(request_work);
      return read_decision(decision, error);
    }

    bool finalize_subtitle_receipt(
      const models::near_identical_gpu_branch_e branch,
      const bool valid_receipt,
      const bool optional_receipt,
      const bool force_infer,
      decision_words_t &decision,
      std::string &error,
      const std::uint64_t record_token = request_token,
      const std::uint64_t constants_token = request_token,
      const std::uint32_t request_work = models::near_identical_work_optional_text_mask,
      const bool bind_optional_cookie = true,
      const std::uint32_t expected_work = std::numeric_limits<std::uint32_t>::max(),
      const bool valid_text_mask_shape = true,
      const std::uint32_t completion_mode_override = 0u,
      const std::uint32_t receipt_magic_override = std::numeric_limits<std::uint32_t>::max()
    ) {
      if (!read_decision(decision, error)) {
        return false;
      }
      const auto resolved = static_cast<std::uint32_t>(branch);
      const auto optional_marker = optional_receipt ?
                                     models::near_identical_optional_receipt_magic :
                                     0u;
      decision[word(models::near_identical_gpu_decision_word_e::decision)] = resolved;
      decision[word(models::near_identical_gpu_decision_word_e::decision_cookie)] =
        resolved ^ models::near_identical_decision_cookie ^
        (bind_optional_cookie ? optional_marker : 0u);
      const auto low = static_cast<std::uint32_t>(record_token);
      const auto high = static_cast<std::uint32_t>(record_token >> 32u);
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low)] = low;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high)] = high;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_magic)] =
        receipt_magic_override != std::numeric_limits<std::uint32_t>::max() ?
          receipt_magic_override :
        valid_receipt ? models::near_identical_receipt_magic :
                        models::near_identical_proposal_magic;
      decision[word(models::near_identical_gpu_decision_word_e::decision_reserved)] =
        optional_marker;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_low)] = low;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_high)] = high;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::request_magic)] =
        models::near_identical_request_magic;
      const auto work_flags = request_work;
      decision[word(models::near_identical_gpu_decision_word_e::request_work_flags)] =
        work_flags;
      decision[word(models::near_identical_gpu_decision_word_e::request_work_flags_cookie)] =
        work_flags == 0u ? 0u : work_flags ^ models::near_identical_work_flags_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::request_reserved)] = 0u;
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, decision.data(), 0u, 0u
      );
      update_depth_constants(
        subtitle_content, subtitle_field_width, subtitle_field_height
      );
      update_text_mask_constants(valid_text_mask_shape);
      const std::array<std::uint32_t, models::near_identical_history_owner_word_count>
        owner {
          models::near_identical_history_owner_contract_tag,
          models::near_identical_history_owner_contract_schema,
          static_cast<std::uint32_t>(baseline_frame_id),
          static_cast<std::uint32_t>(baseline_frame_id >> 32u),
          static_cast<std::uint32_t>(domain_tag),
          static_cast<std::uint32_t>(domain_tag >> 32u),
          subtitle_field_width,
          subtitle_field_height,
          static_cast<std::uint32_t>(owner_observation_timestamp_us),
          static_cast<std::uint32_t>(owner_observation_timestamp_us >> 32u),
        };
      context_->UpdateSubresource(
        history_owner_buffer_.Get(),
        0u,
        nullptr,
        owner.data(),
        0u,
        0u
      );
      update_detector_constants(
        completion_mode_override != 0u ? completion_mode_override : force_infer ? 2u :
                                                                                  1u,
        subtitle_tile_group_width,
        subtitle_tile_group_height,
        current_frame_id,
        completion_mode_override == 4u ? 0u : baseline_frame_id,
        constants_token,
        current_observation_timestamp_us,
        1u,
        expected_work == std::numeric_limits<std::uint32_t>::max() ?
          request_work :
          expected_work
      );
      ID3D11Buffer *constants[4] = {
        depth_constants_.Get(),
        detector_constants_.Get(),
        text_mask_constants_.Get(),
        depth_constants_.Get(),
      };
      ID3D11ShaderResourceView *inputs[4] = {
        nullptr, nullptr, nullptr, history_owner_srv_.Get(),
      };
      // The finalizer also writes the group of a kept picture's own pass at u0.
      ID3D11UnorderedAccessView *outputs[4] = {
        kept_dispatch_uav_.Get(), nullptr, nullptr, decision_uav_.Get(),
      };
      context_->CSSetShader(finalize_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 4u, constants);
      context_->CSSetShaderResources(0u, 4u, inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 4u);
      return read_decision(decision, error);
    }

  private:
    bool compile_specialized_oracle(std::string &error) {
      namespace cache = models::host_sbs_shader_cache;
      constexpr std::array oracle_specs {
        cache::shader_spec {
          "tests/fixtures/rgb_to_nchw_specialized_oracle_cs.hlsl",
          "oracle_content_main",
          "cs_5_0",
        },
        cache::shader_spec {
          "tests/fixtures/rgb_to_nchw_specialized_oracle_cs.hlsl",
          "oracle_pad_main",
          "cs_5_0",
        },
      };
      const auto sources = cache::snapshot_sources(
        std::filesystem::path {SUNSHINE_SOURCE_DIR}, oracle_specs
      );
      if (!sources) {
        error = "could not snapshot the retired preprocess test oracle";
        return false;
      }
      const auto content_bytecode = cache::get(sources, oracle_specs[0]);
      const auto pad_bytecode = cache::get(sources, oracle_specs[1]);
      if (!content_bytecode || !pad_bytecode) {
        error = "could not compile the retired preprocess test oracle";
        return false;
      }
      if (FAILED(device_->CreateComputeShader(
            content_bytecode->data(),
            content_bytecode->size(),
            nullptr,
            &oracle_content_shader_
          )) ||
          FAILED(device_->CreateComputeShader(
            pad_bytecode->data(),
            pad_bytecode->size(),
            nullptr,
            &oracle_pad_shader_
          ))) {
        error = "could not create the retired preprocess test-oracle shaders";
        return false;
      }
      return true;
    }

    bool compile(
      const std::filesystem::path &path,
      const char *entrypoint,
      ComPtr<ID3D11ComputeShader> &shader,
      std::string &error
    ) {
      ComPtr<ID3DBlob> bytecode;
      ComPtr<ID3DBlob> diagnostics;
      const auto status = D3DCompileFromFile(
        path.c_str(),
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        entrypoint,
        "cs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0u,
        &bytecode,
        &diagnostics
      );
      if (FAILED(status) || !bytecode) {
        error = diagnostics ?
          static_cast<const char *>(diagnostics->GetBufferPointer()) :
          "shader compilation failed without diagnostics";
        return false;
      }
      return SUCCEEDED(device_->CreateComputeShader(
        bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader
      ));
    }

    bool create_structured_output(
      const UINT elements,
      const UINT stride,
      ComPtr<ID3D11Buffer> &buffer,
      ComPtr<ID3D11ShaderResourceView> &srv,
      ComPtr<ID3D11UnorderedAccessView> &uav
    ) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = elements * stride;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = stride;
      return SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &buffer)) &&
             SUCCEEDED(device_->CreateShaderResourceView(buffer.Get(), nullptr, &srv)) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(buffer.Get(), nullptr, &uav));
    }

    bool create_history_resources(std::string &error) {
      if (!create_structured_output(
            1u, sizeof(models::depth_coordinate_v2::state_words_t),
            state_buffer_, state_srv_, state_uav_
          ) ||
          !create_structured_output(
            3u * field_texels, sizeof(float), current_model_buffer_,
            current_model_srv_, current_model_uav_
          ) ||
          !create_structured_output(
            sbs_adaptive_state::vector_count, 4u * sizeof(float), health_buffer_,
            health_srv_, health_uav_
          ) ||
          !create_structured_output(
            3u * field_texels, sizeof(float), previous_model_buffer_,
            previous_model_srv_, previous_model_uav_
          )) {
        error = "could not create the history pass's resources";
        return false;
      }
      return true;
    }

    bool create_raw_decision_buffer() {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(models::near_identical_gpu_decision_byte_count);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS |
                       D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &decision_buffer_))) return false;
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &kept_dispatch_))) return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc {};
      srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
      srv_desc.BufferEx.NumElements =
        static_cast<UINT>(models::near_identical_gpu_decision_word_count);
      srv_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc {};
      uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
      uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      uav_desc.Buffer.NumElements =
        static_cast<UINT>(models::near_identical_gpu_decision_word_count);
      uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      if (FAILED(device_->CreateUnorderedAccessView(kept_dispatch_.Get(), &uav_desc, &kept_dispatch_uav_))) return false;
      return SUCCEEDED(device_->CreateShaderResourceView(
               decision_buffer_.Get(), &srv_desc, &decision_srv_
             )) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(
               decision_buffer_.Get(), &uav_desc, &decision_uav_
             ));
    }

    template<typename T>
    bool create_structured_srv(
      const std::span<const T> values,
      const UINT stride,
      ComPtr<ID3D11Buffer> &buffer,
      ComPtr<ID3D11ShaderResourceView> &srv
    ) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(values.size_bytes());
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = stride;
      D3D11_SUBRESOURCE_DATA initial {values.data(), 0u, 0u};
      return SUCCEEDED(device_->CreateBuffer(&desc, &initial, &buffer)) &&
             SUCCEEDED(device_->CreateShaderResourceView(buffer.Get(), nullptr, &srv));
    }

    void update_depth_constants(
      const models::depth_tensor_content_rect_t tensor_content = content,
      const UINT width = field_width,
      const UINT height = field_height,
      const UINT reserved = 0u
    ) {
      std::array<std::uint32_t, 16> constants {};
      constants[0] = width;
      constants[1] = height;
      constants[9] = tensor_content.left;
      constants[10] = tensor_content.top;
      constants[11] = tensor_content.right;
      constants[12] = tensor_content.bottom;
      constants[13] = reserved;
      context_->UpdateSubresource(
        depth_constants_.Get(), 0u, nullptr, constants.data(), 0u, 0u
      );
    }

    // The finalizer's b2: the field's extent, two zero words, and the picture's cells in it.
    void update_text_mask_constants(const bool valid_shape = true) {
      const std::array<std::uint32_t, 8u> constants {
        valid_shape ? subtitle_field_width : subtitle_field_width + 1u,
        subtitle_field_height,
        0u,
        0u,
        subtitle_content.left,
        subtitle_content.top,
        subtitle_content.right,
        subtitle_content.bottom,
      };
      context_->UpdateSubresource(
        text_mask_constants_.Get(), 0u, nullptr, constants.data(), 0u, 0u
      );
    }

    template<typename T>
    bool read_buffer(
      ID3D11Buffer *source,
      T &output,
      std::string &error
    ) {
      D3D11_BUFFER_DESC desc {};
      source->GetDesc(&desc);
      D3D11_BUFFER_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      staging_desc.StructureByteStride = 0u;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device_->CreateBuffer(&staging_desc, nullptr, &staging))) {
        error = "could not create preprocess parity staging buffer";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read preprocess parity buffer";
        return false;
      }
      static_assert(std::is_trivially_copyable_v<T>);
      if (sizeof(output) > desc.ByteWidth) {
        context_->Unmap(staging.Get(), 0u);
        error = "preprocess parity output is larger than its buffer";
        return false;
      }
      std::memcpy(std::addressof(output), mapped.pData, sizeof(output));
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    bool read_texture_u32(
      ID3D11Texture2D *source,
      std::vector<std::uint32_t> &output,
      std::string &error
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      source->GetDesc(&desc);
      D3D11_TEXTURE2D_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device_->CreateTexture2D(&staging_desc, nullptr, &staging))) {
        error = "could not create preprocess parity texture staging";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read preprocess parity texture";
        return false;
      }
      output.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
      for (UINT y = 0u; y < desc.Height; ++y) {
        std::memcpy(
          output.data() + static_cast<std::size_t>(y) * desc.Width,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          static_cast<std::size_t>(desc.Width) * sizeof(std::uint32_t)
        );
      }
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    bool read_buffer(
      ID3D11Buffer *source,
      std::vector<float> &output,
      const std::size_t count,
      std::string &error
    ) {
      D3D11_BUFFER_DESC desc {};
      source->GetDesc(&desc);
      if (desc.ByteWidth < count * sizeof(float)) {
        error = "preprocess parity buffer is undersized";
        return false;
      }
      output.resize(count);
      D3D11_BUFFER_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      staging_desc.StructureByteStride = 0u;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device_->CreateBuffer(&staging_desc, nullptr, &staging))) {
        error = "could not create preprocess parity staging buffer";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read preprocess parity buffer";
        return false;
      }
      std::memcpy(output.data(), mapped.pData, count * sizeof(float));
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    void update_detector_constants(
      const std::uint32_t flags,
      const std::uint32_t groups_x,
      const std::uint32_t groups_y,
      const std::uint64_t current,
      const std::uint64_t baseline,
      const std::uint64_t token,
      const std::uint64_t observation_timestamp_us,
      const std::uint32_t stream_frame_delta = 0u,
      const std::uint32_t expected_work = 0u,
      const std::uint32_t group_count = std::numeric_limits<std::uint32_t>::max()
    ) {
      const std::array<std::uint32_t, 20> constants {
        flags,
        groups_x,
        groups_y,
        group_count == std::numeric_limits<std::uint32_t>::max() ?
          groups_x * groups_y : group_count,
        static_cast<std::uint32_t>(current),
        static_cast<std::uint32_t>(current >> 32u),
        static_cast<std::uint32_t>(baseline),
        static_cast<std::uint32_t>(baseline >> 32u),
        static_cast<std::uint32_t>(domain_tag),
        static_cast<std::uint32_t>(domain_tag >> 32u),
        static_cast<std::uint32_t>(token),
        static_cast<std::uint32_t>(token >> 32u),
        0u,
        stream_frame_delta,
        expected_work,
        expected_work == 0u ?
          0u : expected_work ^ models::near_identical_work_flags_cookie,
        static_cast<std::uint32_t>(observation_timestamp_us),
        static_cast<std::uint32_t>(observation_timestamp_us >> 32u),
        0u,
        0u,
      };
      context_->UpdateSubresource(
        detector_constants_.Get(), 0u, nullptr, constants.data(), 0u, 0u
      );
    }

    void initialize_transaction(const std::uint32_t work_flags = 0u) {
      decision_words_t initial {};
      initial[word(models::near_identical_gpu_decision_word_e::decision)] =
        static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer);
      const auto low = static_cast<std::uint32_t>(request_token);
      const auto high = static_cast<std::uint32_t>(request_token >> 32u);
      initial[word(models::near_identical_gpu_decision_word_e::request_token_low)] = low;
      initial[word(models::near_identical_gpu_decision_word_e::request_token_high)] = high;
      initial[word(models::near_identical_gpu_decision_word_e::request_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      initial[word(models::near_identical_gpu_decision_word_e::request_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      initial[word(models::near_identical_gpu_decision_word_e::request_magic)] =
        models::near_identical_request_magic;
      initial[word(models::near_identical_gpu_decision_word_e::request_work_flags)] =
        work_flags;
      initial[word(models::near_identical_gpu_decision_word_e::request_work_flags_cookie)] =
        work_flags == 0u ? 0u : work_flags ^ models::near_identical_work_flags_cookie;
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, initial.data(), 0u, 0u
      );
    }

    bool read_decision(decision_words_t &words, std::string &error) {
      context_->CopyResource(decision_staging_.Get(), decision_buffer_.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            decision_staging_.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read decision buffer";
        return false;
      }
      std::memcpy(words.data(), mapped.pData, sizeof(words));
      context_->Unmap(decision_staging_.Get(), 0u);
      return true;
    }

    void unbind(const UINT srv_count, const UINT uav_count, const UINT cbuffer_count) {
      std::array<ID3D11ShaderResourceView *, 8> null_srvs {};
      std::array<ID3D11UnorderedAccessView *, 6> null_uavs {};
      std::array<ID3D11Buffer *, 4> null_constants {};
      if (srv_count != 0u) {
        context_->CSSetShaderResources(0u, srv_count, null_srvs.data());
      }
      if (uav_count != 0u) {
        context_->CSSetUnorderedAccessViews(0u, uav_count, null_uavs.data(), nullptr);
      }
      if (cbuffer_count != 0u) {
        context_->CSSetConstantBuffers(0u, cbuffer_count, null_constants.data());
      }
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11ComputeShader> preprocess_shader_;
    ComPtr<ID3D11ComputeShader> oracle_content_shader_;
    ComPtr<ID3D11ComputeShader> oracle_pad_shader_;
    ComPtr<ID3D11ComputeShader> fused_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> tiled_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> domain_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> tiled_domain_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> history_shader_;
    ComPtr<ID3D11ComputeShader> resolve_shader_;
    ComPtr<ID3D11ComputeShader> finalize_shader_;
    ComPtr<ID3D11Buffer> depth_constants_;
    ComPtr<ID3D11Buffer> detector_constants_;
    ComPtr<ID3D11Buffer> text_mask_constants_;
    ComPtr<ID3D11Buffer> source_region_constants_;
    ComPtr<ID3D11Buffer> fused_force_constants_;
    ComPtr<ID3D11Buffer> fused_compare_constants_;
    ComPtr<ID3D11Buffer> tile_buffer_;
    ComPtr<ID3D11ShaderResourceView> tile_srv_;
    ComPtr<ID3D11UnorderedAccessView> tile_uav_;
    ComPtr<ID3D11Buffer> history_owner_buffer_;
    ComPtr<ID3D11ShaderResourceView> history_owner_srv_;
    ComPtr<ID3D11UnorderedAccessView> history_owner_uav_;
    ComPtr<ID3D11Buffer> decision_buffer_;
    ComPtr<ID3D11Buffer> kept_dispatch_;
    ComPtr<ID3D11UnorderedAccessView> kept_dispatch_uav_;
    ComPtr<ID3D11ShaderResourceView> decision_srv_;
    ComPtr<ID3D11UnorderedAccessView> decision_uav_;
    ComPtr<ID3D11Buffer> decision_staging_;
    ComPtr<ID3D11Buffer> state_buffer_;
    ComPtr<ID3D11ShaderResourceView> state_srv_;
    ComPtr<ID3D11UnorderedAccessView> state_uav_;
    ComPtr<ID3D11Buffer> current_model_buffer_;
    ComPtr<ID3D11ShaderResourceView> current_model_srv_;
    ComPtr<ID3D11UnorderedAccessView> current_model_uav_;
    ComPtr<ID3D11Buffer> health_buffer_;
    ComPtr<ID3D11ShaderResourceView> health_srv_;
    ComPtr<ID3D11UnorderedAccessView> health_uav_;
    ComPtr<ID3D11Buffer> previous_model_buffer_;
    ComPtr<ID3D11ShaderResourceView> previous_model_srv_;
    ComPtr<ID3D11UnorderedAccessView> previous_model_uav_;
  };

  std::vector<float> uniform_model_input(const float pixel = 0.5f) {
    constexpr std::array mean {0.485f, 0.456f, 0.406f};
    constexpr std::array stddev {0.229f, 0.224f, 0.225f};
    std::vector<float> input(3u * field_texels);
    for (UINT channel = 0u; channel < 3u; ++channel) {
      const float normalized = (pixel - mean[channel]) / stddev[channel];
      std::fill_n(
        input.begin() + static_cast<std::size_t>(channel) * field_texels,
        field_texels,
        normalized
      );
    }
    return input;
  }

  // Every word of the picture is different, so a word copied to the wrong place shows.
  std::vector<float> patterned_model_input() {
    std::vector<float> input(3u * field_texels);
    for (UINT index = 0u; index < field_texels; ++index) {
      for (UINT plane = 0u; plane < 3u; ++plane) {
        input[index + plane * field_texels] =
          static_cast<float>((plane + 1u) * 100000u + index) + 0.125f;
      }
    }
    return input;
  }

  void add_red_pixel_delta(
    std::vector<float> &input,
    const UINT x,
    const UINT y,
    const float model_rgb_delta
  ) {
    input[y * field_width + x] += model_rgb_delta / 0.229f;
  }

  void add_first_content_pixel_deltas(
    std::vector<float> &input,
    const UINT count,
    const float model_rgb_delta
  ) {
    UINT changed = 0u;
    for (UINT y = content.top; y < content.bottom && changed < count; ++y) {
      for (UINT x = content.left; x < content.right && changed < count; ++x) {
        add_red_pixel_delta(input, x, y, model_rgb_delta);
        ++changed;
      }
    }
    ASSERT_EQ(changed, count);
  }

  tile_records_t quiet_tile_records() {
    tile_records_t records {};
    for (UINT group_y = 0u; group_y < tile_group_height; ++group_y) {
      for (UINT group_x = 0u; group_x < tile_group_width; ++group_x) {
        const UINT left = std::max(content.left, group_x * 16u);
        const UINT top = std::max(content.top, group_y * 16u);
        const UINT right = std::min(content.right, (group_x + 1u) * 16u);
        const UINT bottom = std::min(content.bottom, (group_y + 1u) * 16u);
        records[group_y * tile_group_width + group_x][0] =
          right > left && bottom > top ? (right - left) * (bottom - top) : 0u;
      }
    }
    return records;
  }

  near_identical_gpu_fixture_t::initialize_result_e initialize_fixture(
    near_identical_gpu_fixture_t &fixture,
    std::string &error
  ) {
    return fixture.initialize(error);
  }

  void expect_reserved_words_zero(const decision_words_t &decision) {
    for (const auto &reserved : models::near_identical_gpu_reserved) {
      const std::size_t begin = reserved.byte_offset / sizeof(std::uint32_t);
      for (std::size_t index = begin; index < begin + reserved.word_count; ++index) {
        EXPECT_EQ(decision[index], 0u) << "reserved word " << index;
      }
    }
  }
}
