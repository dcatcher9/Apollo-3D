/**
 * @file tests/unit/test_host_sbs_text_protection_gpu.cpp
 * @brief The text protection on a D3D11 device: the matte of the band, the plane from the scene
 *        under the protected pixels, and the records the draw reads.
 */
#include <gtest/gtest.h>

#include "src/depth_coordinate_v2.h"
#include "src/generated/sbs_adaptive_state_contract.h"
#include "src/host_sbs_shader_cache.h"
#include "src/host_sbs_subtitle_plane.h"
#include "src/host_sbs_text_protection.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <d3d11.h>
#include <filesystem>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;
  namespace protection = models::host_sbs_text_protection;
  namespace text_mask = models::host_sbs_text_mask;

  // The picture, its band and its field. The band is the bottom sixth of the width.
  constexpr std::uint32_t source_w = 1920u, source_h = 1080u, band_h = 320u, band_top = source_h - band_h;
  constexpr std::uint32_t field_w = 770u, field_h = 434u;
  // The text: a block of the band, whole cells of the network's 960x160 grid (two pixels a cell).
  constexpr std::uint32_t text_left = 600u, text_right = 1320u, text_top = 100u, text_bottom = 220u;

  struct depth_constants_t {
    std::uint32_t target_w, target_h, color_mode;
    float ema_alpha, minmax_alpha;
    std::uint32_t reduce_threads;
    float ema_edge_change, ema_edge_gradient, ema_edge_strength;
    std::array<std::uint32_t, 4u> content;
    std::array<std::uint32_t, 3u> reserved;
  };

  struct v2_constants_t {
    float raw_coordinate_scale, collapse_abs_epsilon, coordinate_reserved0, coordinate_reserved1;
    float requested_gain, max_horizontal_slope, direct_container_limit, convergence_curve_default;
    std::uint32_t joint_plane_mode;
    std::array<std::uint32_t, 3u> reserved;
    std::uint32_t observation_low, observation_high;
    std::array<std::uint32_t, 2u> observation_reserved;
  };

  static_assert(sizeof(depth_constants_t) == 64u);
  static_assert(sizeof(v2_constants_t) == sizeof(v2::constants_t));

  class HostSbsTextProtectionGpuTest: public testing::Test {
  protected:
    void SetUp() override {
      constexpr D3D_FEATURE_LEVEL levels[] {D3D_FEATURE_LEVEL_11_0};
      D3D_FEATURE_LEVEL actual {};
      ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, levels, 1u, D3D11_SDK_VERSION, &device_, &actual, &context_)));
      namespace cache = models::host_sbs_shader_cache;
      const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::parallax_v2_producer_specs);
      ASSERT_TRUE(sources);
      const auto shader = [&](const cache::shader_spec &spec, ComPtr<ID3D11ComputeShader> &out) {
        const auto code = cache::get(sources, spec);
        return code && !code->empty() && SUCCEEDED(device_->CreateComputeShader(code->data(), code->size(), nullptr, &out));
      };
      ASSERT_TRUE(shader(cache::host_sbs_text_plane_begin, begin_));
      ASSERT_TRUE(shader(cache::host_sbs_text_mask_resolve, mask_));
      ASSERT_TRUE(shader(cache::host_sbs_text_plane_count, count_));
      ASSERT_TRUE(shader(cache::host_sbs_text_plane_resolve, resolve_));
      std::string error;
      const auto assets = std::filesystem::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path();
      ASSERT_TRUE(unit_.prepare(device_.Get(), {begin_.Get(), mask_.Get(), count_.Get(), resolve_.Get()}, assets, error)) << error;
      ASSERT_TRUE(unit_.mask_ready()) << error;

      // The band: mid grey, display colour, alpha one.
      std::vector<float> band(static_cast<std::size_t>(source_w) * band_h * 4u, 0.5f);
      for (std::size_t i = 3u; i < band.size(); i += 4u) {
        band[i] = 1.0f;
      }
      ASSERT_TRUE(texture(source_w, band_h, DXGI_FORMAT_R32G32B32A32_FLOAT, band.data(), source_w * 16u, band_srv_));
      ASSERT_TRUE(words(v2::subtitle_plane_state_word_count, 4u, nullptr, state_, nullptr, &state_uav_));
      ASSERT_TRUE(words(v2::text_identity_word_count, 4u, nullptr, identity_, nullptr, &identity_uav_));
      ASSERT_TRUE(words(v2::subtitle_condition_param_word_count, 4u, nullptr, condition_, nullptr, &condition_uav_));
      const auto health = sbs_adaptive_state::initial_words;
      ASSERT_TRUE(words(health.size(), 16u, health.data(), health_, &health_srv_, nullptr));
      const auto scene = v2::state_initial_words;
      ASSERT_TRUE(words(scene.size(), 16u, scene.data(), scene_, &scene_srv_, nullptr));
      const depth_constants_t depth {field_w, field_h, 0u, 0.0f, 0.0f, 0u, 0.0f, 0.0f, 0.0f, {0u, 0u, field_w, field_h}, {}};
      ASSERT_TRUE(constants(&depth, sizeof(depth), depth_cb_));
      ASSERT_TRUE(constants(&coordinate_, sizeof(coordinate_), coordinate_cb_));

      D3D11_BUFFER_DESC root {};
      root.ByteWidth = 256u;
      root.Usage = D3D11_USAGE_DEFAULT;
      root.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      root.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
      D3D11_SHADER_RESOURCE_VIEW_DESC raw {};
      raw.Format = DXGI_FORMAT_R32_TYPELESS;
      raw.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
      raw.BufferEx.NumElements = 64u;
      raw.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
      ASSERT_TRUE(SUCCEEDED(device_->CreateBuffer(&root, nullptr, &root_)));
      ASSERT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(root_.Get(), &raw, &root_srv_)));
    }

    bool texture(std::uint32_t w, std::uint32_t h, DXGI_FORMAT format, const void *data, std::uint32_t pitch, ComPtr<ID3D11ShaderResourceView> &srv) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = w;
      desc.Height = h;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
      desc.Format = format;
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const D3D11_SUBRESOURCE_DATA initial {data, pitch, 0u};
      ComPtr<ID3D11Texture2D> made;
      return SUCCEEDED(device_->CreateTexture2D(&desc, &initial, &made)) && SUCCEEDED(device_->CreateShaderResourceView(made.Get(), nullptr, &srv));
    }

    // A structured buffer of `count` 32-bit words in elements of `stride` bytes.
    bool words(std::size_t count, std::uint32_t stride, const void *initial, ComPtr<ID3D11Buffer> &buffer, ComPtr<ID3D11ShaderResourceView> *srv, ComPtr<ID3D11UnorderedAccessView> *uav) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(count * 4u);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = (srv ? D3D11_BIND_SHADER_RESOURCE : 0u) | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = stride;
      const std::vector<std::uint32_t> zero(count, 0u);
      const D3D11_SUBRESOURCE_DATA data {initial ? initial : zero.data(), 0u, 0u};
      return SUCCEEDED(device_->CreateBuffer(&desc, &data, &buffer)) &&
             (!srv || SUCCEEDED(device_->CreateShaderResourceView(buffer.Get(), nullptr, &*srv))) &&
             (!uav || SUCCEEDED(device_->CreateUnorderedAccessView(buffer.Get(), nullptr, &*uav)));
    }

    bool constants(const void *initial, std::uint32_t bytes, ComPtr<ID3D11Buffer> &buffer) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = bytes;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      const D3D11_SUBRESOURCE_DATA data {initial, 0u, 0u};
      return SUCCEEDED(device_->CreateBuffer(&desc, &data, &buffer));
    }

    std::vector<std::uint32_t> read(ID3D11Buffer *source) {
      D3D11_BUFFER_DESC desc {};
      source->GetDesc(&desc);
      const auto bytes = desc.ByteWidth;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0u;
      desc.StructureByteStride = 0u;
      ComPtr<ID3D11Buffer> staging;
      std::vector<std::uint32_t> out;
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &staging))) {
        return out;
      }
      context_->CopyResource(staging.Get(), source);
      if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return out;
      }
      out.resize(bytes / 4u);
      std::memcpy(out.data(), mapped.pData, bytes);
      context_->Unmap(staging.Get(), 0u);
      return out;
    }

    std::vector<std::uint32_t> read(ID3D11ShaderResourceView *view, std::uint32_t &width) {
      ComPtr<ID3D11Resource> resource;
      view->GetResource(&resource);
      ComPtr<ID3D11Buffer> buffer;
      if (SUCCEEDED(resource.As(&buffer))) {
        width = 0u;
        return read(buffer.Get());
      }
      ComPtr<ID3D11Texture2D> source;
      std::vector<std::uint32_t> out;
      if (FAILED(resource.As(&source))) {
        return out;
      }
      D3D11_TEXTURE2D_DESC desc {};
      source->GetDesc(&desc);
      width = desc.Width;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(device_->CreateTexture2D(&desc, nullptr, &staging))) {
        return out;
      }
      context_->CopyResource(staging.Get(), source.Get());
      if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return out;
      }
      out.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
      for (std::uint32_t y = 0u; y < desc.Height; ++y) {
        std::memcpy(out.data() + static_cast<std::size_t>(y) * desc.Width, static_cast<const std::uint8_t *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch, static_cast<std::size_t>(desc.Width) * 4u);
      }
      context_->Unmap(staging.Get(), 0u);
      return out;
    }

    // The network's maps: the text block is certain ink (both bounds high), all else certain not.
    void set_maps(bool with_text) {
      std::vector<float> maps(text_mask::output_floats, 0.0f);
      const std::size_t cells = static_cast<std::size_t>(text_mask::map_width) * text_mask::map_height;
      for (std::uint32_t cy = 0u; cy < text_mask::map_height; ++cy) {
        for (std::uint32_t cx = 0u; cx < text_mask::map_width; ++cx) {
          const bool ink = with_text && cx >= text_left / 2u && cx < text_right / 2u && cy >= text_top / 2u && cy < text_bottom / 2u;
          maps[1u * cells + cy * text_mask::map_width + cx] = ink ? 20.0f : -20.0f;
          maps[2u * cells + cy * text_mask::map_width + cx] = ink ? 20.0f : -20.0f;
        }
      }
      maps_.Reset();
      maps_srv_.Reset();
      ASSERT_TRUE(words(maps.size(), 4u, maps.data(), maps_, &maps_srv_, nullptr));
    }

    // The scene: `under` in the field rows the text lies over, `elsewhere` in the rest.
    void set_scene(float under, float elsewhere) {
      std::vector<float> base(static_cast<std::size_t>(field_w) * field_h, elsewhere);
      for (std::uint32_t y = 330u; y < 410u; ++y) {
        std::fill_n(base.begin() + static_cast<std::size_t>(y) * field_w, field_w, under);
      }
      base_srv_.Reset();
      ASSERT_TRUE(texture(field_w, field_h, DXGI_FORMAT_R32_FLOAT, base.data(), field_w * 4u, base_srv_));
    }

    // One completed observation. `network`: the mask network's child of the root ran.
    // `held`: the root publishes nothing new. `mode` 1 is a root the GPU decided, 2 the forced
    // root every live observation with a mask takes. `asked` is the optional work the host
    // asked of the root; by default the network (1) when it ran, else an observation without
    // it (2), which is what the host sends when the network may not run.
    bool observe(std::uint64_t frame, std::uint64_t time_us, bool network = true, bool held = false,
                 std::uint32_t mode = 2u, int asked = -1) {
      const std::uint64_t token = 0x1000u + frame;
      const std::uint32_t t0 = static_cast<std::uint32_t>(token), t1 = static_cast<std::uint32_t>(token >> 32u);
      const std::uint32_t c0 = t0 ^ 0xa3756c91u, c1 = t1 ^ 0x5c8a936eu;
      const std::uint32_t marker = network ? 0x52434f4fu : 0u;
      const std::uint32_t expected = asked >= 0 ? static_cast<std::uint32_t>(asked) : network ? 1u : 2u;
      std::array<std::uint32_t, 64u> root {};
      root[0] = 1u;
      root[1] = 1u ^ 0xd1ec15a5u ^ marker;
      root[2] = t0;
      root[3] = t1;
      root[4] = c0;
      root[5] = c1;
      root[6] = 0x47524243u;
      root[7] = marker;
      root[8] = t0;
      root[9] = t1;
      root[10] = c0;
      root[11] = c1;
      root[12] = 0x54535152u;
      root[13] = expected;
      root[14] = expected != 0u ? (expected ^ 0x6f435257u) : 0u;
      const auto head = [&](std::size_t byte) {
        root[byte / 4u] = root[byte / 4u + 1u] = root[byte / 4u + 2u] = 1u;
      };
      if (mode != 2u) {
        head(80u);
      }
      if (!held) {
        head(240u);
      }
      head(network ? 208u : 224u);
      context_->UpdateSubresource(root_.Get(), 0u, nullptr, root.data(), 0u, 0u);

      coordinate_.observation_low = static_cast<std::uint32_t>(time_us);
      coordinate_.observation_high = static_cast<std::uint32_t>(time_us >> 32u);
      context_->UpdateSubresource(coordinate_cb_.Get(), 0u, nullptr, &coordinate_, 0u, 0u);
      // A scene state published for this observation, as the producer leaves it.
      auto scene = v2::state_initial_words;
      const auto put = [&](std::size_t index, float value) {
        scene[index] = std::bit_cast<std::uint32_t>(value);
      };
      const auto clock = [&](std::size_t index, std::uint64_t value) {
        scene[index] = static_cast<std::uint32_t>(value);
        scene[index + 1u] = static_cast<std::uint32_t>(value >> 32u);
      };
      put(v2::center, 0.0f);
      put(v2::inverse_scale, 1.0f / coordinate_.raw_coordinate_scale);
      put(v2::convergence_curve, 0.0f);
      put(v2::container_scale, 1.0f);
      scene[v2::calibration_revision] = 1u;
      put(v2::frame_valid, 1.0f);
      scene[v2::contract_tag_bits] = v2::contract_tag;
      scene[v2::renderer_authorization_bits] = v2::contract_tag;
      scene[v2::joint_plane_mode_bits] = v2::adaptive_policy_id;
      clock(v2::gain_last_observation_low, time_us);
      scene[v2::gain_clock_armed] = 1u;
      scene[v2::gain_seed_count] = 1u;
      put(v2::gain_target_zero, 0.0f);
      put(v2::gain_target_inverse_scale, 1.0f / coordinate_.raw_coordinate_scale);
      put(v2::gain_target_nearest, coordinate_.raw_coordinate_scale);
      put(v2::gain_display_limit, v2::direct_container_limit);
      clock(v2::gain_seed_first_low, time_us);
      clock(v2::gain_seed_last_low, time_us);
      put(v2::gain_seed_mean_nearest, coordinate_.raw_coordinate_scale);
      put(v2::gain_seed_mean_zero, 0.0f);
      scene[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(scene);
      context_->UpdateSubresource(scene_.Get(), 0u, nullptr, scene.data(), 0u, 0u);

      const protection::frame_t f {
        .source_width = source_w,
        .source_height = source_h,
        .band_height = band_h,
        .field_width = field_w,
        .field_height = field_h,
        .content = {0u, 0u, field_w, field_h},
        .frame = frame,
        .analysis_generation = 7u,
        .observation_us = time_us,
        .token = token,
        .postprocess_mode = mode,
        .expected_work = expected,
        .input_domain_reset = false,
        .band = band_srv_.Get(),
        .maps = maps_srv_.Get(),
        .root = root_srv_.Get(),
        .root_arguments = root_.Get(),
        .observation_arguments = 240u,
        .scene_state = scene_srv_.Get(),
        .depth_health = health_srv_.Get(),
        .base_field = base_srv_.Get(),
        .depth_constants = depth_cb_.Get(),
        .coordinate_constants = coordinate_cb_.Get(),
        .plane_state = state_uav_.Get(),
        .identity = identity_uav_.Get(),
        .condition = condition_uav_.Get(),
      };
      if (!unit_.dispatch(context_.Get(), f)) {
        return false;
      }
      state_words_ = read(state_.Get());
      identity_words_ = read(identity_.Get());
      condition_words_ = read(condition_.Get());
      const auto views = unit_.views();
      std::uint32_t width = 0u;
      matte_ = read(views.matte.Get(), width);
      step_ = read(views.step.Get());
      return state_words_.size() == v2::subtitle_plane_state_word_count && matte_.size() == static_cast<std::size_t>(source_w) * band_h;
    }

    [[nodiscard]] float plane() const {
      return std::bit_cast<float>(condition_words_[v2::subtitle_condition_param_target_word]);
    }

    // What every reader of a completed observation checks first: the plane state is canonical
    // and the condition says what the state says.
    void expect_records_agree() const {
      models::host_sbs_subtitle_plane::words_t state {};
      ASSERT_EQ(state_words_.size(), state.size());
      std::copy(state_words_.begin(), state_words_.end(), state.begin());
      EXPECT_TRUE(models::host_sbs_subtitle_plane::state_words_are_canonical(state, v2::display_budget()));
      models::host_sbs_subtitle_plane::condition_words_t condition {};
      ASSERT_EQ(condition_words_.size(), condition.size());
      std::copy(condition_words_.begin(), condition_words_.end(), condition.begin());
      const bool geometry = state[v2::subtitle_plane_flags_word] == v2::subtitle_plane_current_valid_flag;
      EXPECT_TRUE(models::host_sbs_subtitle_plane::condition_words_match_plane(condition, state, geometry));
    }

    // The plane a scene at `base` asks for: the first whole-pixel level two pixels in front of it.
    [[nodiscard]] static float level_for(float base) {
      const float desired = base + 2.0f / static_cast<float>(source_w);
      return std::ceil(desired * static_cast<float>(source_w)) / static_cast<float>(source_w);
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11ComputeShader> begin_, mask_, count_, resolve_;
    protection::protection_t unit_;
    v2_constants_t coordinate_ {0.04f, 0.0001f, 0.0f, 0.0f, 1.0f, 0.5f, 0.04f, 0.0f, v2::adaptive_policy_id, {}, 0u, 0u, {}};
    ComPtr<ID3D11Buffer> state_, identity_, condition_, health_, scene_, maps_, root_, depth_cb_, coordinate_cb_;
    ComPtr<ID3D11UnorderedAccessView> state_uav_, identity_uav_, condition_uav_;
    ComPtr<ID3D11ShaderResourceView> band_srv_, maps_srv_, base_srv_, health_srv_, scene_srv_, root_srv_;
    std::vector<std::uint32_t> state_words_, identity_words_, condition_words_, matte_, step_;
  };

  // Every pixel the mask marks is protected, wherever it lies in the band, and nothing else is.
  // The plane is the first level that clears the scene under those pixels.
  TEST_F(HostSbsTextProtectionGpuTest, ProtectsTheMaskedPixelsAndTakesThePlaneFromTheSceneUnderThem) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    EXPECT_EQ(step_[0u], protection::step_current);
    std::size_t inside_missing = 0u, outside_marked = 0u, marked = 0u;
    for (std::uint32_t y = 0u; y < band_h; ++y) {
      for (std::uint32_t x = 0u; x < source_w; ++x) {
        const auto value = matte_[static_cast<std::size_t>(y) * source_w + x];
        ASSERT_LE(value, 1u);
        marked += value;
        const bool well_inside = x >= text_left + 2u && x + 2u < text_right && y >= text_top + 2u && y + 2u < text_bottom;
        const bool well_outside = x + 2u < text_left || x >= text_right + 2u || y + 2u < text_top || y >= text_bottom + 2u;
        inside_missing += well_inside && value != 1u;
        outside_marked += well_outside && value != 0u;
      }
    }
    EXPECT_EQ(inside_missing, 0u);
    EXPECT_EQ(outside_marked, 0u);

    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_kind_mask_word], 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], v2::subtitle_condition_param_fully_active_value);
    EXPECT_FLOAT_EQ(plane(), level_for(0.01f));

    models::host_sbs_subtitle_plane::words_t state {};
    std::copy(state_words_.begin(), state_words_.end(), state.begin());
    EXPECT_TRUE(models::host_sbs_subtitle_plane::state_words_are_canonical(state, v2::display_budget()));
    EXPECT_EQ(state[v2::subtitle_plane_current_slot_mask_word], 1u);
    EXPECT_EQ(state[v2::subtitle_plane_adaptive_offset + 13u], marked) << "the plane counts every protected pixel";
    models::host_sbs_subtitle_plane::condition_words_t condition {};
    std::copy(condition_words_.begin(), condition_words_.end(), condition.begin());
    EXPECT_TRUE(models::host_sbs_subtitle_plane::condition_words_match_plane(condition, state, true));

    // The identity names the observation and its band, and says its matte was made.
    ASSERT_EQ(identity_words_.size(), v2::text_identity_word_count);
    EXPECT_EQ(identity_words_[0u], v2::text_identity_schema);
    EXPECT_EQ(identity_words_[1u], v2::text_identity_tag);
    EXPECT_EQ(identity_words_[2u], 1u);
    EXPECT_EQ(identity_words_[4u], 1u);
    EXPECT_EQ(identity_words_[6u], 7u);
    EXPECT_EQ(identity_words_[8u], source_w);
    EXPECT_EQ(identity_words_[9u], source_h);
    EXPECT_EQ(identity_words_[10u], band_top);
    EXPECT_EQ(identity_words_[11u], band_h);
    EXPECT_EQ(identity_words_[12u], field_w);
    EXPECT_EQ(identity_words_[13u], field_h);
    // No row interval of the field belongs to the mask: the two words after the field extent
    // are zero in the identity and in the plane state.
    EXPECT_EQ(identity_words_[14u], 0u);
    EXPECT_EQ(identity_words_[15u], 0u);
    EXPECT_EQ(state[v2::subtitle_plane_field_extent_offset], field_w);
    EXPECT_EQ(state[v2::subtitle_plane_field_extent_offset + 1u], field_h);
    EXPECT_EQ(state[v2::subtitle_plane_field_extent_offset + 2u], 0u);
    EXPECT_EQ(state[v2::subtitle_plane_field_extent_offset + 3u], 0u);
    EXPECT_EQ(identity_words_[20u], 1'000'000u);
    EXPECT_EQ(identity_words_[21u], 0u);
    EXPECT_EQ(identity_words_[22u], v2::text_identity_recipe);
    EXPECT_EQ(identity_words_[23u], 1u);
  }

  // Text that stays follows a nearer scene at no more than the contract's rate; text over a
  // scene it cannot be told from takes the scene's own plane at once when it first appears.
  TEST_F(HostSbsTextProtectionGpuTest, TextThatAppearsTakesItsPlaneAtOnceAndThenFollows) {
    set_maps(true);
    set_scene(0.03f, 0.0f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    EXPECT_FLOAT_EQ(plane(), level_for(0.03f));
    set_scene(0.01f, 0.0f);
    ASSERT_TRUE(observe(2u, 1'016'667u));
    const float limit = static_cast<float>(v2::subtitle_plane_slew_source_pixels_per_second) * 0.016667f / static_cast<float>(source_w);
    EXPECT_LT(plane(), level_for(0.03f));
    EXPECT_GE(plane(), level_for(0.03f) - limit * 1.01f);
    EXPECT_GT(plane(), level_for(0.01f));
    expect_records_agree();
  }

  // The mask network only runs on a forced root, which is this fixture's default. A root the GPU
  // decided never has it: the observation then publishes that no mask is current.
  TEST_F(HostSbsTextProtectionGpuTest, ARootTheGpuDecidedHasNoMask) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    ASSERT_TRUE(observe(1u, 1'000'000u, false, false, 1u));
    EXPECT_NE(step_[0u], protection::step_current);
    EXPECT_EQ(identity_words_[2u], 0u);
    EXPECT_EQ(identity_words_[4u], 1u) << "the identity still names the observation";
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    expect_records_agree();
  }

  // No frame count stands in for a clock: when the source time does not advance, the text stays
  // at the plane it has, and the follow starts again with the next time that does.
  TEST_F(HostSbsTextProtectionGpuTest, TextStaysAtItsPlaneWhileTheClockDoesNotAdvance) {
    set_maps(true);
    set_scene(0.03f, 0.0f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    const float first = plane();
    EXPECT_FLOAT_EQ(first, level_for(0.03f));
    set_scene(0.01f, 0.0f);
    // The same time again: the text is held where it is and the clock is dropped.
    ASSERT_TRUE(observe(2u, 1'000'000u));
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_EQ(plane(), first);
    EXPECT_EQ(state_words_[v2::subtitle_plane_adaptive_offset + 4u], 0u);
    expect_records_agree();
    // The next time only rearms the clock, whatever it is; the one after it follows.
    ASSERT_TRUE(observe(3u, 900'000u));
    EXPECT_EQ(plane(), first);
    expect_records_agree();
    ASSERT_TRUE(observe(4u, 916'667u));
    EXPECT_LT(plane(), first);
    EXPECT_GT(plane(), level_for(0.01f));
    expect_records_agree();
    // A time that runs backwards against a kept clock holds the text as well.
    const float followed = plane();
    ASSERT_TRUE(observe(5u, 800'000u));
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_EQ(plane(), followed);
    expect_records_agree();
  }

  // A mask without a protected pixel is this observation's own answer: nothing is held.
  TEST_F(HostSbsTextProtectionGpuTest, AMaskThatMarksNothingHoldsNothing) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    ASSERT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    set_maps(false);
    ASSERT_TRUE(observe(2u, 1'016'667u));
    EXPECT_EQ(step_[0u], protection::step_current);
    EXPECT_EQ(std::count(matte_.begin(), matte_.end(), 1u), 0);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_current_slot_mask_word], 0u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_flags_word], v2::subtitle_plane_current_valid_flag);
    EXPECT_EQ(identity_words_[2u], 1u) << "the empty mask is still this observation's";
    EXPECT_EQ(identity_words_[23u], 1u);
    EXPECT_EQ(identity_words_[4u], 2u);
    expect_records_agree();
  }

  // An observation the mask network did not run for publishes that no mask is current.
  TEST_F(HostSbsTextProtectionGpuTest, WithoutTheNetworkNoMaskIsCurrent) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    ASSERT_EQ(identity_words_[2u], 1u);
    ASSERT_EQ(identity_words_[23u], 1u);
    ASSERT_TRUE(observe(2u, 1'016'667u, false));
    EXPECT_NE(step_[0u], protection::step_current);
    EXPECT_EQ(step_[1u], 3u) << "the root is this completion's own; the network did not run";
    EXPECT_EQ(identity_words_[2u], 0u);
    EXPECT_EQ(identity_words_[4u], 2u) << "the identity still names the observation";
    EXPECT_EQ(identity_words_[23u], 0u) << "and says its matte was not made";
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_flags_word], 0u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_frame_offset], 2u);
    expect_records_agree();

    // The two forced roots without the network: asked for and not run (work 1), and an
    // observation that may not use the network at all (work 2). Both are this completion's own
    // root, so the step says the network did not run (reason 3), not that the root is bad (2).
    for (const int asked : {1, 2}) {
      ASSERT_TRUE(observe(3u + static_cast<std::uint64_t>(asked), 1'033'333u + 16'667u * static_cast<std::uint64_t>(asked), false, false, 2u, asked));
      EXPECT_NE(step_[0u], protection::step_current) << asked;
      EXPECT_EQ(step_[1u], 3u) << asked;
      EXPECT_EQ(identity_words_[2u], 0u) << asked;
      EXPECT_EQ(identity_words_[23u], 0u) << asked;
      EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u) << asked;
      expect_records_agree();
    }
  }

  // A held root publishes nothing: every record and the matte stay the previous observation's.
  TEST_F(HostSbsTextProtectionGpuTest, AHeldRootChangesNothing) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    const auto state = state_words_, identity = identity_words_, condition = condition_words_, matte = matte_;
    set_maps(false);
    set_scene(0.03f, 0.03f);
    ASSERT_TRUE(observe(2u, 1'016'667u, true, true));
    EXPECT_EQ(state_words_, state);
    EXPECT_EQ(identity_words_, identity);
    EXPECT_EQ(condition_words_, condition);
    EXPECT_EQ(matte_, matte);
  }
}  // namespace
