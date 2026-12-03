/**
 * @file tests/unit/test_host_sbs_text_protection_gpu.cpp
 * @brief The text protection on a D3D11 device: the matte of the band, the plane from the scene
 *        under the protected pixels, and the records the draw reads.
 */
#include <gtest/gtest.h>

#include "src/depth_coordinate_v2.h"
#include "src/generated/sbs_adaptive_state_contract.h"
#include "src/host_sbs_resolution.h"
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

  // The picture, its band and its field. The band is the rows the mask network reads.
  constexpr std::uint32_t source_w = 1920u, source_h = 1080u;
  constexpr std::uint32_t band_h = models::text_mask_source_crop_height(source_w, source_h);
  constexpr std::uint32_t band_top = source_h - band_h;
  constexpr std::uint32_t field_w = 770u, field_h = 434u;
  // The text: a block of the band near the picture's bottom, in the band's rows.
  constexpr std::uint32_t text_left = 600u, text_right = 1320u;
  constexpr std::uint32_t text_top = 860u - band_top, text_bottom = 980u - band_top;
  // A logo: a block in the picture's top right corner, where the network may give one.
  constexpr std::uint32_t logo_left = 1660u, logo_right = 1820u;
  constexpr std::uint32_t logo_top = 60u - band_top, logo_bottom = 140u - band_top;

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

    // The network's maps: a cell whose centre lies in the text block is certain text ink (both
    // bounds high), one in the logo block with `with_logo` certain logo ink, all else certain not.
    // `left` and `right` move the text block along its rows.
    void set_maps(bool with_text, bool with_logo = false, std::uint32_t left = text_left, std::uint32_t right = text_right) {
      std::vector<float> maps(text_mask::output_floats, 0.0f);
      const std::size_t cells = static_cast<std::size_t>(text_mask::map_width) * text_mask::map_height;
      const auto inside = [](std::uint32_t cell, std::uint32_t grid, std::uint32_t extent, std::uint32_t begin, std::uint32_t end) {
        // Twice the centre, in band pixels: (2 * cell + 1) * extent / grid.
        const std::uint64_t centre2 = (2u * static_cast<std::uint64_t>(cell) + 1u) * extent;
        return centre2 >= 2u * static_cast<std::uint64_t>(begin) * grid && centre2 < 2u * static_cast<std::uint64_t>(end) * grid;
      };
      for (std::uint32_t cy = 0u; cy < text_mask::map_height; ++cy) {
        for (std::uint32_t cx = 0u; cx < text_mask::map_width; ++cx) {
          const bool ink = with_text && inside(cx, text_mask::map_width, source_w, left, right) &&
                           inside(cy, text_mask::map_height, band_h, text_top, text_bottom);
          maps[1u * cells + cy * text_mask::map_width + cx] = ink ? 20.0f : -20.0f;
          maps[2u * cells + cy * text_mask::map_width + cx] = ink ? 20.0f : -20.0f;
          const bool logo = with_logo && inside(cx, text_mask::map_width, source_w, logo_left, logo_right) &&
                            inside(cy, text_mask::map_height, band_h, logo_top, logo_bottom);
          maps[9u * cells + cy * text_mask::map_width + cx] = logo ? 20.0f : -20.0f;
          maps[10u * cells + cy * text_mask::map_width + cx] = logo ? 20.0f : -20.0f;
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
    // `held`: the root publishes nothing new. `mode` 1 is a root the GPU decided, 2 a forced
    // one. `asked` is the optional work the host asked of the root; by default the network (1)
    // when it ran, else an observation without it (2), which is what the host sends when the
    // network may not run. `kept_since_us`: the root kept the depth of the observation at that
    // time, so the scene state is that observation's and not this one's.
    bool observe(std::uint64_t frame, std::uint64_t time_us, bool network = true, bool held = false,
                 std::uint32_t mode = 2u, int asked = -1, std::uint64_t kept_since_us = 0u) {
      const bool kept = kept_since_us != 0u;
      const std::uint64_t scene_time_us = kept ? kept_since_us : time_us;
      const std::uint64_t token = 0x1000u + frame;
      const std::uint32_t t0 = static_cast<std::uint32_t>(token), t1 = static_cast<std::uint32_t>(token >> 32u);
      const std::uint32_t c0 = t0 ^ 0xa3756c91u, c1 = t1 ^ 0x5c8a936eu;
      const std::uint32_t marker = network ? 0x52434f4fu : 0u;
      const std::uint32_t expected = asked >= 0 ? static_cast<std::uint32_t>(asked) : network ? 1u : 2u;
      std::array<std::uint32_t, 64u> root {};
      root[0] = kept ? 0u : 1u;
      root[1] = root[0] ^ 0xd1ec15a5u ^ marker;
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
        if (kept) {
          root[80u / 4u] = 0u;  // the depth stages of a kept root run no group
        }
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
      clock(v2::gain_last_observation_low, scene_time_us);
      scene[v2::gain_clock_armed] = 1u;
      scene[v2::gain_seed_count] = 1u;
      put(v2::gain_target_zero, 0.0f);
      put(v2::gain_target_inverse_scale, 1.0f / coordinate_.raw_coordinate_scale);
      put(v2::gain_target_nearest, coordinate_.raw_coordinate_scale);
      put(v2::gain_display_limit, v2::direct_container_limit);
      clock(v2::gain_seed_first_low, scene_time_us);
      clock(v2::gain_seed_last_low, scene_time_us);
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
        .given = given_rows_ != 0u,
        .given_top = given_top_,
        .given_rows = given_rows_,
        .band = given_rows_ != 0u ? given_band_srv_.Get() : band_srv_.Get(),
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
      return state_words_.size() == v2::subtitle_plane_state_word_count &&
             matte_.size() == static_cast<std::size_t>(source_w) * (given_rows_ != 0u ? given_rows_ : band_h);
    }

    // ---- A mask the host is given: a text game's own text ----
    //
    // The helper's text is two lines of upright bars, eight pixels wide and eight apart, white.
    // The captured picture is mid grey and shows the lines it is told to.
    static constexpr std::uint32_t given_top = 784u, given_rows = 144u;
    static constexpr std::uint32_t line_left = 600u, line_right = 1304u;
    static constexpr std::array<std::array<std::uint32_t, 2u>, 2u> lines {{{800u, 840u}, {880u, 920u}}};

    [[nodiscard]] static bool on_bar(std::uint32_t x) {
      return x >= line_left && x < line_right && ((x - line_left) / 8u) % 2u == 0u;
    }

    [[nodiscard]] static int line_of(std::uint32_t y) {
      for (std::size_t line = 0u; line < lines.size(); ++line) {
        if (y >= lines[line][0] && y < lines[line][1]) {
          return static_cast<int>(line);
        }
      }
      return -1;
    }

    void prepare_given() {
      namespace cache = models::host_sbs_shader_cache;
      const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::text_given_mask_specs);
      ASSERT_TRUE(sources);
      std::array<ComPtr<ID3D11ComputeShader>, 3u> passes;
      for (std::size_t index = 0u; index < passes.size(); ++index) {
        const auto code = cache::get(sources, cache::text_given_mask_specs[index]);
        ASSERT_TRUE(code && !code->empty());
        ASSERT_TRUE(SUCCEEDED(device_->CreateComputeShader(code->data(), code->size(), nullptr, &passes[index])));
      }
      ASSERT_TRUE(unit_.prepare_given({passes[0].Get(), passes[1].Get(), passes[2].Get()}));
      // The helper's picture of its text: premultiplied white, alpha is coverage.
      std::vector<std::uint32_t> coverage(static_cast<std::size_t>(source_w) * source_h, 0u);
      for (std::uint32_t y = 0u; y < source_h; ++y) {
        for (std::uint32_t x = 0u; x < source_w; ++x) {
          if (line_of(y) >= 0 && on_bar(x)) {
            coverage[static_cast<std::size_t>(y) * source_w + x] = 0xffffffffu;
          }
        }
      }
      ASSERT_TRUE(texture(source_w, source_h, DXGI_FORMAT_B8G8R8A8_UNORM, coverage.data(), source_w * 4u, coverage_srv_));
      D3D11_SAMPLER_DESC sampler {};
      sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
      sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler.MaxLOD = D3D11_FLOAT32_MAX;
      ASSERT_TRUE(SUCCEEDED(device_->CreateSamplerState(&sampler, &sampler_)));
      D3D11_TEXTURE2D_DESC band {};
      band.Width = source_w;
      band.Height = given_rows;
      band.MipLevels = band.ArraySize = band.SampleDesc.Count = 1u;
      band.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      band.Usage = D3D11_USAGE_DEFAULT;
      band.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      ComPtr<ID3D11Texture2D> made;
      ASSERT_TRUE(SUCCEEDED(device_->CreateTexture2D(&band, nullptr, &made)));
      ASSERT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(made.Get(), nullptr, &given_band_srv_)));
      ASSERT_TRUE(SUCCEEDED(device_->CreateUnorderedAccessView(made.Get(), nullptr, &given_band_uav_)));
    }

    // The captured picture: mid grey, with the helper's bars in white on the lines `shown` names,
    // as far along each line as `shown_before`.
    void set_picture(std::array<bool, 2u> shown, std::uint32_t shown_before = source_w) {
      std::vector<std::uint32_t> picture(static_cast<std::size_t>(source_w) * source_h, 0xff808080u);
      for (std::uint32_t y = 0u; y < source_h; ++y) {
        const int line = line_of(y);
        for (std::uint32_t x = 0u; x < source_w && line >= 0; ++x) {
          if (shown[static_cast<std::size_t>(line)] && on_bar(x) && x < shown_before) {
            picture[static_cast<std::size_t>(y) * source_w + x] = 0xffffffffu;
          }
        }
      }
      picture_srv_.Reset();
      ASSERT_TRUE(texture(source_w, source_h, DXGI_FORMAT_R8G8B8A8_UNORM, picture.data(), source_w * 4u, picture_srv_));
    }

    // Makes the given matte for the picture, as the estimator does when it submits the frame.
    // Without `text` nothing is given for the frame: the mask is an empty one over the same rows.
    bool give(const bool text = true) {
      given_top_ = given_top;
      given_rows_ = given_rows;
      return unit_.observe_given(context_.Get(), {
        .picture = picture_srv_.Get(),
        .coverage = text ? coverage_srv_.Get() : nullptr,
        .sampler = sampler_.Get(),
        .band = given_band_uav_.Get(),
        .source_width = source_w,
        .source_height = source_h,
        .source_left = 0u,
        .source_top = 0u,
        .top = given_top,
        .rows = given_rows,
        .text_first = text ? lines[0][0] : given_top,
        .text_end = text ? lines[1][1] : given_top,
        .rect = {0.0f, 0.0f, 1.0f / static_cast<float>(source_w), 1.0f / static_cast<float>(source_h)},
        .colour_mode = 0u,
        .sdr_white = 0.0f,
      });
    }

    // The matte's protected pixels on each line's bars, and those anywhere else.
    struct given_counts_t {
      std::array<std::size_t, 2u> on_line {};
      std::size_t elsewhere = 0u;
    };

    [[nodiscard]] given_counts_t count_given() const {
      given_counts_t counts;
      for (std::uint32_t row = 0u; row < given_rows; ++row) {
        const int line = line_of(given_top + row);
        for (std::uint32_t x = 0u; x < source_w; ++x) {
          if (matte_[static_cast<std::size_t>(row) * source_w + x] == 1u) {
            ++(line >= 0 && on_bar(x) ? counts.on_line[static_cast<std::size_t>(line)] : counts.elsewhere);
          }
        }
      }
      return counts;
    }

    static constexpr std::size_t bar_pixels_per_line = static_cast<std::size_t>((line_right - line_left) / 2u) * 40u;
    std::uint32_t given_top_ = 0u, given_rows_ = 0u;
    ComPtr<ID3D11ShaderResourceView> coverage_srv_, picture_srv_, given_band_srv_;
    ComPtr<ID3D11UnorderedAccessView> given_band_uav_;
    ComPtr<ID3D11SamplerState> sampler_;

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
        ASSERT_LE(value, 1u);  // text alone: every protected pixel is text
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

  // A logo in a corner of the picture is protected with the text, in the same matte and at the same
  // plane: a pixel is protected where the greater of the text's and the logo's opacity reaches the
  // cutoff, as text (1) or, where only the logo protects it, as a logo (2). The text's pixels choose
  // the plane; the logo's only when there is no text (owner, 2 December 2026).
  TEST_F(HostSbsTextProtectionGpuTest, ACornerLogoIsProtectedInTheSameMatteAsTheText) {
    struct block_t {
      std::uint32_t left, right, top, bottom;
    };
    constexpr block_t text {text_left, text_right, text_top, text_bottom}, logo {logo_left, logo_right, logo_top, logo_bottom};
    const auto well_inside = [](const block_t &b, std::uint32_t x, std::uint32_t y) {
      return x >= b.left + 2u && x + 2u < b.right && y >= b.top + 2u && y + 2u < b.bottom;
    };
    const auto around = [](const block_t &b, std::uint32_t x, std::uint32_t y) {
      return x + 2u >= b.left && x < b.right + 2u && y + 2u >= b.top && y < b.bottom + 2u;
    };
    set_scene(0.01f, 0.03f);
    for (const bool with_text : {false, true}) {
      SCOPED_TRACE(with_text ? "a logo and text" : "a logo alone");
      set_maps(with_text, true);
      ASSERT_TRUE(observe(with_text ? 2u : 1u, with_text ? 1'016'667u : 1'000'000u));
      ASSERT_EQ(step_[0u], protection::step_current);
      std::size_t missing = 0u, stray = 0u, as_text = 0u, as_logo = 0u, wrong_kind = 0u;
      for (std::uint32_t y = 0u; y < band_h; ++y) {
        for (std::uint32_t x = 0u; x < source_w; ++x) {
          const auto value = matte_[static_cast<std::size_t>(y) * source_w + x];
          ASSERT_LE(value, 2u);
          as_text += value == 1u;
          as_logo += value == 2u;
          missing += (well_inside(logo, x, y) || (with_text && well_inside(text, x, y))) && value == 0u;
          wrong_kind += (well_inside(logo, x, y) && value != 2u) || (with_text && well_inside(text, x, y) && value != 1u);
          stray += !around(logo, x, y) && !(with_text && around(text, x, y)) && value != 0u;
        }
      }
      EXPECT_EQ(missing, 0u) << "a logo or text pixel is not protected";
      EXPECT_EQ(wrong_kind, 0u) << "a logo pixel is not 2 or a text pixel not 1";
      EXPECT_EQ(stray, 0u);
      EXPECT_EQ(state_words_[v2::subtitle_plane_adaptive_offset + 13u], with_text ? as_text : as_logo)
        << "the plane counts the pixels that choose it: the text's, or the logo's when there is none";
      EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
      if (with_text) {
        EXPECT_FLOAT_EQ(plane(), level_for(0.01f)) << "the logo over a nearer scene does not push the text's plane";
      } else {
        EXPECT_FLOAT_EQ(plane(), level_for(0.03f)) << "the plane clears the scene under the logo";
      }
      expect_records_agree();
    }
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

  // A new line that follows the last one without a gap takes its own plane at once, as text that
  // appears does (owner, 2 December 2026); the same text then keeps following its plane.
  TEST_F(HostSbsTextProtectionGpuTest, ANewLineTakesItsPlaneAtOnceAndTheSameTextFollows) {
    set_maps(true);
    set_scene(0.01f, 0.0f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    EXPECT_FLOAT_EQ(plane(), level_for(0.01f));
    // The next line, most of it where the last one had none, over a nearer scene.
    set_maps(true, false, 100u, 820u);
    set_scene(0.03f, 0.0f);
    ASSERT_TRUE(observe(2u, 1'016'667u));
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_FLOAT_EQ(plane(), level_for(0.03f)) << "a new line is not pulled in from the last one's plane";
    expect_records_agree();
    // The same line over a farther scene follows it.
    set_scene(0.01f, 0.0f);
    ASSERT_TRUE(observe(3u, 1'033'334u));
    EXPECT_LT(plane(), level_for(0.03f));
    EXPECT_GT(plane(), level_for(0.01f));
    expect_records_agree();
    // A shorter line in the last one's place: all of its pixels were protected before, but most of
    // the last line's are gone. Judged both ways, it is new and takes its plane at once.
    set_maps(true, false, 300u, 560u);
    set_scene(0.03f, 0.0f);
    ASSERT_TRUE(observe(4u, 1'050'001u));
    EXPECT_FLOAT_EQ(plane(), level_for(0.03f)) << "a shorter line in the last one's place is a new line";
    expect_records_agree();
  }

  // The text is compared with the text: a corner logo that stays on screen, larger than the line,
  // does not make a change of line look like the same text (owner, 2 December 2026).
  TEST_F(HostSbsTextProtectionGpuTest, ALogoThatStaysDoesNotHideANewLine) {
    set_maps(true, true, 100u, 130u);
    set_scene(0.01f, 0.0f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    ASSERT_TRUE(observe(2u, 1'016'667u));
    EXPECT_FLOAT_EQ(plane(), level_for(0.01f));
    std::size_t text = 0u, logo = 0u;
    for (const auto value : matte_) {
      text += value == 1u;
      logo += value == 2u;
    }
    ASSERT_GT(text, 0u);
    ASSERT_GT(logo * 10u, (text + logo) * 7u) << "the logo is most of what is protected";
    set_maps(true, true, 700u, 730u);
    set_scene(0.03f, 0.0f);
    ASSERT_TRUE(observe(3u, 1'033'334u));
    EXPECT_FLOAT_EQ(plane(), level_for(0.03f)) << "the new line beside the logo takes its plane at once";
    expect_records_agree();
  }

  // A root the GPU decided is an observation like a forced one: with the network its mask is
  // current, without it the observation publishes that no mask is.
  TEST_F(HostSbsTextProtectionGpuTest, ARootTheGpuDecidedIsObservedLikeAForcedOne) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    ASSERT_TRUE(observe(1u, 1'000'000u, true, false, 1u));
    EXPECT_EQ(step_[0u], protection::step_current);
    EXPECT_EQ(step_[2u], 0u) << "its depth is its own";
    EXPECT_EQ(identity_words_[2u], 1u);
    EXPECT_EQ(identity_words_[20u], 1'000'000u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], v2::subtitle_condition_param_fully_active_value);
    EXPECT_FLOAT_EQ(plane(), level_for(0.01f));
    expect_records_agree();

    ASSERT_TRUE(observe(2u, 1'016'667u, false, false, 1u));
    EXPECT_NE(step_[0u], protection::step_current);
    EXPECT_EQ(identity_words_[2u], 0u);
    EXPECT_EQ(identity_words_[4u], 2u) << "the identity still names the observation";
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    expect_records_agree();
  }

  // The text of a frame is observed also when the root keeps the depth of an earlier frame. The
  // mask is this frame's, the plane is taken from the kept depth under it and keeps following
  // over time, and the identity names the clock of the depth the mask was observed against.
  TEST_F(HostSbsTextProtectionGpuTest, AKeptDepthStillGetsThisFramesText) {
    set_maps(false);
    set_scene(0.03f, 0.0f);
    ASSERT_TRUE(observe(1u, 1'000'000u));
    ASSERT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 0u);

    // Text appears on a frame whose depth is kept: it is protected at once.
    set_maps(true);
    ASSERT_TRUE(observe(2u, 1'016'667u, true, false, 1u, -1, 1'000'000u));
    EXPECT_EQ(step_[0u], protection::step_current);
    EXPECT_EQ(step_[2u], 1u) << "the step says the depth is a kept one";
    EXPECT_GT(std::count(matte_.begin(), matte_.end(), 1u), 0);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], v2::subtitle_condition_param_fully_active_value);
    EXPECT_FLOAT_EQ(plane(), level_for(0.03f));
    EXPECT_EQ(identity_words_[2u], 1u);
    EXPECT_EQ(identity_words_[4u], 2u) << "the mask is frame 2's";
    EXPECT_EQ(identity_words_[20u], 1'000'000u) << "observed against the depth of the first observation";
    EXPECT_EQ(identity_words_[21u], 0u);
    EXPECT_EQ(identity_words_[23u], 1u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_frame_offset], 2u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_observation_timestamp_offset], 1'016'667u);
    expect_records_agree();

    // The plane follows over the frames' own time while the depth stays the kept one.
    set_scene(0.01f, 0.0f);
    ASSERT_TRUE(observe(3u, 1'033'334u, true, false, 1u, -1, 1'000'000u));
    EXPECT_LT(plane(), level_for(0.03f));
    EXPECT_GT(plane(), level_for(0.01f));
    EXPECT_EQ(identity_words_[4u], 3u);
    EXPECT_EQ(identity_words_[20u], 1'000'000u);
    expect_records_agree();

    // The text goes: the kept depth's observation says so for this frame.
    set_maps(false);
    ASSERT_TRUE(observe(4u, 1'050'001u, true, false, 1u, -1, 1'000'000u));
    EXPECT_EQ(std::count(matte_.begin(), matte_.end(), 1u), 0);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 0u);
    EXPECT_EQ(identity_words_[2u], 1u);
    expect_records_agree();
  }

  // Only the GPU can decide to keep a depth, and a kept depth is never newer than the frame.
  TEST_F(HostSbsTextProtectionGpuTest, AKeptDepthMustBeTheGpusDecisionAndNotNewerThanTheFrame) {
    set_maps(true);
    set_scene(0.01f, 0.03f);
    // A forced root cannot have kept its depth: the root is not this completion's own.
    ASSERT_TRUE(observe(1u, 1'016'667u, true, false, 2u, -1, 1'000'000u));
    EXPECT_NE(step_[0u], protection::step_current);
    EXPECT_EQ(step_[1u], 2u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    expect_records_agree();
    // A scene newer than the frame is not the depth this frame was observed against.
    ASSERT_TRUE(observe(2u, 1'033'334u, true, false, 1u, -1, 1'050'000u));
    EXPECT_EQ(step_[0u], protection::step_current) << "the mask itself is this frame's";
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 0u);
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

  // A mask the host is given, a text game's own text, is the frame's text mask in place of the
  // mask network's. Each line answers for itself: a line the picture shows is protected, a line
  // the helper still reports but the picture no longer shows is let go. The plane, the identity
  // and the condition are the shared chain's, and the identity names the rows the text is in.
  TEST_F(HostSbsTextProtectionGpuTest, AGivenMaskProtectsTheLinesThePictureShows) {
    prepare_given();
    set_maps(false);  // the network has nothing to say here, and is not asked
    std::vector<float> base(static_cast<std::size_t>(field_w) * field_h, 0.01f);
    ASSERT_TRUE(texture(field_w, field_h, DXGI_FORMAT_R32_FLOAT, base.data(), field_w * 4u, base_srv_));

    // Both lines are on screen.
    set_picture({true, true});
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(1u, 1'000'000u, false));
    EXPECT_EQ(step_[0u], protection::step_current);
    auto counts = count_given();
    EXPECT_EQ(counts.on_line[0u], bar_pixels_per_line);
    EXPECT_EQ(counts.on_line[1u], bar_pixels_per_line);
    EXPECT_EQ(counts.elsewhere, 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], v2::subtitle_condition_param_fully_active_value);
    EXPECT_FLOAT_EQ(plane(), level_for(0.01f));
    EXPECT_EQ(identity_words_[2u], 1u);
    EXPECT_EQ(identity_words_[8u], source_w);
    EXPECT_EQ(identity_words_[9u], source_h);
    EXPECT_EQ(identity_words_[10u], given_top) << "the rows are the text's own, not the whole picture";
    EXPECT_EQ(identity_words_[11u], given_rows);
    EXPECT_EQ(identity_words_[23u], 1u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_adaptive_offset + 13u], 2u * bar_pixels_per_line);
    expect_records_agree();

    // The second line goes from the picture while the helper still reports it: only it is let go.
    set_picture({true, false});
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(2u, 1'016'667u, false));
    counts = count_given();
    EXPECT_EQ(counts.on_line[0u], bar_pixels_per_line);
    EXPECT_EQ(counts.on_line[1u], 0u);
    EXPECT_EQ(counts.elsewhere, 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    expect_records_agree();

    // The same on a frame whose depth is a kept one: the text is this frame's all the same.
    set_picture({false, true});
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(3u, 1'033'334u, false, false, 1u, -1, 1'016'667u));
    EXPECT_EQ(step_[2u], 1u);
    counts = count_given();
    EXPECT_EQ(counts.on_line[0u], 0u);
    EXPECT_EQ(counts.on_line[1u], bar_pixels_per_line);
    EXPECT_EQ(counts.elsewhere, 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    expect_records_agree();

    // Hidden text over the scene: nothing is protected, and the observation says so.
    set_picture({false, false});
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(4u, 1'050'001u, false));
    counts = count_given();
    EXPECT_EQ(counts.on_line[0u] + counts.on_line[1u] + counts.elsewhere, 0u);
    EXPECT_EQ(step_[0u], protection::step_current) << "the empty mask is still this observation's";
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    expect_records_agree();
  }

  // A game types a line in: the helper already has the whole line, the picture only its first
  // letters. The line answers stretch by stretch, so the letters on screen are protected and
  // those the screen does not have yet, further along, are not.
  TEST_F(HostSbsTextProtectionGpuTest, AGivenLineIsProtectedOnlyAsFarAsThePictureShowsIt) {
    prepare_given();
    set_maps(false);
    std::vector<float> base(static_cast<std::size_t>(field_w) * field_h, 0.01f);
    ASSERT_TRUE(texture(field_w, field_h, DXGI_FORMAT_R32_FLOAT, base.data(), field_w * 4u, base_srv_));
    constexpr std::uint32_t typed_to = 896u;  // a boundary of the 64-column blocks stretches are judged in
    set_picture({true, true}, typed_to);
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(1u, 1'000'000u, false));
    EXPECT_EQ(step_[0u], protection::step_current);
    std::size_t typed_missing = 0u, untyped_marked = 0u, off_text = 0u;
    for (std::uint32_t row = 0u; row < given_rows; ++row) {
      const bool on_line = line_of(given_top + row) >= 0;
      for (std::uint32_t x = 0u; x < source_w; ++x) {
        const bool marked = matte_[static_cast<std::size_t>(row) * source_w + x] == 1u;
        if (!(on_line && on_bar(x))) {
          off_text += marked;
        } else if (x < typed_to) {
          typed_missing += !marked;
        } else if (x >= typed_to + 128u) {
          // The block right after the last letter goes with it; two blocks on nothing is shown.
          untyped_marked += marked;
        }
      }
    }
    EXPECT_EQ(typed_missing, 0u);
    EXPECT_EQ(untyped_marked, 0u);
    EXPECT_EQ(off_text, 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    expect_records_agree();
  }

  // A frame of a text game for which the helper gives nothing has a mask all the same, an empty
  // one over the rows the last mask covered. Its records say there is no text, so the plane of
  // the line before is not left over for the next line, and the planes keep their size.
  TEST_F(HostSbsTextProtectionGpuTest, AFrameWithNothingGivenHasAnEmptyMaskOverTheSameRows) {
    prepare_given();
    set_maps(false);
    std::vector<float> base(static_cast<std::size_t>(field_w) * field_h, 0.01f);
    ASSERT_TRUE(texture(field_w, field_h, DXGI_FORMAT_R32_FLOAT, base.data(), field_w * 4u, base_srv_));
    EXPECT_FALSE(unit_.given_rows(source_w)) << "no mask was made yet";
    set_picture({true, true});
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(1u, 1'000'000u, false));
    ASSERT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    ASSERT_FLOAT_EQ(plane(), level_for(0.01f));
    const auto kept = unit_.given_rows(source_w);
    ASSERT_TRUE(kept);
    EXPECT_EQ(*kept, (std::array<UINT, 2u> {given_top, given_rows}));
    EXPECT_FALSE(unit_.given_rows(source_w + 16u)) << "the rows are of this picture's width";

    // The line goes and the helper reports nothing.
    set_picture({false, false});
    ASSERT_TRUE(give(false));
    ASSERT_TRUE(observe(2u, 1'016'667u, false));
    EXPECT_EQ(step_[0u], protection::step_current) << "an empty mask is a mask";
    const auto counts = count_given();
    EXPECT_EQ(counts.on_line[0u] + counts.on_line[1u] + counts.elsewhere, 0u);
    EXPECT_EQ(identity_words_[2u], 1u);
    EXPECT_EQ(identity_words_[10u], given_top);
    EXPECT_EQ(identity_words_[11u], given_rows);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    EXPECT_EQ(state_words_[v2::subtitle_plane_adaptive_offset + 13u], 0u);
    expect_records_agree();
    EXPECT_EQ(unit_.given_rows(source_w), kept);

    // The next line appears over a nearer scene: it takes its own plane at once.
    std::fill(base.begin(), base.end(), 0.03f);
    base_srv_.Reset();
    ASSERT_TRUE(texture(field_w, field_h, DXGI_FORMAT_R32_FLOAT, base.data(), field_w * 4u, base_srv_));
    set_picture({true, true});
    ASSERT_TRUE(give());
    ASSERT_TRUE(observe(3u, 1'033'334u, false));
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_current_count_word], 1u);
    EXPECT_FLOAT_EQ(plane(), level_for(0.03f));
    expect_records_agree();
  }

  // A given mask belongs to the frame it was made for: an observation that names other rows, or
  // one for which no mask was made, has no mask.
  TEST_F(HostSbsTextProtectionGpuTest, AGivenMaskIsOnlyTheFramesItWasMadeFor) {
    prepare_given();
    set_maps(false);
    std::vector<float> base(static_cast<std::size_t>(field_w) * field_h, 0.01f);
    ASSERT_TRUE(texture(field_w, field_h, DXGI_FORMAT_R32_FLOAT, base.data(), field_w * 4u, base_srv_));
    set_picture({true, true});
    ASSERT_TRUE(give());
    given_top_ = given_top + 16u;  // the completion names other rows than the mask was made for
    ASSERT_TRUE(observe(1u, 1'000'000u, false));
    EXPECT_NE(step_[0u], protection::step_current);
    EXPECT_EQ(identity_words_[2u], 0u);
    EXPECT_EQ(condition_words_[v2::subtitle_condition_param_active_word], 0u);
    expect_records_agree();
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
