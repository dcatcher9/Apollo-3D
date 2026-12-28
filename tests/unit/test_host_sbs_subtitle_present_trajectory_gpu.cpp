/**
 * @file tests/unit/test_host_sbs_subtitle_present_trajectory_gpu.cpp
 * @brief Letters over a changed picture and the bounded reuse of a packed presentation.
 *
 * Presentations made by hand, drawn by the production renderer. Their identity and matte test the
 * consumer; they are no evidence about the producer.
 */
#include <tests/tests_common.h>
#include <src/video_depth_estimator.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/eye_field.h>
#include <src/host_sbs/shader_cache.h>
#include <src/host_sbs/subtitle_render.h>
#include <src/host_sbs/text_groups.h>
#include <src/host_sbs/v2_geometry.h>
#include <src/platform/windows/host_sbs_v2_renderer.h>
#include <tests/fixtures/host_sbs_depth_state.h>
#include <tests/fixtures/host_sbs_draw_fields.h>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;

  struct rgba32f_t {
    float r, g, b, a;
  };

  struct rgba16_bits_t {
    std::uint16_t r, g, b, a;

    bool operator==(const rgba16_bits_t &) const = default;
  };

  struct subtitle_inputs_t {
    models::host_sbs_subtitle_render_constants_t constants;
    std::vector<std::uint32_t> matte;
    std::vector<rgba16_bits_t> snapshot;
    std::array<std::uint32_t, v2::text_identity_word_count> identity {};
  };

  /** Draws one picture into a packed pair with the live shader, or with the flat one. */
  class draw_fixture_t {
  public:
    bool initialize(std::string &error, const bool flat = false, const bool hardware = false) {
      flat_ = flat;
      constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
      if (FAILED(D3D11CreateDevice(nullptr, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, 0u, &level, 1u, D3D11_SDK_VERSION, &device_, nullptr, &context_))) {
        error = "D3D11 feature level 11 initialization failed";
        return false;
      }
      namespace cache = models::host_sbs_shader_cache;
      const std::filesystem::path root = SUNSHINE_SHADERS_DIR;
      if (flat) {
        const auto code = compile(root / "sbs_flat_identity_ps.hlsl", "main_ps", "ps_5_0", error);
        if (!code || FAILED(device_->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel_shader_))) {
          error += " could not create the flat pixel shader";
          return false;
        }
      } else {
        const auto sources = cache::snapshot_sources(root, cache::parallax_v2_live_renderer_specs);
        if (!sources || cache::source_closure_sha256(sources) != cache::parallax_v2_live_renderer_source_closure_sha256) {
          error = "the live renderer's sources are not the ones this program was built with";
          return false;
        }
        const auto code = cache::get(sources, cache::parallax_v2_live_renderer);
        if (!code || FAILED(device_->CreatePixelShader(code->data(), code->size(), nullptr, &pixel_shader_))) {
          error = "could not create the live pixel shader";
          return false;
        }
        if (!letters_.initialize(device_.Get(), root)) {
          error = "could not create the letters' programs";
          return false;
        }
      }
      const auto code = compile(root / "sbs_reprojection_vs.hlsl", "main_vs", "vs_5_0", error);
      if (!code || FAILED(device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex_shader_))) {
        error += " could not create the vertex shader";
        return false;
      }
      D3D11_SAMPLER_DESC desc {};
      desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      desc.MaxLOD = D3D11_FLOAT32_MAX;
      return SUCCEEDED(device_->CreateSamplerState(&desc, &sampler_));
    }

    /** The fields have one cell for each pixel of the picture. */
    bool render(const UINT width, const UINT height, const std::vector<rgba32f_t> &picture, const host_sbs_test::draw_fields_t &fields, const v2::state_words_t &state, const subtitle_inputs_t *subtitle, std::vector<std::byte> &packed, std::string &error) {
      const std::vector<float> base(fields.eyes.begin(), fields.eyes.begin() + fields.eyes.size() / 2u);
      const auto colour_view = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, width, height, picture);
      const auto base_view = texture(DXGI_FORMAT_R32_FLOAT, fields.width, fields.height, base);
      const auto eyes_view = texture(DXGI_FORMAT_R32_FLOAT, fields.width, 2u * fields.height, fields.eyes);
      const auto rows_view = texture(DXGI_FORMAT_R32_FLOAT, fields.row_width, fields.row_height, fields.rows);
      const auto state_view = structured(state.data(), sizeof(state), sizeof(state));
      const auto geometry = constants(models::host_sbs_v2_geometry_t {});
      if (!colour_view || !state_view || !geometry || !models::host_sbs_eye_field::attach(base_view.Get(), eyes_view.Get(), rows_view.Get())) {
        error = "could not create the picture, its fields or its state";
        return false;
      }

      ComPtr<ID3D11Texture2D> target, staging;
      ComPtr<ID3D11RenderTargetView> target_view;
      D3D11_TEXTURE2D_DESC desc {2u * width, height, 1u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT, {1u, 0u}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0u, 0u};
      if (FAILED(device_->CreateTexture2D(&desc, nullptr, &target)) || FAILED(device_->CreateRenderTargetView(target.Get(), nullptr, &target_view))) {
        error = "could not create the packed target";
        return false;
      }
      platf::dxgi::host_sbs_v2_draw_command_t command {
        .render_targets = {target_view.Get(), nullptr},
        .render_target_count = 1u,
        .vertex_shader = vertex_shader_.Get(),
        .pixel_shader = pixel_shader_.Get(),
        .viewport = {0.0f, 0.0f, 2.0f * width, 1.0f * height, 0.0f, 1.0f},
        .sampler = sampler_.Get(),
        .shader_resources = {colour_view.Get(), base_view.Get(), state_view.Get()},
        .geometry_constants = geometry.Get(),
      };
      ComPtr<ID3D11Buffer> subtitle_constants;
      ComPtr<ID3D11ShaderResourceView> matte, snapshot, identity;
      if (subtitle && !flat_) {
        subtitle_constants = constants(subtitle->constants);
        matte = texture(DXGI_FORMAT_R32_UINT, width, height, subtitle->matte);
        snapshot = texture(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, subtitle->snapshot);
        identity = structured(subtitle->identity.data(), sizeof(subtitle->identity), sizeof(std::uint32_t));
        const auto clock = std::uint64_t(subtitle->identity[25]) << 32u | subtitle->identity[24];
        const models::host_sbs_text_groups::draw_t draw {
          {colour_view.Get(), base_view.Get(), state_view.Get(), matte.Get(), snapshot.Get(), identity.Get()},
          geometry.Get(), subtitle_constants.Get(), sampler_.Get(), clock,
          static_cast<std::uint32_t>(models::input_color_space::srgb)
        };
        if (!letters_.dispatch(context_.Get(), matte.Get(), width, height, {int(fields.width), int(fields.height)}, {0u, 0u, fields.width, fields.height}, &draw).groups) {
          error = "the letters could not be prepared";
          return false;
        }
        command.subtitle_constants = subtitle_constants.Get();
        command.letters = letters_.letters();
      }
      constexpr float nothing[4] {};
      context_->ClearRenderTargetView(target_view.Get(), nothing);
      if (!platf::dxgi::record_host_sbs_v2_draw(context_.Get(), command)) {
        error = "the draw recorder refused complete operands";
        return false;
      }
      if (!nothing_left_bound()) {
        error = "the draw left a view or b3 bound";
        return false;
      }

      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(device_->CreateTexture2D(&desc, nullptr, &staging))) {
        error = "could not create the staging copy";
        return false;
      }
      context_->CopyResource(staging.Get(), target.Get());
      if (FAILED(context_->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        error = "could not read the packed picture";
        return false;
      }
      const std::size_t row = std::size_t {2u} * width * sizeof(rgba32f_t);
      packed.resize(row * height);
      for (UINT y = 0u; y < height; ++y) {
        std::memcpy(packed.data() + y * row, static_cast<const std::byte *>(mapped.pData) + std::size_t {y} * mapped.RowPitch, row);
      }
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

  private:
    static ComPtr<ID3DBlob> compile(const std::filesystem::path &file, const char *entry, const char *target, std::string &error) {
      ComPtr<ID3DBlob> code, errors;
      if (FAILED(D3DCompileFromFile(file.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors))) {
        error = errors ? static_cast<const char *>(errors->GetBufferPointer()) : "a shader does not compile";
        return {};
      }
      return code;
    }

    template<class Pixel>
    ComPtr<ID3D11ShaderResourceView> texture(const DXGI_FORMAT format, const UINT width, const UINT height, const std::vector<Pixel> &pixels) const {
      const D3D11_TEXTURE2D_DESC desc {width, height, 1u, 1u, format, {1u, 0u}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0u, 0u};
      const D3D11_SUBRESOURCE_DATA data {pixels.data(), width * static_cast<UINT>(sizeof(Pixel)), 0u};
      ComPtr<ID3D11Texture2D> resource;
      ComPtr<ID3D11ShaderResourceView> view;
      if (pixels.size() == std::size_t {width} * height && SUCCEEDED(device_->CreateTexture2D(&desc, &data, &resource))) {
        device_->CreateShaderResourceView(resource.Get(), nullptr, &view);
      }
      return view;
    }

    ComPtr<ID3D11ShaderResourceView> structured(const void *words, const std::size_t bytes, const std::size_t stride) const {
      const D3D11_BUFFER_DESC desc {static_cast<UINT>(bytes), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0u, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, static_cast<UINT>(stride)};
      const D3D11_SUBRESOURCE_DATA data {words, 0u, 0u};
      ComPtr<ID3D11Buffer> buffer;
      ComPtr<ID3D11ShaderResourceView> view;
      if (SUCCEEDED(device_->CreateBuffer(&desc, &data, &buffer))) {
        device_->CreateShaderResourceView(buffer.Get(), nullptr, &view);
      }
      return view;
    }

    template<class Value>
    ComPtr<ID3D11Buffer> constants(const Value &value) const {
      const D3D11_BUFFER_DESC desc {sizeof(value), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0u, 0u, 0u};
      const D3D11_SUBRESOURCE_DATA data {&value, 0u, 0u};
      ComPtr<ID3D11Buffer> buffer;
      device_->CreateBuffer(&desc, &data, &buffer);
      return buffer;
    }

    bool nothing_left_bound() const {
      std::array<ID3D11ShaderResourceView *, 16u> views {};
      context_->PSGetShaderResources(0u, static_cast<UINT>(views.size()), views.data());
      ComPtr<ID3D11Buffer> subtitle;
      context_->PSGetConstantBuffers(3u, 1u, &subtitle);
      bool unbound = !subtitle;
      for (auto *view : views) {
        unbound = unbound && !view;
        if (view) {
          view->Release();
        }
      }
      return unbound;
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VertexShader> vertex_shader_;
    ComPtr<ID3D11PixelShader> pixel_shader_;
    ComPtr<ID3D11SamplerState> sampler_;
    models::host_sbs_text_groups::pass_t letters_;
    bool flat_ = false;
  };

  subtitle_inputs_t make_subtitle_inputs(const UINT width, const UINT height, const v2::state_words_t &state) {
    subtitle_inputs_t input;
    input.constants = {1u, 0u, 7u, 0u, 0u, 0u, width, height};
    input.matte.resize(std::size_t {width} * height);
    input.snapshot.resize(input.matte.size(), {0u, 0u, 0u, 0x3c00u});
    auto &id = input.identity;
    id[0] = v2::text_identity_schema;
    id[1] = v2::text_identity_tag;
    id[2] = 1u;
    id[4] = 1u;
    id[6] = 7u;
    id[8] = width;
    id[9] = height;
    id[11] = height;
    id[12] = id[18] = width;
    id[13] = id[19] = height;
    id[20] = id[24] = state[v2::state_clock_low];
    id[21] = id[25] = state[v2::state_clock_high];
    id[22] = v2::text_identity_recipe;
    id[23] = 1u;
    id[26] = 1u;
    return input;
  }

  /** One text on a slope of the scene, and two pictures that no longer have its white letters. */
  struct subtitle_trajectory_t {
    static constexpr UINT width = 574u, height = 434u, row = 204u, a_x = 256u;
    v2::state_words_t state = host_sbs_test::depth_state({}, 0x200000001ull);
    host_sbs_test::draw_fields_t fields = host_sbs_test::make_draw_fields(
      width, height, {0u, 0u, width, height},
      [](const unsigned x, unsigned, int) {
        return std::clamp((float(x) - a_x - 8.0f) * 0.25f, -2.0f, 2.0f) / width;
      },
      [](float, float) {
        return 0.0f;
      }
    );
    std::vector<rgba32f_t> empty = std::vector<rgba32f_t>(std::size_t {width} * height);
    std::vector<rgba32f_t> a, b;
    subtitle_inputs_t subtitle_a = make_subtitle_inputs(width, height, state);
    draw_fixture_t renderer;
    std::string error;

    bool initialize() {
      const char *hardware = std::getenv("SUNSHINE_TEST_PRESENT_TRAJECTORY_HARDWARE");
      if (!renderer.initialize(error, false, hardware && std::string_view {hardware} == "1")) {
        return false;
      }
      for (UINT y = 0u; y < height; ++y) {
        for (UINT x = 0u; x < width; ++x) {
          empty[y * width + x] = {float(x) / 1024.0f, float(y) / 512.0f, 0.125f, 1.0f};
        }
      }
      a = empty;
      b = empty;
      subtitle_a.identity[4] = 17u;
      for (UINT y = row; y < row + 8u; ++y) {
        for (UINT x = a_x; x < a_x + 16u; ++x) {
          const auto i = y * width + x;
          a[i] = {1.0f, 1.0f, 1.0f, 1.0f};
          b[i] = {0.0f, 1.0f, 1.0f, 1.0f};
          subtitle_a.matte[i] = 1u;
          subtitle_a.snapshot[i] = {0x3c00u, 0x3c00u, 0x3c00u, 0x3c00u};
        }
      }
      return true;
    }

    bool draw(const std::vector<rgba32f_t> &picture, const subtitle_inputs_t *subtitle, std::vector<std::byte> &out) {
      return renderer.render(width, height, picture, fields, state, subtitle, out, error);
    }
  };

  std::size_t gpu_white_pixels(const std::vector<std::byte> &bytes) {
    std::size_t count = 0u;
    for (std::size_t offset = 0u; offset + sizeof(rgba32f_t) <= bytes.size(); offset += sizeof(rgba32f_t)) {
      rgba32f_t p {};
      std::memcpy(&p, bytes.data() + offset, sizeof(p));
      count += p.r == 1.0f && p.g == 1.0f && p.b == 1.0f;
    }
    return count;
  }
}  // namespace

TEST(HostSbsSubtitlePresentTrajectoryGpuTest, HeldTupleUsesActualCurrentBAndEmptyPixels) {
  subtitle_trajectory_t t;
  ASSERT_TRUE(t.initialize()) << t.error;
  const auto identity_before = t.subtitle_a.identity;
  const auto matte_before = t.subtitle_a.matte;
  const auto source_before = t.subtitle_a.snapshot;
  std::vector<std::byte> a_ui, a_base, b_held, b_base, empty_held, empty_base;
  ASSERT_TRUE(t.draw(t.a, &t.subtitle_a, a_ui)) << t.error;
  ASSERT_TRUE(t.draw(t.a, nullptr, a_base)) << t.error;
  ASSERT_NE(a_ui, a_base) << "A must actually be laid over the scene as one flat piece.";
  ASSERT_GT(gpu_white_pixels(a_ui), 0u);
  ASSERT_TRUE(t.draw(t.b, &t.subtitle_a, b_held)) << t.error;
  ASSERT_TRUE(t.draw(t.b, nullptr, b_base)) << t.error;
  EXPECT_EQ(b_held, b_base) << "Held A cannot borrow age or move new B.";
  EXPECT_EQ(gpu_white_pixels(b_held), 0u);
  ASSERT_TRUE(t.draw(t.empty, &t.subtitle_a, empty_held)) << t.error;
  ASSERT_TRUE(t.draw(t.empty, nullptr, empty_base)) << t.error;
  EXPECT_EQ(empty_held, empty_base) << "Current empty RGB revokes old A during group preparation.";
  EXPECT_EQ(gpu_white_pixels(empty_held), 0u);
  EXPECT_EQ(t.subtitle_a.identity, identity_before);
  EXPECT_EQ(t.subtitle_a.matte, matte_before);
  EXPECT_EQ(t.subtitle_a.snapshot, source_before);
}

TEST(HostSbsSubtitlePresentTrajectoryGpuTest, SharedPackedPolicyRetainsGpuAWhileChangedSourceHasNoCompletion) {
  using namespace std::chrono_literals;
  subtitle_trajectory_t t;
  ASSERT_TRUE(t.initialize()) << t.error;
  std::vector<std::byte> packed_a, b_current, empty_current;
  ASSERT_TRUE(t.draw(t.a, &t.subtitle_a, packed_a)) << t.error;
  ASSERT_TRUE(t.draw(t.b, &t.subtitle_a, b_current)) << t.error;
  ASSERT_TRUE(t.draw(t.empty, &t.subtitle_a, empty_current)) << t.error;
  ASSERT_NE(packed_a, b_current);
  ASSERT_NE(packed_a, empty_current);
  // These are authored policy observations, not measured elapsed GPU time and not a CUDA mock.
  // Pixel values on both sides are genuine executions of the pinned production renderer.
  for (const auto coded_age : {1ms, 33ms, models::host_sbs_v2_max_matched_repeat_age}) {
    SCOPED_TRACE(coded_age.count());
    const bool repeat = models::host_sbs_should_repeat_packed_presentation(
      models::host_sbs_renderer_e::parallax_v2, false, true, true, coded_age, false);
    ASSERT_TRUE(repeat);
    for (const auto *current : {&b_current, &empty_current}) {
      const auto &selected_gpu_bytes = repeat ? packed_a : *current;
      EXPECT_EQ(selected_gpu_bytes, packed_a);
      EXPECT_GT(gpu_white_pixels(selected_gpu_bytes), 0u);
      EXPECT_EQ(gpu_white_pixels(*current), 0u);
    }
  }
  EXPECT_FALSE(models::host_sbs_should_repeat_packed_presentation(
    models::host_sbs_renderer_e::parallax_v2, false, true, true,
    models::host_sbs_v2_max_matched_repeat_age + 1ms, false));
  EXPECT_FALSE(models::host_sbs_should_repeat_packed_presentation(
    models::host_sbs_renderer_e::parallax_v2, false, true, false, 1ms, false));
}

TEST(HostSbsSubtitlePresentTrajectoryGpuTest, FreshCurrentFlatClearsPackedAWithoutRestampingTheOwner) {
  subtitle_trajectory_t t;
  ASSERT_TRUE(t.initialize()) << t.error;
  draw_fixture_t flat;
  ASSERT_TRUE(flat.initialize(t.error, true)) << t.error;
  std::vector<std::byte> packed_a, flat_b, flat_empty;
  ASSERT_TRUE(t.draw(t.a, &t.subtitle_a, packed_a)) << t.error;
  const auto old_clock = std::array {t.subtitle_a.identity[20], t.subtitle_a.identity[21]};
  for (const auto *rgb : {&t.b, &t.empty}) {
    auto &out = rgb == &t.b ? flat_b : flat_empty;
    ASSERT_TRUE(flat.render(t.width, t.height, *rgb, t.fields, t.state, &t.subtitle_a, out, t.error)) << t.error;
    EXPECT_NE(out, packed_a);
    EXPECT_EQ(gpu_white_pixels(out), 0u);
  }
  EXPECT_EQ((std::array {t.subtitle_a.identity[20], t.subtitle_a.identity[21]}), old_clock);
}

TEST(HostSbsSubtitlePresentTrajectoryGpuTest, CurrentUiClockCannotBorrowCachedBaseObservation) {
  subtitle_trajectory_t t;
  ASSERT_TRUE(t.initialize()) << t.error;
  auto fresh_b = t.subtitle_a;
  fresh_b.identity[4] = 18u;
  fresh_b.identity[20] ^= 1u;
  for (auto &pixel : fresh_b.snapshot) pixel.r = 0u;
  std::vector<std::byte> rejected, base;
  ASSERT_TRUE(t.draw(t.b, &fresh_b, rejected)) << t.error;
  ASSERT_TRUE(t.draw(t.b, nullptr, base)) << t.error;
  EXPECT_EQ(rejected, base) << "A separately-clocked UI needs an explicit UI/Base join, never a forged old clock.";
}

TEST(HostSbsSubtitlePresentTrajectoryGpuTest, ExactUnchangedSourceMayKeepItsGpu3DWithoutAnAgeExpiry) {
  using namespace std::chrono_literals;
  subtitle_trajectory_t t;
  ASSERT_TRUE(t.initialize()) << t.error;
  std::vector<std::byte> first, current_same, base;
  ASSERT_TRUE(t.draw(t.a, &t.subtitle_a, first)) << t.error;
  ASSERT_TRUE(t.draw(t.a, &t.subtitle_a, current_same)) << t.error;
  ASSERT_TRUE(t.draw(t.a, nullptr, base)) << t.error;
  EXPECT_EQ(first, current_same);
  EXPECT_NE(current_same, base);
  EXPECT_TRUE(models::host_sbs_should_repeat_packed_presentation(
    models::host_sbs_renderer_e::parallax_v2, false, true, true, 1h, true));
}
