/** Production joined-inference regressions with and without the optional text mask network. */
#include <gtest/gtest.h>

#include "host_sbs_limiter_oracle.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <src/depth_coordinate_v2.h>
#include <src/host_sbs_shader_cache.h>
#include <src/host_sbs_text_protection.h>
#include <src/model_manager.h>
#include <src/prod_zipdepth_convex2x.h>
#include <src/tensorrt_engine_pool.h>
#include <src/video_depth_estimator.h>
#include <tests/fixtures/d3d11_device_release.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;
  namespace receipt = models::host_sbs_gpu_completion_receipt;

  struct private_assets_t {
    std::filesystem::path path;

    ~private_assets_t() {
      if (!path.empty()) {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
      }
    }

    bool create_without_mask_network(const std::filesystem::path &source, std::string &error) {
      // Stay on the packaged models' volume so large ONNX/engine files can be hardlinked.
      // Only a directory created by this instance can reach the cleanup owner above.
      for (unsigned attempt = 0u; attempt < 100u && path.empty(); ++attempt) {
        const auto candidate = source.parent_path() /
                               ("nomask-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(attempt));
        std::error_code ec;
        if (std::filesystem::create_directory(candidate, ec)) {
          path = candidate;
        } else if (ec) {
          error = ec.message();
          return false;
        }
      }
      if (path.empty()) {
        error = "Could not reserve private assets without the text mask network";
        return false;
      }
      std::error_code ec;
      std::filesystem::create_directory(path / "shaders", ec);
      if (ec) {
        error = ec.message();
        return false;
      }
      std::filesystem::copy(source / "shaders" / "directx", path / "shaders" / "directx", std::filesystem::copy_options::recursive, ec);
      if (ec) {
        error = ec.message();
        return false;
      }
      // Only the depth model and its engines are taken: the mask network's ONNX and engines stay behind.
      const std::string model {models::prod_zipdepth_convex2x::logical_model};
      for (const auto &entry : std::filesystem::directory_iterator(source)) {
        if (!entry.is_regular_file()) {
          continue;
        }
        const auto name = entry.path().filename().string();
        const bool engine = entry.path().extension() == ".engine";
        if (name != model + ".onnx" && !(engine && name.starts_with(model + "."))) {
          continue;
        }
        std::filesystem::create_hard_link(entry.path(), path / entry.path().filename(), ec);
        if (ec) {
          error = ec.message();
          return false;
        }
      }
      if (!std::filesystem::is_regular_file(path / (model + ".onnx"))) {
        error = "Missing packaged fused depth model";
        return false;
      }
      return !std::filesystem::exists(path / std::filesystem::path {models::text_mask_model_asset_path});
    }
  };

  bool read_words(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11ShaderResourceView *view, std::vector<std::uint32_t> &words) {
    if (!view) {
      return false;
    }
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    D3D11_RESOURCE_DIMENSION dimension {};
    resource->GetType(&dimension);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
      ComPtr<ID3D11Buffer> buffer, staging;
      if (FAILED(resource.As(&buffer))) {
        return false;
      }
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      if (desc.ByteWidth % sizeof(std::uint32_t) != 0u) {
        return false;
      }
      words.resize(desc.ByteWidth / sizeof(std::uint32_t));
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0u;
      desc.StructureByteStride = 0u;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) {
        return false;
      }
      context->CopyResource(staging.Get(), buffer.Get());
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return false;
      }
      std::memcpy(words.data(), mapped.pData, words.size() * sizeof(std::uint32_t));
      context->Unmap(staging.Get(), 0u);
      return true;
    }
    if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      return false;
    }
    ComPtr<ID3D11Texture2D> texture, staging;
    if (FAILED(resource.As(&texture))) {
      return false;
    }
    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    if ((desc.Format != DXGI_FORMAT_R32_FLOAT && desc.Format != DXGI_FORMAT_R32_UINT) || desc.MipLevels != 1u || desc.ArraySize != 1u) {
      return false;
    }
    const auto width = desc.Width, height = desc.Height;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0u;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) {
      return false;
    }
    context->CopyResource(staging.Get(), texture.Get());
    if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
      return false;
    }
    words.resize(static_cast<std::size_t>(width) * height);
    for (UINT y = 0u; y < height; ++y) {
      std::memcpy(words.data() + static_cast<std::size_t>(y) * width, static_cast<const std::byte *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch, static_cast<std::size_t>(width) * sizeof(std::uint32_t));
    }
    context->Unmap(staging.Get(), 0u);
    return true;
  }

  class TensorRtTextMaskAvailabilityGpuTest: public testing::Test {
  protected:
    static constexpr UINT width = 1280u, height = 720u;
    private_assets_t assets;
    // Declared before the device, so the device is really released after the fixture's other
    // D3D11 objects.
    d3d11_device_release_fixture::device_release_t device_release;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ShaderResourceView> source;

    void exercise_video_profiles(bool with_mask);

    void SetUp() override {
      const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
      if (!enabled || std::string_view {enabled} != "1") {
        GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
      }
      std::string error;
      const auto packaged = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
      ASSERT_TRUE(assets.create_without_mask_network(packaged, error)) << error;
      ASSERT_FALSE(std::filesystem::exists(assets.path / std::filesystem::path {models::text_mask_model_asset_path}));

      D3D_FEATURE_LEVEL actual {};
      constexpr D3D_FEATURE_LEVEL requested[] {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
      ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, requested, static_cast<UINT>(std::size(requested)), D3D11_SDK_VERSION, &device, &actual, &context)));
      device_release.watch(context.Get());

      std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
      for (UINT y = 0u; y < height; ++y) {
        for (UINT x = 0u; x < width; ++x) {
          const auto r = 32u + 159u * x / (width - 1u), g = 24u + 143u * y / (height - 1u);
          const auto b = 20u + ((x / 64u + y / 48u) % 2u) * 68u;
          pixels[static_cast<std::size_t>(y) * width + x] = 0xff000000u | (r << 16u) | (g << 8u) | b;
        }
      }
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1u;
      desc.ArraySize = 1u;
      desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      desc.SampleDesc.Count = 1u;
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const D3D11_SUBRESOURCE_DATA initial {pixels.data(), width * sizeof(std::uint32_t), 0u};
      ComPtr<ID3D11Texture2D> texture;
      ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, &initial, &texture)));
      ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &source)));
    }
  };
}  // namespace

TEST_F(TensorRtTextMaskAvailabilityGpuTest, MissingPackagedTextMaskPreservesJoinedDepthAndExactBase) {
  std::string error;
  const auto &calibration = v2::model_calibrations.front();
  const config::depth_model_info model {std::string {calibration.depth_model}, std::string {calibration.depth_model_url}};
  using estimator_t = models::video_depth_estimator;
  estimator_t estimator {device, context, assets.path, config::video_t::sbs_t {}, model,
                         estimator_t::normalized_depth_diagnostics_e::enabled};
  ASSERT_TRUE(estimator.is_valid());
  // The protection has its shaders and its weights; only the network that feeds it is absent.
  const models::text_protection_configuration_t protection {(assets.path / "shaders" / "directx").string()};
  ASSERT_TRUE(estimator.configure_text_protection(protection, error)) << error;

  // Every completion of this estimator publishes the scene's field with its intermediate fields.
  const auto expect_scene = [](const models::depth_observation_views_t &observation) {
    EXPECT_FALSE(observation.base_diagnostics_omitted);
    EXPECT_TRUE(observation.shadow_vertical_majorant);
    EXPECT_TRUE(observation.shadow_vertical_conditioned);
    ASSERT_TRUE(observation.shadow_base_final_parallax);
    EXPECT_EQ(observation.final_parallax(), observation.shadow_base_final_parallax.Get());
  };
  const auto expect_text_state_untouched = [&](const models::depth_observation_views_t &observation, std::uint64_t frame) {
    EXPECT_TRUE(observation.subtitle_work_suppressed);
    EXPECT_FALSE(models::subtitle_evidence_is_exact_frame(observation));
    EXPECT_FALSE(observation.subtitle_draw_publication);
    EXPECT_FALSE(observation.text_matte);
    std::vector<std::uint32_t> identity;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), observation.text_identity.Get(), identity));
    ASSERT_EQ(identity.size(), v2::text_identity_word_count);
    EXPECT_NE((std::uint64_t(identity[5]) << 32 | identity[4]), frame);
    EXPECT_EQ(identity[2], 0u);
  };
  const auto expect_no_protection = [&](const models::depth_observation_views_t &observation, std::uint64_t frame, std::uint64_t clock) {
    EXPECT_FALSE(observation.subtitle_work_suppressed);
    std::vector<std::uint32_t> identity;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), observation.text_identity.Get(), identity));
    ASSERT_EQ(identity.size(), v2::text_identity_word_count);
    EXPECT_EQ((std::uint64_t(identity[5]) << 32 | identity[4]), frame);
    EXPECT_EQ((std::uint64_t(identity[25]) << 32 | identity[24]), clock);
    EXPECT_EQ(identity[2], 0u);
    EXPECT_EQ(identity[v2::text_identity_matte_valid_word], 0u);
    // A matte that reaches the draw all the same is read with this identity, which says the
    // matte of this observation was not made: the draw protects nothing with it.
  };
  const auto wait_until_reusable = [&] {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    while (!estimator.can_accept_frame() && !estimator.has_terminal_failure() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    ASSERT_TRUE(estimator.can_accept_frame());
  };

  // A session may start during USER32 movement, before any ordinary observation. Suppression
  // must still publish real depth, and no text state.
  const auto initially_suppressed = estimator.estimate_depth(source.Get(), models::input_color_space::srgb,
    0x100000000ull, false, {}, models::depth_optional_work_mode_e::suppress_subtitle,
    {.observation_timestamp_us = 0x200000000ull}, 1u);
  ASSERT_TRUE(initially_suppressed.submission.inference_enqueued);
  ASSERT_FALSE(initially_suppressed.submission.text_mask_inference_enqueued);
  const auto initial_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_FALSE(estimator.has_terminal_failure());
  ASSERT_TRUE(initial_completed.observation.completed_frame_valid);
  EXPECT_EQ(initial_completed.observation.completed_frame_id, 0x100000000ull);
  ASSERT_TRUE(models::parallax_v2_result_is_authenticated(initial_completed.observation));
  ASSERT_NO_FATAL_FAILURE(expect_scene(initial_completed.observation));
  ASSERT_NO_FATAL_FAILURE(expect_text_state_untouched(initial_completed.observation, 0x100000000ull));

  // Ordinary observations: the joined depth is inferred and owned by its frame, and the text
  // records say that nothing is protected. The second one is also read by a late Dump 3D
  // snapshot, which changes none of that.
  for (std::uint64_t observation = 1u; observation <= 3u; ++observation) {
    const bool dump_snapshot = observation == 2u;
    const auto frame = 0x100000000ull + observation, clock = 0x200000000ull + observation * 33333u;
    SCOPED_TRACE(frame);
    ASSERT_NO_FATAL_FAILURE(wait_until_reusable());
    const auto submitted = estimator.estimate_depth(source.Get(), models::input_color_space::srgb, frame, false, {}, models::depth_optional_work_mode_e::ordinary, {.observation_timestamp_us = clock}, 1u);
    ASSERT_TRUE(submitted.submission.inference_enqueued);
    EXPECT_FALSE(submitted.submission.text_mask_inference_enqueued);
    const auto completed = estimator.finish_pending_depth_for_evaluation(models::input_color_space::srgb, dump_snapshot);
    ASSERT_FALSE(estimator.has_terminal_failure());
    ASSERT_TRUE(completed.observation.completed_frame_valid);
    EXPECT_EQ(completed.observation.completed_frame_id, frame);
    ASSERT_TRUE(models::parallax_v2_result_is_authenticated(completed.observation));
    EXPECT_EQ(completed.observation.publication.expected_work, models::near_identical_work_subtitle_observation);

    context->Flush();
    std::optional<receipt::receipt_t> publication;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      const auto batch = estimator.poll_publication_receipts();
      ASSERT_FALSE(batch.failed);
      if (batch.current_publication && receipt::matches_publication(*batch.current_publication, completed.observation.publication)) {
        publication = batch.current_publication;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    } while (std::chrono::steady_clock::now() < deadline);
    ASSERT_TRUE(publication);
    EXPECT_EQ(publication->depth, receipt::depth_disposition_e::infer);
    EXPECT_TRUE(publication->depth_cache_authorized());
    EXPECT_EQ(publication->depth_owner_frame_id, frame);
    EXPECT_EQ(publication->depth_owner_timestamp_us, clock);
    EXPECT_EQ(publication->subtitle, receipt::subtitle_disposition_e::abstention);
    EXPECT_TRUE(publication->subtitle_is_current());
    EXPECT_EQ(publication->subtitle_frame_id, frame);

    ASSERT_NO_FATAL_FAILURE(expect_scene(completed.observation));
    std::vector<std::uint32_t> base;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), completed.observation.shadow_base_final_parallax.Get(), base));
    EXPECT_EQ(base.size(), static_cast<std::size_t>(completed.observation.field_width) * completed.observation.field_height);
    if (dump_snapshot) {
      ASSERT_TRUE(completed.observation.raw_model_depth_snapshot);
      ASSERT_TRUE(completed.observation.model_input_snapshot);
    }
    ASSERT_NO_FATAL_FAILURE(expect_no_protection(completed.observation, frame, clock));
    EXPECT_TRUE(estimator.publication_is_current(completed.observation.publication));
  }

  // A context that excludes subtitle work, with or without a Dump 3D snapshot, still publishes
  // the scene's field and no text state; the ordinary observations before it keep naming
  // their own frames.
  for (std::uint64_t observation = 4u; observation <= 7u; ++observation) {
    const bool subtitle_disabled = observation == 7u;
    const bool dump_snapshot = observation == 5u || subtitle_disabled;
    const auto optional_work = subtitle_disabled ? models::depth_optional_work_mode_e::disable_subtitle :
                                                   models::depth_optional_work_mode_e::ordinary;
    const auto frame = 0x100000000ull + observation, clock = 0x200000000ull + observation * 33333u;
    SCOPED_TRACE(frame);
    ASSERT_NO_FATAL_FAILURE(wait_until_reusable());
    const auto submitted = estimator.estimate_depth(source.Get(), models::input_color_space::srgb, frame, false, {}, optional_work, {.observation_timestamp_us = clock}, 1u);
    ASSERT_TRUE(submitted.submission.inference_enqueued);
    const auto completed = estimator.finish_pending_depth_for_evaluation(models::input_color_space::srgb, dump_snapshot);
    ASSERT_FALSE(estimator.has_terminal_failure());
    ASSERT_TRUE(completed.observation.completed_frame_valid);
    EXPECT_EQ(completed.observation.completed_frame_id, frame);
    ASSERT_TRUE(models::parallax_v2_result_is_authenticated(completed.observation));
    EXPECT_EQ(completed.observation.subtitle_work_suppressed, subtitle_disabled);
    ASSERT_NO_FATAL_FAILURE(expect_scene(completed.observation));
    if (dump_snapshot) {
      ASSERT_TRUE(completed.observation.raw_model_depth_snapshot);
      ASSERT_TRUE(completed.observation.model_input_snapshot);
    }
    if (subtitle_disabled) {
      ASSERT_NO_FATAL_FAILURE(expect_text_state_untouched(completed.observation, frame));
    } else {
      ASSERT_NO_FATAL_FAILURE(expect_no_protection(completed.observation, frame, clock));
    }
  }
}

TEST(HostSbsWindowCompensation, UsesOnlyEligibleCapturedWidthsAndCapsSmallWindows) {
  using authority = models::depth_analysis_authority_e;
  models::depth_input_region_t region {1920u, 1080u, 0u, 0u, 960u, 540u, {0u, 0u, 868u, 868u},
                                        1u, authority::chromium_video};
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, false), std::sqrt(2.f));
  region.left = 200u;
  region.right = 1160u;
  region.bottom = 900u;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, false), std::sqrt(2.f));
  region.authority = authority::foreground_client;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, false), 1.f);
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, true), std::sqrt(2.f));
  region.source_width = 3840u;
  region.right = 2120u;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, true), std::sqrt(2.f));
  region.right = 840u;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, true), 1.5f);
  region.right = region.left;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, true), 1.f);
  region.left = 0u;
  region.right = region.source_width;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, true), 1.f);
  region.authority = authority::chromium_video;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, false), 1.f);
  region.analysis_generation = 0u;
  region.right = 960u;
  EXPECT_FLOAT_EQ(window_parallax_multiplier(region, false), 1.f);
}

TEST_F(TensorRtTextMaskAvailabilityGpuTest, VideoProfilesRetireOldRootAndPublishExactContent) {
  exercise_video_profiles(false);
}

TEST_F(TensorRtTextMaskAvailabilityGpuTest, PackagedMaskFollowsVideoProfileTransitions) {
  exercise_video_profiles(true);
}

TEST_F(TensorRtTextMaskAvailabilityGpuTest, OverBudgetSquareCannotStartAProfileOrPoisonTheNextFrame) {
  const auto &calibration = v2::model_calibrations.front();
  const config::depth_model_info model {std::string {calibration.depth_model}, std::string {calibration.depth_model_url}};
  models::video_depth_estimator target(device, context, assets.path, config::video_t::sbs_t {}, model);
  ASSERT_TRUE(target.is_valid());
  D3D11_TEXTURE2D_DESC desc {};
  desc.Width = desc.Height = 3326u;  // Fits the square grid, but exceeds the source pixel budget.
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> oversized;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &oversized)));
  const auto submit = [&](ID3D11ShaderResourceView *input, std::uint64_t frame) {
    return target.estimate_depth(input, models::input_color_space::srgb, frame, true, {},
      models::depth_optional_work_mode_e::disable_subtitle, {.observation_timestamp_us = frame * 33333u}, 1u);
  };
  ASSERT_TRUE(target.can_accept_frame());
  const auto rejected = submit(oversized.Get(), 1u);
  ASSERT_FALSE(rejected.submission.inference_enqueued);
  EXPECT_FALSE(rejected.submission.gpu_undecided_transaction_enqueued);
  ASSERT_FALSE(target.has_terminal_failure());
  ASSERT_TRUE(target.can_accept_frame());
  ASSERT_TRUE(submit(source.Get(), 2u).submission.inference_enqueued);
  const auto result = target.finish_pending_depth_for_evaluation(models::input_color_space::srgb, true);
  ASSERT_TRUE(models::parallax_v2_result_is_authenticated(result.observation));
  EXPECT_EQ(result.observation.completed_frame_id, 2u);
}

void TensorRtTextMaskAvailabilityGpuTest::exercise_video_profiles(bool with_mask) {
  using estimator_t = models::video_depth_estimator;
  using authority_t = models::depth_analysis_authority_e;
  const auto root = with_mask ? std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets" : assets.path;
  const auto &calibration = v2::model_calibrations.front();
  const config::depth_model_info model {std::string {calibration.depth_model}, std::string {calibration.depth_model_url}};
  estimator_t target(device, context, root, config::video_t::sbs_t {}, model,
    estimator_t::normalized_depth_diagnostics_e::enabled);
  ASSERT_TRUE(target.is_valid());
  if (with_mask) {
    std::string error;
    const models::text_protection_configuration_t protection {(root / "shaders" / "directx").string()};
    ASSERT_TRUE(target.configure_text_protection(protection, error)) << error;
  }
  const auto mode = with_mask ? models::depth_optional_work_mode_e::ordinary :
                                models::depth_optional_work_mode_e::disable_subtitle;
  const auto wait_ready = [&] {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {5};
    while (!target.can_accept_frame() && !target.has_terminal_failure() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    ASSERT_TRUE(target.can_accept_frame());
  };
  std::uint64_t frame = 0;
  const auto submit = [&](const models::depth_input_region_t &region) {
    ++frame;
    return target.estimate_depth(source.Get(), models::input_color_space::srgb, frame, true, region,
      mode, {.observation_timestamp_us = frame * 33333u}, 1u);
  };
  const auto check_mask = [&](const models::depth_observation_views_t &obs) {
    ASSERT_EQ(models::subtitle_evidence_is_exact_frame(obs), with_mask);
    if (!with_mask) {
      return;
    }
    ASSERT_TRUE(obs.subtitle_draw_publication);
    ASSERT_TRUE(obs.text_matte);
    const auto &region = obs.input_region;
    const auto shape = models::text_mask_shape_for(region.width(), region.height());
    EXPECT_EQ(obs.text_mask_width, static_cast<UINT>(shape.width));
    EXPECT_EQ(obs.text_mask_height, static_cast<UINT>(shape.height));
    // Verify the GPU identity copied for this draw, including the old root retired on a resize.
    std::vector<std::uint32_t> identity;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.text_identity.Get(), identity));
    ASSERT_EQ(identity.size(), v2::text_identity_word_count);
    EXPECT_EQ(identity[v2::text_identity_matte_valid_word], 1u);
    EXPECT_EQ((std::uint64_t(identity[5]) << 32 | identity[4]), obs.completed_frame_id);
    EXPECT_EQ(identity[8], region.width());
    EXPECT_EQ(identity[9], region.height());
    EXPECT_EQ(identity[12], static_cast<UINT>(obs.field_width));
    EXPECT_EQ(identity[13], static_cast<UINT>(obs.field_height));
    EXPECT_EQ(identity[16], region.tensor_content.left);
    EXPECT_EQ(identity[17], region.tensor_content.top);
    EXPECT_EQ(identity[18], region.tensor_content.right);
    EXPECT_EQ(identity[19], region.tensor_content.bottom);
  };
  // Keep a completed landscape root pending as the first portrait observation arrives.
  ASSERT_NO_FATAL_FAILURE(wait_ready());
  const auto first = submit({});
  ASSERT_TRUE(first.submission.inference_enqueued);
  ASSERT_EQ(first.submission.text_mask_inference_enqueued, with_mask);
  const auto exercise = [&](models::depth_source_rect_t rect, authority_t authority, int w, int h, bool reset) {
    SCOPED_TRACE(frame);
    models::depth_input_region_t region;
    if (authority != authority_t::full_source) {
      const auto plan = models::plan_host_sbs_v2_adaptive_video_region(rect, width, height);
      ASSERT_TRUE(plan);
      region = {width, height, rect.left, rect.top, rect.right, rect.bottom, plan->tensor_content,
                1u, authority};
    }
    ASSERT_NO_FATAL_FAILURE(wait_ready());
    if (frame == 1u) {
      const auto retired = submit(region);
      ASSERT_FALSE(retired.submission.inference_enqueued);
      ASSERT_FALSE(retired.submission.gpu_undecided_transaction_enqueued);
      ASSERT_TRUE(models::parallax_v2_result_is_authenticated(retired.observation));
      ASSERT_EQ(retired.observation.completed_frame_id, 1u);
      ASSERT_EQ(retired.observation.raw_width, 1540);
      ASSERT_EQ(retired.observation.raw_height, 868);
      ASSERT_NO_FATAL_FAILURE(check_mask(retired.observation));
      ASSERT_NO_FATAL_FAILURE(wait_ready());
    }
    // Run both browser and text game mappings, including a return to full source.
    const bool text_game = authority == authority_t::foreground_client && with_mask;
    target.set_pop_strength(2.f, .2f, text_game);
    const auto sent = submit(region);
    ASSERT_TRUE(sent.submission.inference_enqueued);
    ASSERT_EQ(sent.submission.text_mask_inference_enqueued, with_mask);
    ASSERT_FALSE(sent.submission.gpu_undecided_transaction_enqueued);
    const auto result = target.finish_pending_depth_for_evaluation(models::input_color_space::srgb, true);
    ASSERT_FALSE(target.has_terminal_failure());
    const auto &obs = result.observation;
    ASSERT_TRUE(models::parallax_v2_result_is_authenticated(obs));
    ASSERT_EQ(obs.completed_frame_id, frame);
    EXPECT_EQ(result.completion.input_domain_reset, reset);
    ASSERT_EQ(obs.raw_width, w);
    ASSERT_EQ(obs.raw_height, h);
    ASSERT_EQ(obs.input_region.authority, authority);
    const float multiplier = authority == authority_t::chromium_video || text_game ?
      std::min(1.5f, std::sqrt(float(width) / rect.width())) : 1.f;
    EXPECT_FLOAT_EQ(obs.parallax_v2_window_multiplier, multiplier);
    EXPECT_FLOAT_EQ(obs.parallax_v2_requested_gain, 2.f * v2::gain_per_pop);
    // At strength 2 the floor is the calibrated raw scale even when mapping is boosted.
    std::vector<std::uint32_t> state, stats;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.shadow_state.Get(), state));
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.shadow_frame_stats.Get(), stats));
    const float span = std::bit_cast<float>(stats.at(v2::frame_stat_percentile_high)) -
                       std::bit_cast<float>(stats.at(v2::frame_stat_percentile_low));
    EXPECT_FLOAT_EQ(std::bit_cast<float>(state.at(v2::gain_target_nearest)),
                    std::max(.5f * span, obs.parallax_v2_raw_coordinate_scale));
    std::vector<std::uint32_t> coordinates, candidates;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.shadow_coordinate.Get(), coordinates));
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.shadow_candidate_parallax.Get(), candidates));
    ASSERT_EQ(coordinates.size(), candidates.size());
    ASSERT_FALSE(coordinates.empty());
    for (std::size_t i = 0; i < coordinates.size(); i += 997u) {
      const float shifted = std::bit_cast<float>(coordinates[i]) + .2f;
      const float expected = std::clamp(2.f * v2::gain_per_pop * multiplier * shifted,
                                        -v2::direct_container_limit, v2::direct_container_limit);
      ASSERT_NEAR(std::bit_cast<float>(candidates[i]), expected, 1.e-7f) << i;
    }
    ASSERT_NO_FATAL_FAILURE(check_mask(obs));
    std::vector<std::uint32_t> pixels, raw;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.model_input_snapshot.Get(), pixels));
    ASSERT_TRUE(read_words(device.Get(), context.Get(), obs.raw_model_depth_snapshot.Get(), raw));
    ASSERT_EQ(pixels.size(), static_cast<std::size_t>(w * h * 3));
    ASSERT_EQ(raw.size(), static_cast<std::size_t>(w * h));
    ASSERT_TRUE(std::all_of(raw.begin(), raw.end(), [](auto word) {
      return std::isfinite(std::bit_cast<float>(word));
    }));
    const auto &content = obs.input_region.tensor_content;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int sx = std::clamp<int>(x, content.left, content.right - 1);
        const int sy = std::clamp<int>(y, content.top, content.bottom - 1);
        if (sx == x && sy == y) {
          continue;
        }
        for (int ch = 0; ch < 3; ++ch) {
          ASSERT_EQ(pixels[(ch * h + y) * w + x], pixels[(ch * h + sy) * w + sx]);
        }
      }
    }
  };
  ASSERT_NO_FATAL_FAILURE(exercise({200, 40, 560, 680}, authority_t::chromium_video, 868, 1540, true));
  ASSERT_NO_FATAL_FAILURE(exercise({240, 40, 600, 680}, authority_t::chromium_video, 868, 1540, false));
  ASSERT_NO_FATAL_FAILURE(exercise({240, 40, 720, 680}, authority_t::chromium_video, 868, 1148, true));
  ASSERT_NO_FATAL_FAILURE(exercise({100, 50, 700, 650}, authority_t::foreground_client, 868, 868, true));
  ASSERT_NO_FATAL_FAILURE(exercise({100, 50, 900, 650}, authority_t::foreground_client, 1148, 868, true));
  ASSERT_NO_FATAL_FAILURE(exercise({20, 10, 1260, 530}, authority_t::foreground_client, 2072, 868, true));
  // A 3.5:1 window switches only the mask profile while the depth grid stays wide.
  ASSERT_NO_FATAL_FAILURE(exercise({80, 100, 1200, 420}, authority_t::foreground_client, 2072, 868, true));
  ASSERT_NO_FATAL_FAILURE(exercise({}, authority_t::full_source, 1540, 868, true));
}

TEST_F(TensorRtTextMaskAvailabilityGpuTest, PaddedLiveBaseRestoresFullDiagnosticsForLateSnapshot) {
  namespace shaders = models::host_sbs_shader_cache;
  const auto shader_sources = shaders::snapshot_sources(assets.path / "shaders" / "directx", shaders::parallax_v2_producer_specs);
  ASSERT_TRUE(shader_sources);
  ASSERT_EQ(shaders::source_closure_sha256(shader_sources), v2::shader_source_closure_sha256);
  for (const auto &spec : {shaders::depth_coordinate_v2_map_compact, shaders::depth_coordinate_v2_vertical_limit_compact, shaders::depth_coordinate_v2_limit_compact}) {
    const auto bytecode = shaders::get_embedded(shader_sources, spec);
    ASSERT_TRUE(bytecode) << spec.filename;
    ComPtr<ID3D11ComputeShader> shader;
    ASSERT_TRUE(SUCCEEDED(device->CreateComputeShader(bytecode->data(), bytecode->size(), nullptr, &shader))) << spec.filename;
  }

  using estimator_t = models::video_depth_estimator;
  const auto &calibration = v2::model_calibrations.front();
  const config::depth_model_info model {std::string {calibration.depth_model}, std::string {calibration.depth_model_url}};
  const auto make_estimator = [&]() {
    return std::make_unique<estimator_t>(
      device, context, assets.path, config::video_t::sbs_t {}, model,
      estimator_t::normalized_depth_diagnostics_e::disabled
    );
  };

  constexpr models::depth_source_rect_t crop {300u, 100u, 950u, 620u};
  const auto plan = models::plan_host_sbs_v2_adaptive_video_region(crop, width, height);
  ASSERT_TRUE(plan);
  const auto coarse = plan->tensor_shape;
  const auto high = models::host_sbs_convex2x_field_shape(coarse);
  ASSERT_TRUE(high);
  const auto content = models::host_sbs_convex2x_content_rect(plan->tensor_content, coarse);
  ASSERT_TRUE(content);
  ASSERT_GT(content->left, 0u);
  ASSERT_LT(content->right, static_cast<std::uint32_t>(high->width));
  ASSERT_GT(content->width(), v2::limiter_serial_max_lines);
  const models::depth_input_region_t region {
    .source_width = width,
    .source_height = height,
    .left = crop.left,
    .top = crop.top,
    .right = crop.right,
    .bottom = crop.bottom,
    .tensor_content = plan->tensor_content,
    .analysis_generation = 1u,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };

  const auto expect_field = [&](ID3D11ShaderResourceView *view, const std::vector<float> &expected, const char *name) {
    std::vector<std::uint32_t> actual;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), view, actual)) << name;
    ASSERT_EQ(actual.size(), expected.size()) << name;
    const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin(), [](float value, std::uint32_t word) {
      return std::bit_cast<std::uint32_t>(value) == word;
    });
    if (mismatch.first != expected.end()) {
      const auto index = mismatch.first - expected.begin();
      ADD_FAILURE() << name << " differs at " << index % high->width << ',' << index / high->width
                    << " expected bits=" << std::bit_cast<std::uint32_t>(*mismatch.first)
                    << " actual bits=" << *mismatch.second;
    }
  };

  const auto complete = [&](estimator_t &target, std::uint64_t frame, bool snapshot, models::depth_step_result_t &result) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    while (!target.can_accept_frame() && !target.has_terminal_failure() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    ASSERT_TRUE(target.can_accept_frame());
    const auto mode = frame <= 3u ? models::depth_optional_work_mode_e::ordinary :
                                    models::depth_optional_work_mode_e::disable_subtitle;
    const auto submitted = target.estimate_depth(source.Get(), models::input_color_space::srgb, frame, false,
      region, mode, {.observation_timestamp_us = frame * 33333u}, 1u);
    ASSERT_TRUE(submitted.submission.inference_enqueued);
    ASSERT_FALSE(submitted.submission.gpu_undecided_transaction_enqueued);
    // The Dump 3D request arrives after submission and before the direct completion.
    result = target.finish_pending_depth_for_evaluation(models::input_color_space::srgb, snapshot);
    ASSERT_FALSE(target.has_terminal_failure());
    ASSERT_TRUE(models::parallax_v2_result_is_authenticated(result.observation));
    ASSERT_EQ(result.observation.completed_frame_id, frame);
  };

  constexpr std::uint64_t frame_count = 6u;
  // Collect diagnostics with a separate camera history and release the reference estimator
  // before creating the live estimator. Only one TensorRT context is admitted per model.
  std::vector<std::vector<float>> reference_candidates(frame_count);
  {
    const auto full_grid = make_estimator();
    ASSERT_TRUE(full_grid->is_valid());
    for (std::uint64_t frame = 1u; frame <= frame_count; ++frame) {
      SCOPED_TRACE(frame);
      models::depth_step_result_t reference;
      ASSERT_NO_FATAL_FAILURE(complete(*full_grid, frame, true, reference));
      std::vector<std::uint32_t> words;
      ASSERT_TRUE(read_words(device.Get(), context.Get(), reference.observation.shadow_candidate_parallax.Get(), words));
      auto &candidate = reference_candidates[frame - 1u];
      candidate.resize(words.size());
      std::transform(words.begin(), words.end(), candidate.begin(), std::bit_cast<float, std::uint32_t>);
    }
  }

  const auto estimator = make_estimator();
  ASSERT_TRUE(estimator->is_valid());
  for (std::uint64_t frame = 1u; frame <= frame_count; ++frame) {
    SCOPED_TRACE(frame);
    const bool snapshot = frame % 3u == 2u;
    models::depth_step_result_t completed;
    ASSERT_NO_FATAL_FAILURE(complete(*estimator, frame, snapshot, completed));
    const auto &observation = completed.observation;
    ASSERT_FALSE(observation.gpu_undecided_completion);
    ASSERT_EQ(observation.field_content, *content);
    ASSERT_EQ(observation.field_width, high->width);
    ASSERT_EQ(observation.field_height, high->height);
    ASSERT_EQ(observation.base_diagnostics_omitted, !snapshot);
    ASSERT_EQ(static_cast<bool>(observation.shadow_candidate_parallax), snapshot);
    ASSERT_EQ(static_cast<bool>(observation.shadow_vertical_majorant), snapshot);
    ASSERT_EQ(static_cast<bool>(observation.shadow_vertical_conditioned), snapshot);
    ASSERT_EQ(static_cast<bool>(observation.raw_model_depth_snapshot), snapshot);
    ASSERT_EQ(static_cast<bool>(observation.model_input_snapshot), snapshot);

    const auto &candidate = reference_candidates[frame - 1u];
    const auto vertical = host_sbs_test::exact_q30_vertical_oracle(candidate, high->width, high->height, content->width());
    ASSERT_EQ(vertical.majorant.size(), candidate.size());
    ASSERT_EQ(vertical.conditioned.size(), candidate.size());
    const auto base = host_sbs_test::exact_q30_horizontal_oracle(vertical.conditioned, high->width, high->height, content->width());
    ASSERT_NO_FATAL_FAILURE(expect_field(observation.shadow_base_final_parallax.Get(), base, "Base"));
    if (snapshot) {
      ASSERT_NO_FATAL_FAILURE(expect_field(observation.shadow_candidate_parallax.Get(), candidate, "candidate"));
      ASSERT_NO_FATAL_FAILURE(expect_field(observation.shadow_vertical_majorant.Get(), vertical.majorant, "vertical majorant"));
      ASSERT_NO_FATAL_FAILURE(expect_field(observation.shadow_vertical_conditioned.Get(), vertical.conditioned, "vertical conditioned"));
    }
  }
}

// The stream's first forced root has no subtitle context and does not run the mask network. It
// captures the network's graph all the same, so the first root that arms the network only runs
// it, and it publishes what the same root publishes on a host without the network.
TEST_F(TensorRtTextMaskAvailabilityGpuTest, FirstForcedRootCapturesTheMaskGraphAndPublishesAsWithoutTheNetwork) {
  using estimator_t = models::video_depth_estimator;
  const auto packaged = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  if (!std::filesystem::is_regular_file(packaged / std::filesystem::path {models::text_mask_model_asset_path})) {
    GTEST_SKIP() << "The packaged text mask network is not here; the capture needs it.";
  }
  const auto &calibration = v2::model_calibrations.front();
  const config::depth_model_info model {std::string {calibration.depth_model}, std::string {calibration.depth_model_url}};

  // What a completed root published, without the identities that differ between two estimators.
  struct published_t {
    bool mask_armed = false;
    bool subtitle_work_suppressed = false, exact_frame_evidence = false, draw_publication = false, text_matte = false;
    std::uint32_t expected_work = 0u, flags = 0u, width = 0u, height = 0u;
    receipt::submission_class_e submission_class = receipt::submission_class_e::invalid;
    receipt::host_subtitle_outcome_e host_subtitle_outcome = receipt::host_subtitle_outcome_e::suppressed;
    bool depth_only_history = false, text_given = false;
    receipt::depth_disposition_e depth = receipt::depth_disposition_e::invalid;
    receipt::subtitle_disposition_e subtitle = receipt::subtitle_disposition_e::invalid;
    bool depth_cache_authorized = false, subtitle_is_current = false, text_protected = false;
    std::uint64_t depth_owner_frame = 0u, depth_owner_clock = 0u;
    std::vector<std::uint32_t> identity;

    bool operator==(const published_t &) const = default;
  };
  const auto complete = [&](estimator_t &target, std::uint64_t frame, std::uint64_t clock, models::depth_optional_work_mode_e mode, published_t &published) {
    const auto reusable_deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    while (!target.can_accept_frame() && !target.has_terminal_failure() && std::chrono::steady_clock::now() < reusable_deadline) {
      std::this_thread::yield();
    }
    ASSERT_TRUE(target.can_accept_frame());
    const auto submitted = target.estimate_depth(source.Get(), models::input_color_space::srgb, frame, false, {}, mode, {.observation_timestamp_us = clock}, 1u);
    ASSERT_TRUE(submitted.submission.inference_enqueued);
    ASSERT_FALSE(submitted.submission.gpu_undecided_transaction_enqueued);
    published.mask_armed = submitted.submission.text_mask_inference_enqueued;
    const auto completed = target.finish_pending_depth_for_evaluation();
    ASSERT_FALSE(target.has_terminal_failure());
    ASSERT_TRUE(completed.observation.completed_frame_valid);
    ASSERT_EQ(completed.observation.completed_frame_id, frame);
    ASSERT_TRUE(models::parallax_v2_result_is_authenticated(completed.observation));
    const auto &observation = completed.observation;
    published.subtitle_work_suppressed = observation.subtitle_work_suppressed;
    published.exact_frame_evidence = models::subtitle_evidence_is_exact_frame(observation);
    published.draw_publication = static_cast<bool>(observation.subtitle_draw_publication);
    published.text_matte = static_cast<bool>(observation.text_matte);
    published.expected_work = observation.publication.expected_work;
    published.flags = observation.publication.flags;
    published.width = observation.publication.width;
    published.height = observation.publication.height;
    published.submission_class = observation.publication.submission_class;
    published.host_subtitle_outcome = observation.publication.host_subtitle_outcome;
    published.depth_only_history = observation.publication.depth_only_history;
    published.text_given = observation.publication.text_given;

    context->Flush();
    std::optional<receipt::receipt_t> publication;
    const auto receipt_deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      const auto batch = target.poll_publication_receipts();
      ASSERT_FALSE(batch.failed);
      if (batch.current_publication && receipt::matches_publication(*batch.current_publication, observation.publication)) {
        publication = batch.current_publication;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    } while (std::chrono::steady_clock::now() < receipt_deadline);
    ASSERT_TRUE(publication);
    published.depth = publication->depth;
    published.subtitle = publication->subtitle;
    published.depth_cache_authorized = publication->depth_cache_authorized();
    published.subtitle_is_current = publication->subtitle_is_current();
    published.text_protected = publication->text_protected;
    published.depth_owner_frame = publication->depth_owner_frame_id;
    published.depth_owner_clock = publication->depth_owner_timestamp_us;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), observation.text_identity.Get(), published.identity));
    ASSERT_EQ(published.identity.size(), v2::text_identity_word_count);
  };

  constexpr std::uint64_t first_frame = 0x300000001ull, first_clock = 0x400000000ull + 33333u;
  constexpr auto no_context = models::depth_optional_work_mode_e::disable_subtitle;

  // The same first root on a host without the network. Only one TensorRT context is admitted
  // per model, so this estimator is released before the next one is made.
  published_t without_network;
  {
    estimator_t reference {device, context, assets.path, config::video_t::sbs_t {}, model,
                           estimator_t::normalized_depth_diagnostics_e::disabled};
    ASSERT_TRUE(reference.is_valid());
    ASSERT_NO_FATAL_FAILURE(complete(reference, first_frame, first_clock, no_context, without_network));
    EXPECT_EQ(reference.text_mask_graph_capture_count_for_test(), 0u);
  }
  EXPECT_FALSE(without_network.mask_armed);
  EXPECT_TRUE(without_network.subtitle_work_suppressed);

  estimator_t estimator {device, context, packaged, config::video_t::sbs_t {}, model,
                         estimator_t::normalized_depth_diagnostics_e::disabled};
  ASSERT_TRUE(estimator.is_valid());
  EXPECT_EQ(estimator.text_mask_graph_capture_count_for_test(), 0u);

  // The first forced root: the graph is captured, the network is not armed, and every record is
  // the one of the host without the network. The text state is left alone.
  published_t first;
  ASSERT_NO_FATAL_FAILURE(complete(estimator, first_frame, first_clock, no_context, first));
  ASSERT_EQ(estimator.text_mask_graph_capture_count_for_test(), 1u)
    << "The first forced root captures the mask network's graph";
  EXPECT_FALSE(first.mask_armed);
  EXPECT_EQ(first, without_network);
  EXPECT_TRUE(first.subtitle_work_suppressed);
  EXPECT_FALSE(first.exact_frame_evidence);
  EXPECT_FALSE(first.draw_publication);
  EXPECT_FALSE(first.text_matte);
  EXPECT_EQ(first.expected_work, 0u);
  EXPECT_EQ(first.depth, receipt::depth_disposition_e::infer);
  EXPECT_TRUE(first.depth_cache_authorized);
  EXPECT_EQ(first.depth_owner_frame, first_frame);
  EXPECT_EQ(first.depth_owner_clock, first_clock);
  EXPECT_FALSE(first.text_protected);
  EXPECT_NE(first.identity[4], first_frame);
  EXPECT_EQ(first.identity[2], 0u);

  // A second forced root without a context neither maps the network nor captures again, and
  // leaves the same text state.
  published_t second;
  ASSERT_NO_FATAL_FAILURE(complete(estimator, first_frame + 1u, first_clock + 33333u, no_context, second));
  EXPECT_EQ(estimator.text_mask_graph_capture_count_for_test(), 1u);
  EXPECT_FALSE(second.mask_armed);
  EXPECT_EQ(second.expected_work, first.expected_work);
  EXPECT_EQ(second.subtitle, first.subtitle);
  EXPECT_EQ(second.identity, first.identity);

  // The first root that arms the network finds its graph captured and only runs it.
  published_t armed;
  ASSERT_NO_FATAL_FAILURE(complete(estimator, first_frame + 2u, first_clock + 66666u, models::depth_optional_work_mode_e::ordinary, armed));
  ASSERT_TRUE(armed.mask_armed) << "This source and context arm the mask network";
  EXPECT_EQ(estimator.text_mask_graph_capture_count_for_test(), 1u)
    << "The first armed root does not capture the mask network's graph again";
  EXPECT_FALSE(armed.subtitle_work_suppressed);
  EXPECT_EQ(armed.expected_work & models::near_identical_work_optional_text_mask, models::near_identical_work_optional_text_mask);
  EXPECT_TRUE(armed.subtitle_is_current);
}

TEST_F(TensorRtTextMaskAvailabilityGpuTest, LiveTextMaskAttachesOnceAfterThePendingDepthPublication) {
  using estimator_t = models::video_depth_estimator;
  const auto packaged = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  if (!std::filesystem::is_regular_file(packaged / std::filesystem::path {models::text_mask_model_asset_path})) {
    GTEST_SKIP() << "Late adoption requires the packaged text mask network.";
  }
  const auto &calibration = v2::model_calibrations.front();
  const config::depth_model_info model {std::string {calibration.depth_model}, std::string {calibration.depth_model_url}};
  // Deliberately hold the actual per-device text loader while depth initializes
  // and submits. A synchronous regression times out and fails instead of hanging.
  namespace pool = models::tensorrt_engine_pool;
  auto &api = cuda_driver_api::get();
  CUdevice adapter = -1;
  ASSERT_TRUE(pool::ensure_cuda_initialized(api));
  ASSERT_TRUE(pool::cuda_device_for_d3d(api, device.Get(), adapter));
  pool::engine_artifact artifact;
  ASSERT_TRUE(pool::ensure_text_mask_tensorrt_engine_for_device(packaged, api, adapter, artifact));
  std::promise<void> held;
  std::atomic_bool timed_out = false;
  std::jthread blocker([&](std::stop_token stop) {
    auto lock = pool::lock_engine_initialization(std::to_string(adapter) + ":" + artifact.name);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {60};
    held.set_value();
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    }
    timed_out = !stop.stop_requested();
  });
  ASSERT_EQ(held.get_future().wait_for(std::chrono::seconds {5}), std::future_status::ready);
  const auto wake = std::make_shared<std::promise<void>>();
  auto notified = wake->get_future();
  estimator_t estimator {device, context, packaged, config::video_t::sbs_t {}, model,
                         estimator_t::normalized_depth_diagnostics_e::disabled, [wake] { wake->set_value(); }};
  ASSERT_TRUE(estimator.is_valid());
  std::string error;
  const models::text_protection_configuration_t protection {(packaged / "shaders" / "directx").string()};
  ASSERT_TRUE(estimator.configure_text_protection(protection, error)) << error;

  ASSERT_FALSE(estimator.live_text_mask_ready_to_adopt());
  const auto wait_ready = [&] {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {5};
    while (!estimator.can_accept_frame() && !estimator.has_terminal_failure() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    ASSERT_TRUE(estimator.can_accept_frame());
  };

  constexpr std::uint64_t first_frame = 0x500000001ull, first_clock = 0x600000001ull;
  models::gpu_adaptive_reuse_request request {.observation_timestamp_us = first_clock};
  for (std::uint64_t epoch = 1u; epoch <= 2u; ++epoch) {
    SCOPED_TRACE(epoch);
    const bool attached = epoch == 2u;
    const auto frame = first_frame + epoch - 1u;
    ASSERT_NO_FATAL_FAILURE(wait_ready());
    const auto sent = estimator.estimate_depth(source.Get(), models::input_color_space::srgb, frame, false, {},
      models::depth_optional_work_mode_e::ordinary, request, epoch);
    ASSERT_TRUE(sent.submission.inference_enqueued);
    ASSERT_FALSE(sent.submission.gpu_undecided_transaction_enqueued);
    EXPECT_EQ(sent.submission.text_mask_inference_enqueued, attached);
    EXPECT_EQ(estimator.text_mask_graph_capture_count_for_test(), attached ? 1u : 0u);
    if (!attached) {
      ASSERT_FALSE(estimator.live_text_mask_ready_to_adopt());
      blocker.request_stop();
      blocker.join();
      ASSERT_FALSE(timed_out.load());
      ASSERT_EQ(notified.wait_for(std::chrono::seconds {180}), std::future_status::ready);
      // CUDA can already be idle. The unpublished observation still owns the old bindings.
      ASSERT_NO_FATAL_FAILURE(wait_ready());
      ASSERT_FALSE(estimator.try_adopt_live_text_mask());
      ASSERT_TRUE(estimator.live_text_mask_ready_to_adopt());
    }

    const auto completed = estimator.finish_pending_depth_for_evaluation();
    ASSERT_FALSE(estimator.has_terminal_failure());
    const auto &observation = completed.observation;
    ASSERT_TRUE(models::parallax_v2_result_is_authenticated(observation));
    ASSERT_EQ(observation.completed_frame_id, frame);
    if (attached) {
      EXPECT_FALSE(completed.completion.input_domain_reset);
    }
    EXPECT_EQ(observation.publication.submission_class, receipt::submission_class_e::force_infer);
    EXPECT_EQ(observation.publication.expected_work, attached ?
      models::near_identical_work_optional_text_mask : models::near_identical_work_subtitle_observation);

    context->Flush();
    std::optional<receipt::receipt_t> publication;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      const auto batch = estimator.poll_publication_receipts();
      ASSERT_FALSE(batch.failed);
      if (batch.current_publication && receipt::matches_publication(*batch.current_publication, observation.publication)) {
        publication = batch.current_publication;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    } while (std::chrono::steady_clock::now() < deadline);
    ASSERT_TRUE(publication);
    ASSERT_TRUE(publication->depth_cache_authorized());
    EXPECT_EQ(publication->depth, receipt::depth_disposition_e::infer);
    EXPECT_EQ(publication->depth_owner_frame_id, frame);
    EXPECT_EQ(publication->depth_owner_timestamp_us, request.observation_timestamp_us);
    EXPECT_TRUE(publication->subtitle_is_current());
    EXPECT_EQ(publication->subtitle, attached ?
      receipt::subtitle_disposition_e::optional_text_mask : receipt::subtitle_disposition_e::abstention);
    std::vector<std::uint32_t> identity;
    ASSERT_TRUE(read_words(device.Get(), context.Get(), observation.text_identity.Get(), identity));
    ASSERT_EQ(identity.size(), v2::text_identity_word_count);
    EXPECT_EQ(identity[v2::text_identity_matte_valid_word], attached ? 1u : 0u);

    if (!attached) {
      // Same pixels and an authorized baseline. The new subtitle epoch must force the first
      // joined launch and capture the child without resetting the depth analysis domain.
      request = models::make_gpu_adaptive_request(frame + 1u, true, &*publication, observation.publication, first_clock + 33333u);
      ASSERT_TRUE(request.authorize_gpu_undecided_reuse);
      ASSERT_TRUE(estimator.try_adopt_live_text_mask());
      EXPECT_TRUE(estimator.publication_is_current(observation.publication));
      EXPECT_FALSE(estimator.live_text_mask_ready_to_adopt());
      EXPECT_FALSE(estimator.try_adopt_live_text_mask());
    }
  }
}
