/**
 * @file tests/unit/test_video_tensorrt_gpu.cpp
 * @brief The depth estimator on a real TensorRT engine: same-frame poll, text publication and the conditional wrapper.
 */
#include "test_video_support.h"
#include <bit>
#include <fstream>
#include <src/host_sbs/eye_field.h>
#include <src/platform/windows/scheduling_win32.h>
#include <src/tensorrt_engine_pool.h>

namespace {
  void expect_empty_depth_observation(const models::depth_observation_views_t &observation) {
    EXPECT_FALSE(observation.completed_frame_valid);
    EXPECT_EQ(observation.completed_frame_id, 0u);
    EXPECT_FALSE(observation.raw_model_depth);
    EXPECT_FALSE(observation.raw_model_depth_snapshot);
    EXPECT_FALSE(observation.model_input_snapshot);
    EXPECT_FALSE(observation.depth_health_state);
    EXPECT_FALSE(observation.final_parallax());
    EXPECT_FALSE(observation.v2_state);
    EXPECT_FALSE(observation.text_identity);
    EXPECT_FALSE(observation.text_band);
    EXPECT_FALSE(observation.text_matte);
    EXPECT_FALSE(observation.subtitle_draw_publication);
    EXPECT_FALSE(observation.raw_model_provenance);
    EXPECT_FALSE(observation.composite_depth_runtime_provenance);
    EXPECT_FALSE(observation.parallax_v2_shader_provenance);
    EXPECT_FALSE(observation.gpu_trace_provenance);
    EXPECT_EQ(observation.raw_width, 0);
    EXPECT_EQ(observation.raw_height, 0);
    EXPECT_EQ(observation.field_width, 0);
    EXPECT_EQ(observation.field_height, 0);
    EXPECT_EQ(observation.field_content, models::depth_tensor_content_rect_t {});
    EXPECT_EQ(observation.input_region, models::depth_input_region_t {});
    EXPECT_EQ(observation.publication, models::host_sbs_gpu_completion_receipt::expected_t {});
  }
}  // namespace

TEST(TensorRtDepthProfileGpuTest, LiveCheckoutUpgradesAContextHeldAcrossStartup) {
  const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
  if (!enabled || std::string_view {enabled} != "1") {
    GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
  }
  namespace pool = models::tensorrt_engine_pool;
  d3d11_device_release_fixture::device_release_t device_release;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
    nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
    nullptr, 0u, D3D11_SDK_VERSION, &device, nullptr, &context
  )));
  device_release.watch(context.Get());
  const auto assets = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  const auto model = video::host_sbs_v2_depth_model();
  std::string key;
  {
    models::video_depth_estimator direct {device, context, assets, config::video_t::sbs_t {}, model};
    ASSERT_TRUE(direct.is_valid());
    auto &api = cuda_driver_api::get();
    CUdevice adapter = -1;
    ASSERT_TRUE(pool::cuda_device_for_d3d(api, device.Get(), adapter));
    pool::resolved_depth_runtime_t runtime;
    pool::engine_artifact artifact;
    ASSERT_TRUE(pool::resolve_depth_runtime(assets, model, runtime));
    ASSERT_TRUE(pool::ensure_tensorrt_engine_for_device(assets, runtime.model, api, adapter, artifact));
    key = std::to_string(adapter) + ":" + artifact.name;
    {
      std::lock_guard lock(pool::g_trt_mutex);
      auto &slot = pool::g_engines.at(key);
      ASSERT_TRUE(slot.context_pool.empty());
      ASSERT_EQ(slot.context_accounting.warmed(), 1u);
      // Earlier tests may have upgraded this same process-resident context.
      // Restore just the preparation state of a default-profile checkout.
      slot.live_profiles_warmed.clear();
    }
    ASSERT_TRUE(models::prepare_tensorrt_model(assets, model, {}));
  }
  nvinfer1::IExecutionContext *returned;
  {
    std::lock_guard lock(pool::g_trt_mutex);
    const auto &slot = pool::g_engines.at(key);
    ASSERT_EQ(slot.context_pool.size(), 1u);
    returned = slot.context_pool.back();
    ASSERT_FALSE(slot.live_profiles_warmed.contains(returned));
  }
  {
    models::video_depth_estimator live {device, context, assets, config::video_t::sbs_t {}, model, [] {}};
    ASSERT_TRUE(live.is_valid());
    std::lock_guard lock(pool::g_trt_mutex);
    const auto &slot = pool::g_engines.at(key);
    EXPECT_TRUE(slot.context_pool.empty());
    EXPECT_TRUE(slot.live_profiles_warmed.contains(returned));
    EXPECT_EQ(slot.context_accounting.warmed(), 1u);
    EXPECT_EQ(slot.context_accounting.allocated(), 1u);
  }
}

TEST(TensorRtSameFramePollGpuTest, HotProductionObservationPollsWithinBudgetAndConsumesExactFrameOnce) {
  const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
  if (!enabled || std::string_view {enabled} != "1") {
    GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
  }

  using Microsoft::WRL::ComPtr;
  // Declared first, so the device is really released after the test's other D3D11 objects.
  d3d11_device_release_fixture::device_release_t device_release;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL actual {};
  constexpr D3D_FEATURE_LEVEL requested[] = {
    D3D_FEATURE_LEVEL_11_1,
    D3D_FEATURE_LEVEL_11_0,
  };
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
    nullptr,
    D3D_DRIVER_TYPE_HARDWARE,
    nullptr,
    D3D11_CREATE_DEVICE_BGRA_SUPPORT,
    requested,
    static_cast<UINT>(std::size(requested)),
    D3D11_SDK_VERSION,
    &device,
    &actual,
    &context
  )));
  device_release.watch(context.Get());

  constexpr UINT width = 1280u;
  constexpr UINT height = 720u;
  const std::vector<std::uint32_t> pixels(
    static_cast<std::size_t>(width) * height,
    0xff304050u
  );
  D3D11_TEXTURE2D_DESC desc {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1u;
  desc.ArraySize = 1u;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1u;
  desc.Usage = D3D11_USAGE_IMMUTABLE;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D3D11_SUBRESOURCE_DATA initial {
    pixels.data(), width * sizeof(std::uint32_t), 0u
  };
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, &initial, &texture)));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(
    texture.Get(), nullptr, &source
  )));

  models::video_depth_estimator estimator {
    device,
    context,
    std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets",
    config::video_t::sbs_t {},
    video::host_sbs_v2_depth_model(),
  };
  ASSERT_TRUE(estimator.is_valid());
  const auto initially_idle = estimator.finish_pending_depth_for_evaluation();
  expect_empty_depth_observation(initially_idle.observation);
  EXPECT_FALSE(initially_idle.submission.inference_enqueued);
  EXPECT_FALSE(initially_idle.submission.gpu_undecided_transaction_enqueued);
  EXPECT_FALSE(initially_idle.submission.text_mask_inference_enqueued);
  EXPECT_FALSE(initially_idle.completion.input_domain_reset);

  // The first exact signature performs its private non-authoritative warm/capture bootstrap and
  // then launches the force-infer wrapper. Every result observed by this fixture therefore comes
  // from the wrapper. Additional launches bring an otherwise idle adapter out of its low-power
  // state before measuring the same eight-millisecond cap used by production.
  constexpr std::uint64_t warm_frame_base = 0xabc000u;
  constexpr std::uint64_t warm_observations = 8u;
  bool observed_text_mask_child_armed = false;
  for (std::uint64_t i = 1u; i <= warm_observations; ++i) {
    const auto warm_frame_id = warm_frame_base + i;
    const auto warm = estimator.estimate_depth(
      source.Get(),
      models::input_color_space::srgb,
      warm_frame_id
    );
    ASSERT_TRUE(warm.submission.inference_enqueued);
    expect_empty_depth_observation(warm.observation);
    observed_text_mask_child_armed =
      observed_text_mask_child_armed || warm.submission.text_mask_inference_enqueued;
    const auto warmed = estimator.finish_pending_depth_for_evaluation();
    ASSERT_TRUE(warmed.observation.completed_frame_valid);
    ASSERT_EQ(warmed.observation.completed_frame_id, warm_frame_id);
    EXPECT_TRUE(warmed.observation.depth_health_state);
    (void) estimator.poll_publication_receipts();
  }

  constexpr std::uint64_t observed_frame_base = 0xabd000u;
  constexpr std::uint64_t measured_observations = 12u;
  std::uint64_t immediate_hits = 0u;
  std::uint64_t bounded_hits = 0u;
  std::uint64_t timeouts = 0u;
  std::uint64_t total_bounded_queries = 0u;
  for (std::uint64_t i = 1u; i <= measured_observations; ++i) {
    // The joined completion event is recorded after every interop-unmap tail. This tight fixture
    // still waits for the estimator's conservative admission confirmation before submitting the
    // next unit, matching the production caller contract.
    const auto reuse_deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds {50};
    bool reusable = false;
    do {
      reusable = estimator.can_accept_frame();
      if (!reusable) {
        std::this_thread::yield();
      }
    } while (!reusable && std::chrono::steady_clock::now() < reuse_deadline);
    ASSERT_TRUE(reusable);

    const auto observed_frame_id = observed_frame_base + i;
    const auto submitted = estimator.estimate_depth(
      source.Get(),
      models::input_color_space::srgb,
      observed_frame_id,
      false,
      {},
      models::depth_optional_work_mode_e::ordinary,
      models::gpu_adaptive_reuse_request {
        .observation_timestamp_us = observed_frame_id,
      }
    );
    ASSERT_TRUE(submitted.submission.inference_enqueued);
    expect_empty_depth_observation(submitted.observation);
    observed_text_mask_child_armed =
      observed_text_mask_child_armed || submitted.submission.text_mask_inference_enqueued;

    // An expired budget still performs exactly one nonblocking joined query. If it is busy, the
    // second call exercises the production eight-millisecond cap. A timeout is valid under external
    // GPU load and must preserve the exact pending owner for the synchronous test fallback.
    auto completed = estimator.try_finish_pending_depth_until(
      models::input_color_space::srgb,
      std::chrono::steady_clock::now(),
      1u
    );
    ASSERT_EQ(completed.query_count, 1u);
    const bool immediate_ready = completed.ready;
    if (!immediate_ready) {
      ASSERT_TRUE(completed.timed_out);
      expect_empty_depth_observation(completed.result.observation);
      completed = estimator.try_finish_pending_depth_until(
        models::input_color_space::srgb,
        std::chrono::steady_clock::now() + std::chrono::milliseconds {8},
        4096u
      );
      total_bounded_queries += completed.query_count;
    }

    if (completed.ready) {
      immediate_hits += immediate_ready ? 1u : 0u;
      bounded_hits += immediate_ready ? 0u : 1u;
      ASSERT_FALSE(completed.timed_out);
      ASSERT_TRUE(completed.result.observation.completed_frame_valid);
      ASSERT_EQ(completed.result.observation.completed_frame_id, observed_frame_id);
    } else {
      ++timeouts;
      ASSERT_TRUE(completed.timed_out);
      expect_empty_depth_observation(completed.result.observation);
      const auto fallback = estimator.finish_pending_depth_for_evaluation();
      ASSERT_TRUE(fallback.observation.completed_frame_valid);
      ASSERT_EQ(fallback.observation.completed_frame_id, observed_frame_id);
    }

    const auto consumed_once = estimator.try_finish_pending_depth_nonblocking(
      models::input_color_space::srgb,
      false
    );
    EXPECT_TRUE(consumed_once.ready);
    expect_empty_depth_observation(consumed_once.result.observation);
    EXPECT_EQ(consumed_once.result.status.cuda_graph_active, submitted.status.cuda_graph_active);
    EXPECT_FALSE(consumed_once.result.submission.inference_enqueued);
    EXPECT_FALSE(consumed_once.result.submission.gpu_undecided_transaction_enqueued);
    EXPECT_FALSE(consumed_once.result.submission.text_mask_inference_enqueued);
    EXPECT_FALSE(consumed_once.result.completion.input_domain_reset);
    EXPECT_EQ(consumed_once.query_count, 0u);
    (void) estimator.poll_publication_receipts();
  }

  BOOST_LOG(info) << "TensorRT same-frame poll hardware: immediate hits " << immediate_hits
                  << ", bounded hits " << bounded_hits << ", timeouts " << timeouts
                  << ", bounded queries " << total_bounded_queries << '.';
  EXPECT_GT(immediate_hits + bounded_hits, 0u)
    << "No hot observation completed inside the production eight-millisecond poll cap.";

  // Exercise the integrated D3D proposal -> CUDA conditional child -> final D3D receipt path
  // for a root that asks for an observation without the mask network: a frame whose text is
  // given to the host, as a text game's helper gives it, and for which nothing is given. The
  // mask network does not run for it; the estimator makes an empty given mask instead.
  // The retained source still selects the same authenticated model profile and the earlier
  // ordinary observations have already warmed the real text mask child in this same estimator.
  constexpr UINT conditional_width = 1920u, conditional_height = 1080u;
  const auto coarse_shape = models::fit_host_sbs_v2_depth_tensor_shape(
    conditional_width, conditional_height
  );
  ASSERT_EQ(coarse_shape, models::fit_host_sbs_v2_depth_tensor_shape(width, height));
  // Keep this padded window on the warm capture profile to exercise conditional child retention.
  constexpr UINT video_left = 160u, video_top = 60u, video_right = 1200u, video_bottom = 660u;
  const auto conditional_plan = models::plan_host_sbs_v2_adaptive_video_region(
    {video_left, video_top, video_right, video_bottom}, conditional_width, conditional_height
  );
  ASSERT_TRUE(conditional_plan);
  ASSERT_EQ(conditional_plan->tensor_shape, coarse_shape);
  ASSERT_GT(conditional_plan->tensor_content.left, 0u);
  const auto high_content = models::host_sbs_convex2x_content_rect(
    conditional_plan->tensor_content, coarse_shape
  );
  const auto high_shape = models::host_sbs_convex2x_field_shape(coarse_shape);
  ASSERT_TRUE(high_content);
  ASSERT_TRUE(high_shape);
  // A given mask is made only for a field the contract lists.
  ASSERT_TRUE(models::subtitle_analysis_field_valid(
    conditional_plan->source_rect.width(), conditional_plan->source_rect.height(), *high_shape, *high_content
  ));
  const models::depth_input_region_t conditional_region {
    .source_width = conditional_width, .source_height = conditional_height,
    .left = video_left, .top = video_top, .right = video_right, .bottom = video_bottom,
    .tensor_content = conditional_plan->tensor_content,
    .analysis_generation = 1u,
    .authority = models::depth_analysis_authority_e::foreground_client,
  };
  ASSERT_TRUE(conditional_region.valid());
  // Text is given for this context, and nothing is given for any of its frames.
  const models::given_text_mask_t nothing_given {};
  ASSERT_EQ(nothing_given.coverage, nullptr);
  const std::vector<std::uint32_t> conditional_pixels(
    static_cast<std::size_t>(conditional_width) * conditional_height, 0xff304050u
  );
  auto conditional_desc = desc;
  conditional_desc.Width = conditional_width;
  conditional_desc.Height = conditional_height;
  const D3D11_SUBRESOURCE_DATA conditional_initial {
    conditional_pixels.data(), conditional_width * sizeof(std::uint32_t), 0u
  };
  ComPtr<ID3D11Texture2D> conditional_texture;
  ComPtr<ID3D11ShaderResourceView> conditional_source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(
    &conditional_desc, &conditional_initial, &conditional_texture
  )));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(
    conditional_texture.Get(), nullptr, &conditional_source
  )));
  // Test-only waiting makes the receipt assertions deterministic; production polls never wait.
  const auto wait_until_reusable = [&]() {
    const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds {50};
    bool reusable = false;
    do {
      reusable = estimator.can_accept_frame();
      if (!reusable) std::this_thread::yield();
    } while (!reusable && std::chrono::steady_clock::now() < deadline);
    return reusable;
  };
  const auto wait_for_publication = [&](const models::depth_observation_views_t &publication)
    -> std::optional<models::host_sbs_gpu_completion_receipt::receipt_t> {
    context->Flush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {1};
    do {
      const auto batch = estimator.poll_publication_receipts();
      EXPECT_FALSE(batch.failed);
      if (batch.current_publication &&
          models::host_sbs_gpu_completion_receipt::matches_publication(
            *batch.current_publication, publication.publication
          )) {
        return batch.current_publication;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    } while (std::chrono::steady_clock::now() < deadline);
    return std::nullopt;
  };
  if (const auto *expected_text_mask_graph = std::getenv("SUNSHINE_EXPECT_TEXT_MASK_GRAPH_LEGAL");
      expected_text_mask_graph && std::string_view {expected_text_mask_graph} == "1") {
    ASSERT_TRUE(observed_text_mask_child_armed)
      << "The real-text mask superset-retention case requires an armed production text mask child";
  }
  ASSERT_TRUE(wait_until_reusable());
  const std::uint64_t conditional_frame_id = observed_frame_base + 0x100u;
  const std::uint64_t conditional_token = 0x13579bdf2468ace0ull;
  const auto baseline_frame_id = conditional_frame_id - 4u;
  const auto baseline = estimator.estimate_depth(
    conditional_source.Get(), models::input_color_space::srgb, baseline_frame_id,
    false, conditional_region,
    models::depth_optional_work_mode_e::ordinary,
    {.observation_timestamp_us = baseline_frame_id},
    0u, &nothing_given
  );
  ASSERT_TRUE(baseline.submission.inference_enqueued);
  ASSERT_FALSE(baseline.submission.text_mask_inference_enqueued);
  EXPECT_TRUE(baseline.submission.given_text_mask_taken);
  const auto baseline_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(baseline_completed.observation.completed_frame_valid);
  ASSERT_TRUE(baseline_completed.observation.parallax_v2_producer_active);
  // A frame for which nothing is given still completes valid depth. The mask network does not
  // run for it; its mask is an empty given one: the identity says this frame has a mask, the
  // plane's record names this frame and says that nothing is protected, the condition the draw
  // reads holds nothing at a plane, and the scene's field is Base.
  const auto read_words = [&](ID3D11ShaderResourceView *view, std::vector<std::uint32_t> &words) {
    if (!view) return false;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    D3D11_RESOURCE_DIMENSION dimension {};
    resource->GetType(&dimension);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
      ComPtr<ID3D11Buffer> buffer, staging;
      if (FAILED(resource.As(&buffer))) return false;
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      if (desc.ByteWidth == 0u || desc.ByteWidth % sizeof(std::uint32_t) != 0u ||
          desc.ByteWidth > 128u * 1024u * 1024u) return false;
      desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0u; desc.StructureByteStride = 0u;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) return false;
      context->CopyResource(staging.Get(), buffer.Get());
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
      words.resize(desc.ByteWidth / sizeof(std::uint32_t));
      std::memcpy(words.data(), mapped.pData, desc.ByteWidth);
      context->Unmap(staging.Get(), 0u);
      return true;
    }
    if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return false;
    ComPtr<ID3D11Texture2D> texture, staging;
    if (FAILED(resource.As(&texture))) return false;
    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    if ((desc.Format != DXGI_FORMAT_R32_UINT && desc.Format != DXGI_FORMAT_R32_FLOAT) ||
        desc.MipLevels != 1u || desc.ArraySize != 1u || desc.Width == 0u || desc.Height == 0u ||
        std::uint64_t(desc.Width) * desc.Height > 32u * 1024u * 1024u) return false;
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0u;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    context->CopyResource(staging.Get(), texture.Get());
    if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
    words.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
    for (UINT y = 0u; y < desc.Height; ++y) {
      std::memcpy(words.data() + static_cast<std::size_t>(y) * desc.Width,
        static_cast<const std::uint8_t *>(mapped.pData) + y * mapped.RowPitch,
        static_cast<std::size_t>(desc.Width) * sizeof(std::uint32_t));
    }
    context->Unmap(staging.Get(), 0u);
    return true;
  };
  namespace v2 = models::depth_coordinate_v2;
  std::vector<std::uint32_t> identity_words;
  ASSERT_TRUE(read_words(baseline_completed.observation.text_identity.Get(), identity_words));
  ASSERT_EQ(identity_words.size(), v2::text_identity_word_count);
  EXPECT_EQ(identity_words[2u], 1u) << "an empty given mask is a mask";
  // The matte-valid word is the same "mask current" fact as word 2.
  EXPECT_EQ(identity_words[v2::text_identity_matte_valid_word], 1u);
  // Before any given mask of this width, the empty one lies over the top 16 rows.
  EXPECT_EQ(identity_words[10u], 0u);
  EXPECT_EQ(identity_words[11u], 16u);
  ASSERT_NE(baseline_completed.observation.v2_base_final_parallax.Get(), nullptr);
  EXPECT_EQ(baseline_completed.observation.final_parallax(), baseline_completed.observation.v2_base_final_parallax.Get());
  // An idle encode/presentation iteration drains the shared readback without submitting another
  // frame. The next functional caller still receives the exact completed proof from the cache.
  context->Flush();
  const auto idle_deadline = std::chrono::steady_clock::now() + std::chrono::seconds {1};
  models::depth_telemetry_poll_result idle_health;
  do {
    estimator.poll_gpu_completion();
    idle_health = estimator.latest_depth_telemetry();
    ASSERT_FALSE(idle_health.failed);
    if (idle_health.sample && idle_health.sample->sampled_frame_id == baseline_frame_id) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds {1});
  } while (std::chrono::steady_clock::now() < idle_deadline);
  ASSERT_TRUE(idle_health.sample);
  ASSERT_EQ(idle_health.sample->sampled_frame_id, baseline_frame_id);
  EXPECT_NE(idle_health.sample->sampled_at.time_since_epoch().count(), 0);
  const auto idle_receipts = estimator.poll_publication_receipts();
  EXPECT_EQ(idle_receipts.count, 0u);
  ASSERT_TRUE(idle_receipts.current_publication);
  EXPECT_EQ(idle_receipts.current_publication->expected, baseline_completed.observation.publication);
  const auto repeated_health = estimator.latest_depth_telemetry();
  ASSERT_TRUE(repeated_health.sample);
  EXPECT_EQ(repeated_health.sample->sampled_frame_id, idle_health.sample->sampled_frame_id);
  EXPECT_EQ(repeated_health.sample->sampled_at, idle_health.sample->sampled_at);
  const auto baseline_receipt = wait_for_publication(baseline_completed.observation);
  ASSERT_TRUE(baseline_receipt);
  ASSERT_TRUE(baseline_receipt->depth_cache_authorized());
  ASSERT_EQ(baseline_receipt->depth_owner_frame_id, baseline_frame_id);
  // A new depth setting lays the kept depth out again. The model's raw tensor and its
  // comparison owner stay. Change both numbers, then return to the original setting.
  const auto &original = baseline_completed.observation;
  std::vector<std::uint32_t> raw, original_field, original_state;
  ASSERT_TRUE(read_words(original.raw_model_depth.Get(), raw));
  ASSERT_TRUE(read_words(original.final_parallax(), original_field));
  ASSERT_TRUE(read_words(original.v2_state.Get(), original_state));
  ASSERT_EQ(original_state.size(), models::depth_coordinate_v2::state_word_count);
  auto prior_field = original_field;
  auto edit_id = baseline_frame_id;
  for (const auto setting : {
         stereo_depth::setting_t {3.0f, 0.0f},
         stereo_depth::setting_t {3.0f, 1.5f},
         original.depth_setting,
       }) {
    ASSERT_TRUE(wait_until_reusable());
    estimator.set_depth(setting);
    ++edit_id;
    const auto edit = estimator.estimate_depth(
      conditional_source.Get(), models::input_color_space::srgb, edit_id,
      false, conditional_region, models::depth_optional_work_mode_e::ordinary,
      {.authorize_gpu_undecided_reuse = true, .baseline_frame_id = baseline_frame_id,
       .gpu_reuse_decision_token = conditional_token - (conditional_frame_id - edit_id),
       .observation_timestamp_us = edit_id},
      0u, &nothing_given
    );
    ASSERT_TRUE(edit.submission.gpu_undecided_transaction_enqueued);
    const auto result = estimator.finish_pending_depth_for_evaluation();
    const auto &obs = result.observation;
    ASSERT_TRUE(obs.completed_frame_valid);
    const auto receipt = wait_for_publication(obs);
    ASSERT_TRUE(receipt && receipt->depth_cache_authorized());
    EXPECT_EQ(receipt->depth, models::host_sbs_gpu_completion_receipt::depth_disposition_e::reuse);
    EXPECT_EQ(receipt->depth_owner_frame_id, baseline_frame_id);
    EXPECT_EQ(receipt->subtitle_frame_id, edit_id);
    EXPECT_EQ(obs.depth_setting, setting);
    std::vector<std::uint32_t> depth, field, state;
    ASSERT_TRUE(read_words(obs.raw_model_depth.Get(), depth));
    ASSERT_TRUE(read_words(obs.final_parallax(), field));
    ASSERT_TRUE(read_words(obs.v2_state.Get(), state));
    EXPECT_TRUE(depth == raw);
    EXPECT_TRUE(field != prior_field);
    // The scene's range, its clock and the count of pictures are those of the kept depth.
    auto expected_state = original_state;
    expected_state[models::depth_coordinate_v2::state_in_front] = std::bit_cast<std::uint32_t>(setting.front);
    expected_state[models::depth_coordinate_v2::state_behind] = std::bit_cast<std::uint32_t>(setting.behind);
    EXPECT_EQ(state, expected_state);
    prior_field = std::move(field);
  }
  EXPECT_TRUE(prior_field == original_field);
  ASSERT_TRUE(wait_until_reusable());
  const auto conditional = estimator.estimate_depth(
    conditional_source.Get(),
    models::input_color_space::srgb,
    conditional_frame_id,
    false,
    conditional_region,
    // The ordinary route of a frame whose text is given retains actual device-owned
    // infer/reuse decisions: text does not decide about depth.
    models::depth_optional_work_mode_e::ordinary,
    models::gpu_adaptive_reuse_request {
      .authorize_gpu_undecided_reuse = true,
      .baseline_frame_id = baseline_frame_id,
      .gpu_reuse_decision_token = conditional_token,
      .observation_timestamp_us = conditional_frame_id,
    },
    0u, &nothing_given
  );
  ASSERT_TRUE(conditional.submission.gpu_undecided_transaction_enqueued);
  EXPECT_FALSE(conditional.submission.inference_enqueued);
  EXPECT_FALSE(conditional.submission.text_mask_inference_enqueued);

  const auto conditional_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(conditional_completed.observation.completed_frame_valid);
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(conditional_completed.observation));
  EXPECT_EQ(conditional_completed.observation.final_parallax(), conditional_completed.observation.v2_base_final_parallax.Get());
  EXPECT_FALSE(estimator.publication_is_current(baseline_completed.observation.publication));
  const auto conditional_receipt = wait_for_publication(conditional_completed.observation);
  ASSERT_TRUE(conditional_receipt);
  ASSERT_TRUE(conditional_receipt->depth_cache_authorized());
  EXPECT_EQ(conditional_receipt->depth,
            models::host_sbs_gpu_completion_receipt::depth_disposition_e::reuse);
  EXPECT_EQ(conditional_receipt->depth_owner_frame_id, baseline_frame_id);
  // The depth is kept from A; the text is B's own observation. B's text is given, so the mask
  // network does not run for it and its request asks for an observation without it. Nothing
  // was given, so nothing is protected.
  EXPECT_TRUE(conditional_receipt->subtitle_is_current());
  EXPECT_EQ(conditional_receipt->subtitle_frame_id, conditional_frame_id);
  EXPECT_EQ(conditional_receipt->expected.expected_work,
            cuda_conditional_graph::work_flags_value(
              cuda_conditional_graph::work_flag_e::subtitle_observation));
  EXPECT_EQ(conditional_receipt->subtitle,
            models::host_sbs_gpu_completion_receipt::subtitle_disposition_e::abstention);
  EXPECT_FALSE(conditional_receipt->text_protected);

  // Completed color B retained infer owner A. The next ordinary request names A and can reuse
  // again; it does not relabel B as an inferred owner or manufacture an opaque follow-up class.
  ASSERT_TRUE(wait_until_reusable());
  const auto followup_frame_id = conditional_frame_id + 1u;
  const auto followup = estimator.estimate_depth(
    conditional_source.Get(),
    models::input_color_space::srgb,
    followup_frame_id,
    false,
    conditional_region,
    models::depth_optional_work_mode_e::ordinary,
    models::gpu_adaptive_reuse_request {
      .authorize_gpu_undecided_reuse = true,
      .baseline_frame_id = conditional_receipt->depth_owner_frame_id,
      .gpu_reuse_decision_token = conditional_token + 1u,
      .observation_timestamp_us = followup_frame_id,
    },
    0u, &nothing_given
  );
  EXPECT_FALSE(followup.observation.completed_frame_valid);
  EXPECT_FALSE(followup.submission.inference_enqueued);
  EXPECT_TRUE(followup.submission.gpu_undecided_transaction_enqueued);
  EXPECT_FALSE(followup.submission.text_mask_inference_enqueued);

  const auto followup_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(followup_completed.observation.completed_frame_valid);
  EXPECT_FALSE(estimator.publication_is_current(conditional_completed.observation.publication));

  // CUDA/finalizer completion alone supplies no host admission proof. Do not poll this receipt:
  // the old, otherwise correct owner A must fall back to force inference until a current receipt
  // has actually been consumed. Its later arrival cannot authenticate the newer publication.
  ASSERT_TRUE(wait_until_reusable());
  const auto forced_frame_id = followup_frame_id + 1u;
  const auto forced = estimator.estimate_depth(
    conditional_source.Get(),
    models::input_color_space::srgb,
    forced_frame_id,
    false,
    conditional_region,
    models::depth_optional_work_mode_e::ordinary,
    models::gpu_adaptive_reuse_request {
      .authorize_gpu_undecided_reuse = true,
      .baseline_frame_id = baseline_frame_id,
      .gpu_reuse_decision_token = conditional_token + 3u,
      .observation_timestamp_us = forced_frame_id,
    },
    0u, &nothing_given
  );
  EXPECT_FALSE(forced.observation.completed_frame_valid);
  EXPECT_TRUE(forced.submission.inference_enqueued);
  EXPECT_FALSE(forced.submission.gpu_undecided_transaction_enqueued);
  const auto forced_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(forced_completed.observation.completed_frame_valid);
  EXPECT_EQ(forced_completed.observation.completed_frame_id, forced_frame_id);
  EXPECT_FALSE(forced_completed.observation.gpu_undecided_completion);
  EXPECT_GT(forced_completed.observation.publication.publication_sequence, followup_completed.observation.publication.publication_sequence);
  EXPECT_FALSE(estimator.publication_is_current(followup_completed.observation.publication));
  const auto forced_receipt = wait_for_publication(forced_completed.observation);
  ASSERT_TRUE(forced_receipt);
  ASSERT_TRUE(forced_receipt->depth_cache_authorized());
  EXPECT_EQ(forced_receipt->depth_owner_frame_id, forced_frame_id);
  EXPECT_EQ(forced_receipt->subtitle_frame_id, forced_frame_id);

  // Deterministically drive the detector's infer branch with a full-field strong change. This is
  // the production integration proof that the in-place-sanitized TensorRT child executes inside
  // an undecided wrapper transaction, rather than testing only the identical-input reuse branch.
  const std::vector<std::uint32_t> changed_pixels(
    static_cast<std::size_t>(conditional_width) * conditional_height,
    0xffffffffu
  );
  const D3D11_SUBRESOURCE_DATA changed_initial {
    changed_pixels.data(), conditional_width * sizeof(std::uint32_t), 0u
  };
  ComPtr<ID3D11Texture2D> changed_texture;
  ComPtr<ID3D11ShaderResourceView> changed_source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(
    &conditional_desc, &changed_initial, &changed_texture
  )));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(
    changed_texture.Get(), nullptr, &changed_source
  )));
  ASSERT_TRUE(wait_until_reusable());
  const auto changed_frame_id = forced_frame_id + 1u;
  // A simultaneous edit cannot hide a real scene change from the detector.
  estimator.set_depth({3.0f, 1.0f});
  const auto changed = estimator.estimate_depth(
    changed_source.Get(),
    models::input_color_space::srgb,
    changed_frame_id,
    false,
    conditional_region,
    models::depth_optional_work_mode_e::ordinary,
    models::gpu_adaptive_reuse_request {
      .authorize_gpu_undecided_reuse = true,
      .baseline_frame_id = forced_frame_id,
      .gpu_reuse_decision_token = conditional_token + 4u,
      .observation_timestamp_us = changed_frame_id,
    },
    0u, &nothing_given
  );
  ASSERT_TRUE(changed.submission.gpu_undecided_transaction_enqueued);
  EXPECT_FALSE(changed.submission.inference_enqueued);
  const auto changed_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(changed_completed.observation.completed_frame_valid);
  EXPECT_EQ(changed_completed.observation.completed_frame_id, changed_frame_id);
  EXPECT_TRUE(changed_completed.observation.gpu_undecided_completion);
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(changed_completed.observation));
  EXPECT_EQ(changed_completed.observation.final_parallax(), changed_completed.observation.v2_base_final_parallax.Get());
  const auto changed_receipt = wait_for_publication(changed_completed.observation);
  ASSERT_TRUE(changed_receipt);
  EXPECT_EQ(changed_receipt->depth,
            models::host_sbs_gpu_completion_receipt::depth_disposition_e::infer);

  // Native move/resize suppresses subtitle observation. Removing the refresh clock must not
  // let a manually constructed request reuse that Base-only publication as an ordinary tuple.
  ASSERT_TRUE(wait_until_reusable());
  const auto suppressed_frame_id = changed_frame_id + 1u;
  const auto suppressed = estimator.estimate_depth(
    source.Get(), models::input_color_space::srgb, suppressed_frame_id, false, {},
    models::depth_optional_work_mode_e::suppress_subtitle,
    models::gpu_adaptive_reuse_request {.observation_timestamp_us = suppressed_frame_id}
  );
  ASSERT_TRUE(suppressed.submission.inference_enqueued);
  const auto suppressed_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(suppressed_completed.observation.completed_frame_valid);
  const auto suppressed_receipt = wait_for_publication(suppressed_completed.observation);
  ASSERT_TRUE(suppressed_receipt);
  ASSERT_TRUE(suppressed_receipt->depth_cache_authorized());
  ASSERT_NE(suppressed_receipt->expected.flags &
              models::host_sbs_gpu_trace::record_flag_e::subtitle_suppressed, 0u);

  ASSERT_TRUE(wait_until_reusable());
  const auto ordinary_frame_id = suppressed_frame_id + 1u;
  const auto ordinary = estimator.estimate_depth(
    source.Get(), models::input_color_space::srgb, ordinary_frame_id, false, {},
    models::depth_optional_work_mode_e::ordinary,
    models::gpu_adaptive_reuse_request {
      .authorize_gpu_undecided_reuse = true,
      .baseline_frame_id = suppressed_receipt->depth_owner_frame_id,
      .gpu_reuse_decision_token = conditional_token + 5u,
      .observation_timestamp_us = ordinary_frame_id,
    }
  );
  EXPECT_TRUE(ordinary.submission.inference_enqueued);
  EXPECT_FALSE(ordinary.submission.gpu_undecided_transaction_enqueued);
  const auto ordinary_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(ordinary_completed.observation.completed_frame_valid);
  const auto ordinary_receipt = wait_for_publication(ordinary_completed.observation);
  ASSERT_TRUE(ordinary_receipt);
  EXPECT_EQ(ordinary_receipt->depth_owner_frame_id, ordinary_frame_id);
  EXPECT_TRUE(ordinary_receipt->subtitle_is_current());

  // A changed subtitle epoch must force inference even when the frame's text is given (the mask
  // network does not run) and an exact same-domain request could otherwise select the detector's
  // identical-input reuse.
  ASSERT_TRUE(wait_until_reusable());
  const auto scope_baseline_frame = ordinary_frame_id + 1u;
  const auto scope_baseline = estimator.estimate_depth(
    conditional_source.Get(), models::input_color_space::srgb, scope_baseline_frame,
    false, conditional_region, models::depth_optional_work_mode_e::ordinary,
    {.observation_timestamp_us = scope_baseline_frame}, 0u, &nothing_given
  );
  ASSERT_TRUE(scope_baseline.submission.inference_enqueued);
  const auto scope_baseline_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(scope_baseline_completed.observation.completed_frame_valid);
  const auto scope_baseline_receipt = wait_for_publication(scope_baseline_completed.observation);
  ASSERT_TRUE(scope_baseline_receipt);
  ASSERT_TRUE(wait_until_reusable());
  const auto scope_frame = scope_baseline_frame + 1u;
  const auto scope_request = models::make_gpu_adaptive_request(scope_frame, true, &*scope_baseline_receipt, scope_baseline_completed.observation.publication, scope_frame);
  ASSERT_TRUE(scope_request.authorize_gpu_undecided_reuse);
  const auto scoped = estimator.estimate_depth(
    conditional_source.Get(), models::input_color_space::srgb, scope_frame,
    false, conditional_region, models::depth_optional_work_mode_e::ordinary,
    scope_request, 1u, &nothing_given
  );
  ASSERT_TRUE(scoped.submission.inference_enqueued);
  EXPECT_FALSE(scoped.submission.gpu_undecided_transaction_enqueued);
  const auto scoped_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(scoped_completed.observation.completed_frame_valid);
  EXPECT_FALSE(scoped_completed.completion.input_domain_reset);
  EXPECT_EQ(scoped_completed.observation.publication.domain_tag, scope_baseline_completed.observation.publication.domain_tag);
  const auto scoped_receipt = wait_for_publication(scoped_completed.observation);
  ASSERT_TRUE(scoped_receipt);
  EXPECT_EQ(scoped_receipt->depth_owner_frame_id, scope_frame);

  // The accepted epoch is stable: later same-epoch requests retain ordinary reuse eligibility.
  ASSERT_TRUE(wait_until_reusable());
  const auto scoped_followup_frame = scope_frame + 1u;
  const auto scoped_followup_request = models::make_gpu_adaptive_request(scoped_followup_frame, true, &*scoped_receipt, scoped_completed.observation.publication, scoped_followup_frame);
  ASSERT_TRUE(scoped_followup_request.authorize_gpu_undecided_reuse);
  const auto scoped_followup = estimator.estimate_depth(
    conditional_source.Get(), models::input_color_space::srgb, scoped_followup_frame,
    false, conditional_region, models::depth_optional_work_mode_e::ordinary,
    scoped_followup_request, 1u, &nothing_given
  );
  ASSERT_TRUE(scoped_followup.submission.gpu_undecided_transaction_enqueued);
  EXPECT_FALSE(scoped_followup.submission.inference_enqueued);
  const auto scoped_followup_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(scoped_followup_completed.observation.completed_frame_valid);
  const auto scoped_followup_receipt = wait_for_publication(scoped_followup_completed.observation);
  ASSERT_TRUE(scoped_followup_receipt);
  EXPECT_EQ(scoped_followup_receipt->depth,
    models::host_sbs_gpu_completion_receipt::depth_disposition_e::reuse);
  EXPECT_EQ(scoped_followup_receipt->depth_owner_frame_id, scope_frame);

  // A stable hard-disabled route may compare depth only. Seed with a different image from the
  // ordinary owner above so the minor change below can reuse only if the new tensor was copied.
  using optional_work = models::depth_optional_work_mode_e;
  namespace receipt = models::host_sbs_gpu_completion_receipt;
  auto dirty_pixels = changed_pixels;
  dirty_pixels[conditional_height / 2u * conditional_width] = 0xfffefeffu;
  const D3D11_SUBRESOURCE_DATA dirty_initial {
    dirty_pixels.data(), conditional_width * sizeof(std::uint32_t), 0u
  };
  ComPtr<ID3D11Texture2D> dirty_texture;
  ComPtr<ID3D11ShaderResourceView> dirty_source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&conditional_desc, &dirty_initial, &dirty_texture)));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(dirty_texture.Get(), nullptr, &dirty_source)));

  ASSERT_TRUE(wait_until_reusable());
  const auto depth_only_frame = scoped_followup_frame + 1u;
  const auto depth_only_seed = estimator.estimate_depth(
    changed_source.Get(), models::input_color_space::srgb, depth_only_frame,
    false, conditional_region, optional_work::disable_subtitle,
    {.observation_timestamp_us = depth_only_frame, .depth_only_history = true}, 1u
  );
  ASSERT_TRUE(depth_only_seed.submission.inference_enqueued);
  const auto depth_only_completed = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(depth_only_completed.observation.completed_frame_valid);
  const auto depth_only_receipt = wait_for_publication(depth_only_completed.observation);
  ASSERT_TRUE(depth_only_receipt);
  ASSERT_TRUE(depth_only_receipt->depth_cache_authorized());
  EXPECT_TRUE(depth_only_receipt->expected.depth_only_history);
  EXPECT_EQ(depth_only_receipt->subtitle, receipt::subtitle_disposition_e::suppressed);
  std::vector<std::uint32_t> depth_only_base;
  ASSERT_TRUE(read_words(depth_only_completed.observation.final_parallax(), depth_only_base));

  ASSERT_TRUE(wait_until_reusable());
  const auto depth_only_reuse_frame = depth_only_frame + 1u;
  const auto depth_only_reuse_request = models::make_gpu_adaptive_request(
    depth_only_reuse_frame, true, &*depth_only_receipt,
    depth_only_completed.observation.publication, depth_only_reuse_frame, true
  );
  ASSERT_TRUE(depth_only_reuse_request.authorize_gpu_undecided_reuse);
  const auto depth_only_reuse = estimator.estimate_depth(
    dirty_source.Get(), models::input_color_space::srgb, depth_only_reuse_frame,
    false, conditional_region, optional_work::disable_subtitle, depth_only_reuse_request, 1u
  );
  ASSERT_TRUE(depth_only_reuse.submission.gpu_undecided_transaction_enqueued);
  const auto depth_only_reused = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(depth_only_reused.observation.completed_frame_valid);
  const auto depth_only_reused_receipt = wait_for_publication(depth_only_reused.observation);
  ASSERT_TRUE(depth_only_reused_receipt);
  EXPECT_EQ(depth_only_reused_receipt->depth, receipt::depth_disposition_e::reuse);
  EXPECT_EQ(depth_only_reused_receipt->depth_owner_frame_id, depth_only_frame);
  EXPECT_EQ(depth_only_reused_receipt->subtitle, receipt::subtitle_disposition_e::suppressed);
  std::vector<std::uint32_t> reused_base;
  ASSERT_TRUE(read_words(depth_only_reused.observation.final_parallax(), reused_base));
  EXPECT_EQ(reused_base, depth_only_base);

  ASSERT_TRUE(wait_until_reusable());
  const auto depth_only_change_frame = depth_only_reuse_frame + 1u;
  const auto depth_only_change_request = models::make_gpu_adaptive_request(
    depth_only_change_frame, true, &*depth_only_reused_receipt,
    depth_only_reused.observation.publication, depth_only_change_frame, true
  );
  ASSERT_TRUE(depth_only_change_request.authorize_gpu_undecided_reuse);
  const auto depth_only_change = estimator.estimate_depth(
    conditional_source.Get(), models::input_color_space::srgb, depth_only_change_frame,
    false, conditional_region, optional_work::disable_subtitle, depth_only_change_request, 1u
  );
  ASSERT_TRUE(depth_only_change.submission.gpu_undecided_transaction_enqueued);
  const auto depth_only_changed = estimator.finish_pending_depth_for_evaluation();
  const auto depth_only_changed_receipt = wait_for_publication(depth_only_changed.observation);
  ASSERT_TRUE(depth_only_changed_receipt);
  EXPECT_EQ(depth_only_changed_receipt->depth, receipt::depth_disposition_e::infer);
  EXPECT_EQ(depth_only_changed_receipt->depth_owner_frame_id, depth_only_change_frame);
  EXPECT_EQ(depth_only_changed_receipt->subtitle, receipt::subtitle_disposition_e::suppressed);

  ASSERT_TRUE(wait_until_reusable());
  const auto reentry_frame = depth_only_change_frame + 1u;
  const auto reentry_request = models::make_gpu_adaptive_request(
    reentry_frame, true, &*depth_only_changed_receipt, depth_only_changed.observation.publication,
    reentry_frame
  );
  EXPECT_FALSE(reentry_request.authorize_gpu_undecided_reuse);
  const auto reentry = estimator.estimate_depth(
    conditional_source.Get(), models::input_color_space::srgb, reentry_frame,
    false, conditional_region, optional_work::ordinary, reentry_request, 1u, &nothing_given
  );
  ASSERT_TRUE(reentry.submission.inference_enqueued);
  EXPECT_FALSE(reentry.submission.gpu_undecided_transaction_enqueued);
  const auto reentered = estimator.finish_pending_depth_for_evaluation();
  const auto reentered_receipt = wait_for_publication(reentered.observation);
  ASSERT_TRUE(reentered_receipt);
  EXPECT_EQ(reentered_receipt->depth_owner_frame_id, reentry_frame);
  EXPECT_TRUE(reentered_receipt->subtitle_is_current());

  EXPECT_FALSE(estimator.has_terminal_failure());
}

// Admitting observation N+1 while N's views are still held must not change any of N's seven
// published text views.
TEST(TensorRtTextPublicationGpuTest, PipelinedAdmissionPreservesCompletedSevenViewTuple) {
  const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
  if (!enabled || std::string_view {enabled} != "1") {
    GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
  }

  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;
  // Declared first, so the device is really released after the test's other D3D11 objects.
  d3d11_device_release_fixture::device_release_t device_release;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL actual {};
  constexpr D3D_FEATURE_LEVEL requested[] {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
    nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
    requested, static_cast<UINT>(std::size(requested)), D3D11_SDK_VERSION,
    &device, &actual, &context
  )));
  device_release.watch(context.Get());

  constexpr UINT source_width = 1280u;
  constexpr UINT source_height = 720u;
  constexpr std::uint64_t frame_n = 0x10001abc0ull;
  constexpr std::uint64_t clock_n = 0x200030000ull;
  const auto assets = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  struct source_t {
    UINT width, height;
    std::vector<std::uint32_t> pixels;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
  };
  const auto create_source = [&](UINT width, UINT height, bool follower, source_t &out) {
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<std::size_t>(width) * height);
    // Deterministic nonuniform RGB exercises real depth and the mask network without an external image asset.
    // The follower uses different scene and glyph colors, so its crop cannot match N's.
    for (UINT y = 0u; y < height; ++y) {
      for (UINT x = 0u; x < width; ++x) {
        const UINT r = 32u + x * 159u / (width - 1u);
        const UINT g = 24u + y * 143u / (height - 1u);
        const UINT b = 20u + ((x / 64u + y / 48u) % 2u) * 68u;
        const auto rgb = (r << 16u) | (g << 8u) | b;
        out.pixels[static_cast<std::size_t>(y) * width + x] =
          0xff000000u | (follower ? (rgb ^ 0x00ffffffu) : rgb);
      }
    }
    // Author readable light glyphs with dark outlines near the picture's bottom.
    // This is input fixture construction, not a CPU mask oracle.
    constexpr std::array<std::array<std::uint8_t, 7u>, 10u> glyphs {{
      {{14, 17, 17, 31, 17, 17, 17}}, // A
      {{30, 17, 17, 30, 16, 16, 16}}, // P
      {{14, 17, 17, 17, 17, 17, 14}}, // O
      {{16, 16, 16, 16, 16, 16, 31}}, // L
      {{15, 16, 16, 14, 1, 1, 30}},   // S
      {{17, 17, 17, 17, 17, 17, 14}}, // U
      {{30, 17, 17, 30, 17, 17, 30}}, // B
      {{31, 4, 4, 4, 4, 4, 4}},      // T
      {{14, 4, 4, 4, 4, 4, 14}},     // I
      {{31, 16, 16, 30, 16, 16, 31}}, // E
    }};
    constexpr std::array<int, 15u> text {0, 1, 2, 3, 3, 2, -1, 4, 5, 6, 7, 8, 7, 3, 9};
    constexpr UINT scale = 8u;
    const UINT left = (width - static_cast<UINT>(text.size()) * 6u * scale) / 2u;
    const UINT top = height - 104u;
    for (UINT pass = 0u; pass < 2u; ++pass) {
      for (std::size_t character = 0u; character < text.size(); ++character) {
        if (text[character] < 0) continue;
        for (UINT row = 0u; row < 7u; ++row) {
          for (UINT column = 0u; column < 5u; ++column) {
            if ((glyphs[static_cast<std::size_t>(text[character])][row] & (16u >> column)) == 0u) continue;
            const int radius = pass == 0u ? 2 : 0;
            const int x0 = static_cast<int>(left + character * 6u * scale + column * scale);
            const int y0 = static_cast<int>(top + row * scale);
            for (int y = y0 - radius; y < y0 + static_cast<int>(scale) + radius; ++y) {
              for (int x = x0 - radius; x < x0 + static_cast<int>(scale) + radius; ++x) {
                out.pixels[static_cast<std::size_t>(y) * width + static_cast<UINT>(x)] =
                  pass == 0u ? 0xff080808u : (follower ? 0xffd02880u : 0xfff5f0e8u);
              }
            }
          }
        }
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
    const D3D11_SUBRESOURCE_DATA initial {
      out.pixels.data(), width * static_cast<UINT>(sizeof(std::uint32_t)), 0u
    };
    return SUCCEEDED(device->CreateTexture2D(&desc, &initial, &out.texture)) &&
      SUCCEEDED(device->CreateShaderResourceView(out.texture.Get(), nullptr, &out.view));
  };
  source_t source_n;
  ASSERT_TRUE(create_source(source_width, source_height, false, source_n));

  struct payload_t {
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT width = 0u, height = 0u, element_stride = 0u;
    std::vector<std::uint8_t> bytes;
  };
  // What one completed observation publishes for text and its draw: the observation's identity,
  // the band the mask was made from, the scene's field, the plane's state, the matte and the
  // condition the draw reads.
  enum view_e : std::size_t { identity_view, band_view, base_view, matte_view, view_count };
  using tuple_t = std::array<payload_t, view_count>;
  constexpr std::array<const char *, view_count> names {
    "identity", "band", "Base", "matte"
  };
  const auto read_view = [&](ID3D11ShaderResourceView *view, payload_t &out) {
    if (!view) return false;
    out = {};
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    resource->GetType(&out.dimension);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (out.dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
      ComPtr<ID3D11Buffer> buffer, staging;
      if (FAILED(resource.As(&buffer))) return false;
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      out.width = desc.ByteWidth;
      out.height = 1u;
      out.element_stride = desc.StructureByteStride;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0u;
      desc.StructureByteStride = 0u;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) return false;
      context->CopyResource(staging.Get(), buffer.Get());
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
      out.bytes.resize(desc.ByteWidth);
      std::memcpy(out.bytes.data(), mapped.pData, out.bytes.size());
      context->Unmap(staging.Get(), 0u);
      return true;
    }
    if (out.dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return false;
    ComPtr<ID3D11Texture2D> texture, staging;
    if (FAILED(resource.As(&texture))) return false;
    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    out.format = desc.Format;
    out.width = desc.Width;
    out.height = desc.Height;
    out.element_stride = desc.Format == DXGI_FORMAT_R32_UINT || desc.Format == DXGI_FORMAT_R32_FLOAT ? 4u :
      desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u :
      desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16u : 0u;
    if (out.element_stride == 0u || desc.MipLevels != 1u || desc.ArraySize != 1u) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0u;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    context->CopyResource(staging.Get(), texture.Get());
    if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
    const auto row_bytes = static_cast<std::size_t>(out.width) * out.element_stride;
    out.bytes.resize(row_bytes * out.height);
    for (UINT y = 0u; y < out.height; ++y) {
      std::memcpy(out.bytes.data() + y * row_bytes,
                  static_cast<const std::uint8_t *>(mapped.pData) + y * mapped.RowPitch, row_bytes);
    }
    context->Unmap(staging.Get(), 0u);
    return true;
  };
  const auto read_tuple = [&](const models::depth_observation_views_t &result, tuple_t &out) {
    const std::array<ID3D11ShaderResourceView *, view_count> views {
      result.text_identity.Get(), result.text_band.Get(),
      result.final_parallax(), result.text_matte.Get()
    };
    for (std::size_t i = 0u; i < views.size(); ++i) {
      if (!read_view(views[i], out[i]))
        return false;
    }
    return true;
  };
  using snapshots_t = std::array<payload_t, 2u>;
  constexpr std::array<const char *, 2u> snapshot_names {"raw depth", "model input"};
  const auto read_snapshots = [&](const models::depth_observation_views_t &result, snapshots_t &out) {
    return read_view(result.raw_model_depth_snapshot.Get(), out[0]) &&
           read_view(result.model_input_snapshot.Get(), out[1]);
  };
  const auto wait_until_reusable = [](models::video_depth_estimator &estimator) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      if (estimator.can_accept_frame()) return true;
      if (estimator.has_terminal_failure()) return false;
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  };
  const auto submit_n = [&](models::video_depth_estimator &estimator, bool warm) {
    return estimator.estimate_depth(
      source_n.view.Get(), models::input_color_space::srgb, warm ? frame_n - 1u : frame_n,
      false, {}, models::depth_optional_work_mode_e::ordinary,
      {.observation_timestamp_us = warm ? clock_n - 33333u : clock_n}
    );
  };

  // A serialized control supplies the bytes the production chain really publishes, not a CPU
  // model. Release its physical engine context before constructing either pipelined estimator.
  tuple_t expected, expected_dump;
  snapshots_t expected_snapshots;
  for (const bool request_dump : {false, true}) {
    models::video_depth_estimator control {
      device, context, assets, config::video_t::sbs_t {}, video::host_sbs_v2_depth_model()
    };
    ASSERT_TRUE(control.is_valid());
    const auto warm = submit_n(control, true);
    ASSERT_TRUE(warm.submission.inference_enqueued);
    ASSERT_TRUE(warm.submission.text_mask_inference_enqueued);
    ASSERT_TRUE(control.finish_pending_depth_for_evaluation().observation.completed_frame_valid);
    ASSERT_TRUE(wait_until_reusable(control));
    const auto submission = submit_n(control, false);
    ASSERT_TRUE(submission.submission.inference_enqueued);
    ASSERT_TRUE(submission.submission.text_mask_inference_enqueued);
    const auto expected_metadata = control.finish_pending_depth_for_evaluation(
      models::input_color_space::srgb,
      request_dump
    );
    ASSERT_TRUE(models::subtitle_evidence_is_exact_frame(expected_metadata.observation));
    ASSERT_EQ(expected_metadata.observation.completed_frame_id, frame_n);
    ASSERT_TRUE(read_tuple(expected_metadata.observation, request_dump ? expected_dump : expected));
    if (request_dump) {
      ASSERT_TRUE(read_snapshots(expected_metadata.observation, expected_snapshots));
    }
  }

  const UINT crop_height = models::text_mask_source_crop_height(source_width, source_height);
  const auto half_unorm8 = [](std::uint32_t channel) -> std::uint16_t {
    if (channel == 0u) return 0u;
    const auto bits = std::bit_cast<std::uint32_t>(static_cast<float>(channel) / 255.0f);
    // The native R16_FLOAT texture store converts these normal positive FP32 values with
    // round-to-zero. A nearest-even CPU cast is a different numeric oracle.
    return static_cast<std::uint16_t>((((bits >> 23u) & 255u) - 112u) << 10u |
                                      ((bits & 0x7fffffu) >> 13u));
  };
  std::vector<std::uint16_t> expected_source(static_cast<std::size_t>(source_width) * crop_height * 4u);
  for (UINT y = 0u; y < crop_height; ++y) {
    for (UINT x = 0u; x < source_width; ++x) {
      const auto rgb = source_n.pixels[static_cast<std::size_t>(source_height - crop_height + y) * source_width + x];
      const auto index = (static_cast<std::size_t>(y) * source_width + x) * 4u;
      expected_source[index] = half_unorm8((rgb >> 16u) & 255u);
      expected_source[index + 1u] = half_unorm8((rgb >> 8u) & 255u);
      expected_source[index + 2u] = half_unorm8(rgb & 255u);
      expected_source[index + 3u] = 0x3c00u;
    }
  }
  ASSERT_EQ(expected[band_view].bytes.size(), expected_source.size() * sizeof(std::uint16_t));
  ASSERT_EQ(std::memcmp(expected[band_view].bytes.data(), expected_source.data(), expected[band_view].bytes.size()), 0)
    << "The control must publish actual native source pixels, not a zeroed/ineligible snapshot.";
  // The control's mask is of this observation: its identity says the mask network ran for it.
  ASSERT_EQ(expected[identity_view].bytes.size(), v2::text_identity_word_count * sizeof(std::uint32_t));
  std::uint32_t control_mask_current = 0u;
  std::memcpy(&control_mask_current, expected[identity_view].bytes.data() + 2u * sizeof(std::uint32_t), sizeof(control_mask_current));
  ASSERT_EQ(control_mask_current, 1u) << "An observation without a mask cannot serve as the oracle.";

  struct follower_case_t {
    UINT width, height;
    models::depth_optional_work_mode_e optional_work;
    std::uint64_t subtitle_context_generation;
    bool request_dump = false;
  };

  constexpr std::array<follower_case_t, 6u> followers {{
    {1280u, 720u, models::depth_optional_work_mode_e::ordinary, 0u},
    {1920u, 1080u, models::depth_optional_work_mode_e::ordinary, 0u},
    {1280u, 720u, models::depth_optional_work_mode_e::ordinary, 1u},
    {1280u, 720u, models::depth_optional_work_mode_e::disable_subtitle, 0u},
    {1280u, 720u, models::depth_optional_work_mode_e::suppress_subtitle, 0u},
    {1280u, 720u, models::depth_optional_work_mode_e::ordinary, 0u, true},
  }};
  for (const auto &test_case : followers) {
    const bool defer_context_admission = test_case.subtitle_context_generation != 0u ||
                                         test_case.optional_work == models::depth_optional_work_mode_e::disable_subtitle;
    SCOPED_TRACE(std::to_string(test_case.width) + 'x' + std::to_string(test_case.height) +
      " scope=" + std::to_string(test_case.subtitle_context_generation) +
      " disable=" + std::to_string(test_case.optional_work == models::depth_optional_work_mode_e::disable_subtitle) +
      " dump=" + std::to_string(test_case.request_dump));
    source_t follower;
    ASSERT_TRUE(create_source(test_case.width, test_case.height, true, follower));
    models::video_depth_estimator estimator {
      device, context, assets, config::video_t::sbs_t {}, video::host_sbs_v2_depth_model()
    };
    ASSERT_TRUE(estimator.is_valid());
    const auto warm = submit_n(estimator, true);
    ASSERT_TRUE(warm.submission.inference_enqueued);
    ASSERT_TRUE(warm.submission.text_mask_inference_enqueued);
    expect_empty_depth_observation(warm.observation);
    ASSERT_TRUE(estimator.finish_pending_depth_for_evaluation().observation.completed_frame_valid);
    ASSERT_TRUE(wait_until_reusable(estimator));
    const auto pending_n = submit_n(estimator, false);
    ASSERT_TRUE(pending_n.submission.inference_enqueued);
    ASSERT_TRUE(pending_n.submission.text_mask_inference_enqueued);
    expect_empty_depth_observation(pending_n.observation);
    // Query readiness only. The next estimate consumes N and may admit N+1 only when its
    // context does not need to clear any singleton resource belonging to N's publication.
    ASSERT_TRUE(wait_until_reusable(estimator));
    models::depth_input_region_t follower_region;
    if (test_case.request_dump) {
      // This case must allow N+1 on the existing field while N's diagnostic views are inspected.
      const auto plan = models::plan_host_sbs_v2_adaptive_video_region(
        {160u, 60u, 1200u, 660u}, source_width, source_height
      );
      ASSERT_TRUE(plan);
      ASSERT_EQ(plan->tensor_shape, models::fit_host_sbs_v2_depth_tensor_shape(source_width, source_height));
      ASSERT_GT(plan->tensor_content.left, 0u);
      follower_region = {
        .source_width = source_width,
        .source_height = source_height,
        .left = 160u,
        .top = 60u,
        .right = 1200u,
        .bottom = 660u,
        .tensor_content = plan->tensor_content,
        .analysis_generation = 1u,
        .authority = models::depth_analysis_authority_e::foreground_client,
      };
      ASSERT_TRUE(follower_region.valid());
    }
    const auto completed_n = estimator.estimate_depth(
      follower.view.Get(),
      models::input_color_space::srgb,
      frame_n + 1u,
      test_case.request_dump,
      follower_region,
      test_case.optional_work,
      {.observation_timestamp_us = clock_n + 33333u},
      test_case.subtitle_context_generation
    );
    ASSERT_TRUE(completed_n.observation.completed_frame_valid);
    ASSERT_EQ(completed_n.observation.completed_frame_id, frame_n);
    ASSERT_EQ(completed_n.submission.inference_enqueued, !defer_context_admission);
    ASSERT_EQ(completed_n.submission.text_mask_inference_enqueued, !defer_context_admission && test_case.optional_work == models::depth_optional_work_mode_e::ordinary);
    ASSERT_FALSE(completed_n.submission.gpu_undecided_transaction_enqueued);
    ASSERT_FALSE(completed_n.observation.subtitle_work_suppressed);
    ASSERT_TRUE(models::subtitle_evidence_is_exact_frame(completed_n.observation));
    ASSERT_TRUE(estimator.publication_is_current(completed_n.observation.publication));
    ASSERT_EQ(completed_n.observation.input_region.source_width, source_width);
    ASSERT_EQ(completed_n.observation.input_region.source_height, source_height);
    EXPECT_FALSE(completed_n.observation.input_region.is_video_region());
    snapshots_t snapshots_before;
    if (test_case.request_dump) {
      ASSERT_TRUE(read_snapshots(completed_n.observation, snapshots_before));
      EXPECT_EQ(completed_n.observation.guidance_model_input_snapshot.Get(), completed_n.observation.model_input_snapshot.Get());
      EXPECT_EQ(completed_n.observation.refined_model_depth_snapshot.Get(), completed_n.observation.raw_model_depth_snapshot.Get());
      ComPtr<ID3D11Resource> raw, snapshot;
      ASSERT_TRUE(completed_n.observation.raw_model_depth);
      completed_n.observation.raw_model_depth->GetResource(&raw);
      completed_n.observation.raw_model_depth_snapshot->GetResource(&snapshot);
      EXPECT_NE(raw.Get(), snapshot.Get());
      for (std::size_t i = 0u; i < snapshots_before.size(); ++i) {
        SCOPED_TRACE(snapshot_names[i]);
        EXPECT_EQ(snapshots_before[i].dimension, expected_snapshots[i].dimension);
        EXPECT_EQ(snapshots_before[i].format, expected_snapshots[i].format);
        EXPECT_EQ(snapshots_before[i].width, expected_snapshots[i].width);
        EXPECT_EQ(snapshots_before[i].height, expected_snapshots[i].height);
        EXPECT_EQ(snapshots_before[i].element_stride, expected_snapshots[i].element_stride);
        EXPECT_EQ(snapshots_before[i].bytes, expected_snapshots[i].bytes);
      }
    }

    tuple_t before, after;
    ASSERT_TRUE(read_tuple(completed_n.observation, before));
    ASSERT_EQ(before[identity_view].bytes.size(), v2::text_identity_word_count * sizeof(std::uint32_t));
    std::array<std::uint32_t, v2::text_identity_word_count> identity {};
    std::memcpy(identity.data(), before[identity_view].bytes.data(), before[identity_view].bytes.size());
    EXPECT_EQ(identity[0u], v2::text_identity_schema);
    EXPECT_EQ(identity[1u], v2::text_identity_tag);
    EXPECT_EQ(identity[2u], 1u);
    EXPECT_EQ(identity[v2::text_identity_matte_valid_word], 1u);
    EXPECT_EQ(identity[4u], static_cast<std::uint32_t>(frame_n));
    EXPECT_EQ(identity[5u], static_cast<std::uint32_t>(frame_n >> 32u));
    EXPECT_EQ(identity[6u], 0u);
    EXPECT_EQ(identity[7u], 0u);
    EXPECT_EQ(identity[8u], source_width);
    EXPECT_EQ(identity[9u], source_height);
    EXPECT_EQ(identity[10u], source_height - crop_height);
    EXPECT_EQ(identity[11u], crop_height);
    EXPECT_EQ(identity[12u], static_cast<UINT>(completed_n.observation.field_width));
    EXPECT_EQ(identity[13u], static_cast<UINT>(completed_n.observation.field_height));
    EXPECT_EQ(identity[20u], static_cast<std::uint32_t>(clock_n));
    EXPECT_EQ(identity[21u], static_cast<std::uint32_t>(clock_n >> 32u));
    EXPECT_EQ(identity[22u], v2::text_identity_recipe);
    // The band and the matte are the picture's rows the mask reads, at native size.
    for (const auto index : {band_view, matte_view}) {
      EXPECT_EQ(before[index].width, source_width) << names[index];
      EXPECT_EQ(before[index].height, crop_height) << names[index];
    }
    EXPECT_EQ(before[band_view].format, DXGI_FORMAT_R16G16B16A16_FLOAT);
    EXPECT_EQ(before[band_view].element_stride, 4u * sizeof(std::uint16_t));
    EXPECT_EQ(before[band_view].bytes.size(), std::size_t(source_width) * crop_height * 4u * sizeof(std::uint16_t));
    EXPECT_EQ(before[matte_view].format, DXGI_FORMAT_R32_UINT);
    EXPECT_EQ(identity[24], static_cast<std::uint32_t>(clock_n));
    // The matte is of this observation's mask: the identity checked above says so in words 2
    // and 23, and the draw's copies of the two are taken together.
    ASSERT_TRUE(completed_n.observation.subtitle_draw_publication);
    EXPECT_EQ(completed_n.observation.text_matte.Get(),
              completed_n.observation.subtitle_draw_publication->srv[models::host_sbs_subtitle_publication::matte].Get());
    EXPECT_EQ(completed_n.observation.text_identity.Get(),
              completed_n.observation.subtitle_draw_publication->srv[models::host_sbs_subtitle_publication::identity].Get());
    const auto &expected_tuple = test_case.request_dump ? expected_dump : expected;
    for (std::size_t i = 0u; i < before.size(); ++i) {
      SCOPED_TRACE(names[i]);
      EXPECT_EQ(before[i].dimension, expected_tuple[i].dimension);
      EXPECT_EQ(before[i].format, expected_tuple[i].format);
      EXPECT_EQ(before[i].width, expected_tuple[i].width);
      EXPECT_EQ(before[i].height, expected_tuple[i].height);
      EXPECT_EQ(before[i].element_stride, expected_tuple[i].element_stride);
      EXPECT_EQ(before[i].bytes, expected_tuple[i].bytes);
    }
    // N+1 may finish CUDA or remain unadmitted. Neither case may replace N's complete published
    // tuple, including the scene's field and the plane's state, before the next admission or
    // completion is consumed.
    ASSERT_TRUE(wait_until_reusable(estimator));
    ASSERT_TRUE(estimator.publication_is_current(completed_n.observation.publication));
    ASSERT_TRUE(read_tuple(completed_n.observation, after));
    if (test_case.request_dump) {
      snapshots_t snapshots_after;
      ASSERT_TRUE(read_snapshots(completed_n.observation, snapshots_after));
      for (std::size_t i = 0u; i < snapshots_after.size(); ++i) {
        SCOPED_TRACE(snapshot_names[i]);
        EXPECT_EQ(snapshots_after[i].bytes, snapshots_before[i].bytes);
      }
    }
    for (std::size_t i = 0u; i < after.size(); ++i) {
      SCOPED_TRACE(names[i]);
      EXPECT_EQ(after[i].dimension, before[i].dimension);
      EXPECT_EQ(after[i].format, before[i].format);
      EXPECT_EQ(after[i].width, before[i].width);
      EXPECT_EQ(after[i].height, before[i].height);
      EXPECT_EQ(after[i].element_stride, before[i].element_stride);
      EXPECT_EQ(after[i].bytes, before[i].bytes);
    }
    if (defer_context_admission) {
      // Returning N did not accept any part of the new request. No hidden pending work exists,
      // and the next actual admission must still perform the requested context reset.
      const auto no_pending = estimator.finish_pending_depth_for_evaluation();
      expect_empty_depth_observation(no_pending.observation);
      EXPECT_EQ(no_pending.status.cuda_graph_active, completed_n.status.cuda_graph_active);
      EXPECT_FALSE(no_pending.submission.inference_enqueued);
      EXPECT_FALSE(no_pending.submission.text_mask_inference_enqueued);
      EXPECT_FALSE(no_pending.completion.input_domain_reset);
      ASSERT_TRUE(estimator.publication_is_current(completed_n.observation.publication));
      const auto admitted_follower = estimator.estimate_depth(
        follower.view.Get(), models::input_color_space::srgb, frame_n + 1u, false, {},
        test_case.optional_work,
        {.observation_timestamp_us = clock_n + 33333u},
        test_case.subtitle_context_generation
      );
      expect_empty_depth_observation(admitted_follower.observation);
      ASSERT_TRUE(admitted_follower.submission.inference_enqueued);
      ASSERT_FALSE(admitted_follower.submission.gpu_undecided_transaction_enqueued);
      EXPECT_EQ(admitted_follower.submission.text_mask_inference_enqueued, test_case.optional_work == models::depth_optional_work_mode_e::ordinary);
      EXPECT_FALSE(estimator.publication_is_current(completed_n.observation.publication));
    }
    // A new publication ends N's borrowed view lifetime. Never claim that saved SRVs
    // authenticate N after that invalidation.
    const auto completed_follower = estimator.finish_pending_depth_for_evaluation();
    ASSERT_TRUE(completed_follower.observation.completed_frame_valid);
    EXPECT_EQ(completed_follower.observation.completed_frame_id, frame_n + 1u);
    if (test_case.request_dump) {
      EXPECT_TRUE(completed_follower.observation.input_region.is_video_region());
      EXPECT_EQ(completed_follower.observation.input_region.left, follower_region.left);
      EXPECT_EQ(completed_follower.observation.input_region.top, follower_region.top);
      EXPECT_EQ(completed_follower.observation.input_region.analysis_generation, follower_region.analysis_generation);
      EXPECT_GT(completed_follower.observation.field_content.left, 0u);
    }
    EXPECT_EQ(completed_follower.observation.subtitle_work_suppressed, models::depth_optional_work_suppresses_subtitle(test_case.optional_work));
    EXPECT_FALSE(estimator.publication_is_current(completed_n.observation.publication));
    if (models::depth_optional_work_suppresses_subtitle(test_case.optional_work)) {
      // A completion without subtitle work publishes the scene's field and hands no matte and
      // no draw input to the renderer.
      ASSERT_TRUE(completed_follower.observation.v2_base_final_parallax);
      EXPECT_EQ(completed_follower.observation.final_parallax(), completed_follower.observation.v2_base_final_parallax.Get());
      EXPECT_FALSE(completed_follower.observation.text_matte);
      EXPECT_FALSE(completed_follower.observation.subtitle_draw_publication);
      EXPECT_FALSE(models::subtitle_evidence_is_exact_frame(completed_follower.observation));
      payload_t follower_identity;
      ASSERT_TRUE(read_view(completed_follower.observation.text_identity.Get(), follower_identity));
      ASSERT_EQ(follower_identity.bytes.size(), before[identity_view].bytes.size());
      if (test_case.optional_work == models::depth_optional_work_mode_e::disable_subtitle) {
        // Entering a context that excludes subtitle work empties the plane's state.
        EXPECT_TRUE(std::all_of(follower_identity.bytes.begin(), follower_identity.bytes.end(),
          [](std::uint8_t value) { return value == 0u; }));
      } else {
        const std::array<std::pair<view_e, ID3D11ShaderResourceView *>, 2u> kept {{
          {identity_view, completed_follower.observation.text_identity.Get()},
          {band_view, completed_follower.observation.text_band.Get()},
        }};
        for (const auto &[index, view] : kept) {
          SCOPED_TRACE(names[index]);
          payload_t retained;
          ASSERT_TRUE(read_view(view, retained));
          EXPECT_EQ(retained.width, before[index].width);
          EXPECT_EQ(retained.height, before[index].height);
          EXPECT_EQ(retained.bytes, before[index].bytes);
        }
      }
    }
    EXPECT_FALSE(estimator.has_terminal_failure());
  }
}

// Actual joined observations of a committed frame with a subtitle, and their publication; no
// CPU mask or warp oracle.
TEST(TensorRtTextPublicationGpuTest, FreshEligibleObservationsProtectTextHoldIdleTupleAndResetScopeAndExtent) {
  const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
  if (!enabled || std::string_view {enabled} != "1") {
    GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
  }
  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;
  namespace receipt = models::host_sbs_gpu_completion_receipt;
  const auto image_path = std::filesystem::path {SUNSHINE_SOURCE_DIR} /
    "tools/sbsbench/clips/subtitle_cjk_dense/frame_00008.png";
  constexpr auto image_sha = "4e8e31f48ff3d209f924e81224b1b25f055d3c94bb481d7eaf304a1aaedae406";
  ASSERT_EQ(models::file_sha256_hex(image_path), image_sha);
  RecordProperty("committed_source_sha256", image_sha);

  struct com_scope_t {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~com_scope_t() { if (SUCCEEDED(status)) CoUninitialize(); }
  } com_scope;
  ASSERT_TRUE(SUCCEEDED(com_scope.status) || com_scope.status == RPC_E_CHANGED_MODE);
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> image;
  ComPtr<IWICFormatConverter> converter;
  ASSERT_TRUE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
  ASSERT_TRUE(SUCCEEDED(factory->CreateDecoderFromFilename(image_path.c_str(), nullptr,
    GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)));
  ASSERT_TRUE(SUCCEEDED(decoder->GetFrame(0u, &image)));
  UINT source_width = 0u, source_height = 0u;
  ASSERT_TRUE(SUCCEEDED(image->GetSize(&source_width, &source_height)));
  ASSERT_EQ(source_width, 854u);
  ASSERT_EQ(source_height, 480u);
  ASSERT_TRUE(SUCCEEDED(factory->CreateFormatConverter(&converter)));
  ASSERT_TRUE(SUCCEEDED(converter->Initialize(image.Get(), GUID_WICPixelFormat32bppBGRA,
    WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)));
  std::vector<std::uint32_t> image_pixels(static_cast<std::size_t>(source_width) * source_height);
  ASSERT_TRUE(SUCCEEDED(converter->CopyPixels(nullptr, source_width * 4u,
    static_cast<UINT>(image_pixels.size() * 4u), reinterpret_cast<BYTE *>(image_pixels.data()))));
  converter.Reset(); image.Reset(); decoder.Reset(); factory.Reset();

  // Declared first, so the device is really released after the test's other D3D11 objects.
  d3d11_device_release_fixture::device_release_t device_release;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL actual {};
  constexpr D3D_FEATURE_LEVEL requested[] {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
    D3D11_CREATE_DEVICE_BGRA_SUPPORT, requested, static_cast<UINT>(std::size(requested)),
    D3D11_SDK_VERSION, &device, &actual, &context)));
  device_release.watch(context.Get());
  constexpr std::uint32_t changed_rgb = 0xff00ff00u;
  const auto create_source = [&](UINT width, UINT height, ComPtr<ID3D11ShaderResourceView> &view,
                               std::optional<std::array<UINT, 2u>> patch_center = std::nullopt) {
    // The extent-reset input is the same committed scene at a declared nearest-neighbour raster
    // size. This is fixture preparation, never a CPU depth/contour/warp implementation.
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
    for (UINT y = 0u; y < height; ++y) {
      for (UINT x = 0u; x < width; ++x) {
        pixels[static_cast<std::size_t>(y) * width + x] = image_pixels[
          static_cast<std::size_t>(std::uint64_t(y) * source_height / height) * source_width +
          static_cast<std::size_t>(std::uint64_t(x) * source_width / width)];
      }
    }
    if (patch_center) {
      // A fixed five-by-five appearance change excludes every old +/-2 anchor at its center.
      // The detector/current-cover owner is still obtained from the actual production path.
      for (UINT y = (*patch_center)[1u] - 2u; y <= (*patch_center)[1u] + 2u; ++y) {
        for (UINT x = (*patch_center)[0u] - 2u; x <= (*patch_center)[0u] + 2u; ++x) {
          pixels[static_cast<std::size_t>(y) * width + x] = changed_rgb;
        }
      }
    }
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width; desc.Height = height; desc.MipLevels = 1u; desc.ArraySize = 1u;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial {pixels.data(), width * 4u, 0u};
    ComPtr<ID3D11Texture2D> texture;
    return SUCCEEDED(device->CreateTexture2D(&desc, &initial, &texture)) &&
      SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
  };
  ComPtr<ID3D11ShaderResourceView> source, larger_source;
  ASSERT_TRUE(create_source(source_width, source_height, source));
  ASSERT_TRUE(create_source(1920u, 1080u, larger_source));

  struct payload_t {
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT width = 0u, height = 0u, stride = 0u;
    std::vector<std::uint8_t> bytes;
  };
  // Everything one completed observation publishes: depth, the scene's fields and their state,
  // and the text protection of the same observation.
  enum view_e : std::size_t {
    depth_health_view, raw_model_depth_view, base_view, eyes_view, rows_view, state_view,
    identity_view, band_view, matte_view, view_count
  };
  constexpr std::array<const char *, view_count> names {
    "depth health", "raw model depth", "Base", "eyes", "rows", "state", "identity", "band", "matte"
  };
  using tuple_t = std::array<payload_t, view_count>;
  const auto read_view = [&](ID3D11ShaderResourceView *view, payload_t &out) {
    if (!view) return false;
    out = {};
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    resource->GetType(&out.dimension);
    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (out.dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
      ComPtr<ID3D11Buffer> buffer, staging;
      if (FAILED(resource.As(&buffer))) return false;
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      out.width = desc.ByteWidth; out.height = 1u; out.stride = desc.StructureByteStride;
      if (desc.ByteWidth == 0u || desc.ByteWidth > 128u * 1024u * 1024u) return false;
      desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0u; desc.StructureByteStride = 0u;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &staging))) return false;
      context->CopyResource(staging.Get(), buffer.Get());
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
      out.bytes.resize(desc.ByteWidth);
      std::memcpy(out.bytes.data(), mapped.pData, out.bytes.size());
      context->Unmap(staging.Get(), 0u);
      return true;
    }
    if (out.dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return false;
    ComPtr<ID3D11Texture2D> texture, staging;
    if (FAILED(resource.As(&texture))) return false;
    D3D11_TEXTURE2D_DESC desc {};
    texture->GetDesc(&desc);
    out.format = desc.Format; out.width = desc.Width; out.height = desc.Height;
    out.stride = desc.Format == DXGI_FORMAT_R32_UINT || desc.Format == DXGI_FORMAT_R32_FLOAT ? 4u :
      desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u :
      desc.Format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16u : 0u;
    if (out.stride == 0u || desc.MipLevels != 1u || desc.ArraySize != 1u) return false;
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0u;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    context->CopyResource(staging.Get(), texture.Get());
    if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
    const auto row_bytes = static_cast<std::size_t>(desc.Width) * out.stride;
    out.bytes.resize(row_bytes * desc.Height);
    for (UINT y = 0u; y < desc.Height; ++y) {
      std::memcpy(out.bytes.data() + y * row_bytes,
        static_cast<const std::uint8_t *>(mapped.pData) + y * mapped.RowPitch, row_bytes);
    }
    context->Unmap(staging.Get(), 0u);
    return true;
  };
  const auto read_tuple = [&](const models::depth_observation_views_t &result, tuple_t &out) {
    const auto companions = models::host_sbs_eye_field::companions(result.final_parallax());
    const std::array<ID3D11ShaderResourceView *, view_count> views {
      result.depth_health_state.Get(), result.raw_model_depth.Get(),
      result.final_parallax(), companions.eyes.Get(), companions.rows.Get(), result.v2_state.Get(),
      result.text_identity.Get(), result.text_band.Get(), result.text_matte.Get(),
    };
    for (std::size_t i = 0u; i < views.size(); ++i) {
      if (!read_view(views[i], out[i]))
        return false;
    }
    return true;
  };
  const auto word = [](const payload_t &payload, std::size_t index) {
    std::uint32_t value = 0u;
    if ((index + 1u) * sizeof(value) <= payload.bytes.size()) {
      std::memcpy(&value, payload.bytes.data() + index * sizeof(value), sizeof(value));
    }
    return value;
  };
  const auto protected_pixels = [&](const payload_t &matte) {
    std::size_t count = 0u;
    for (std::size_t pixel = 0u; pixel < matte.bytes.size() / sizeof(std::uint32_t); ++pixel) {
      count += word(matte, pixel) == 1u;
    }
    return count;
  };
  // Text is protected and held: the plane's state says the mask and the depth are usable and
  // that a pixel is protected, the matte marks one, and the condition holds it at the plane.
  const auto nonempty = [&](const tuple_t &tuple) {
    return word(tuple[identity_view], 2) && word(tuple[identity_view], 26) &&
           protected_pixels(tuple[matte_view]) != 0u;
  };
  // A binary16 value as binary32 bits; signed zero, subnormals, infinities and NaN payloads kept.
  const auto half_bits = [](const std::uint16_t value) -> std::uint32_t {
    const std::uint32_t sign = static_cast<std::uint32_t>(value & 0x8000u) << 16u;
    const std::uint32_t exponent = (value >> 10u) & 0x1fu;
    std::uint32_t mantissa = value & 0x03ffu;
    if (exponent == 0u) {
      if (mantissa == 0u) {
        return sign;
      }
      int binary32_exponent = 127 - 14;
      while ((mantissa & 0x0400u) == 0u) {
        mantissa <<= 1u;
        --binary32_exponent;
      }
      return sign | (static_cast<std::uint32_t>(binary32_exponent) << 23u) | ((mantissa & 0x03ffu) << 13u);
    }
    if (exponent == 0x1fu) {
      return sign | 0x7f800000u | (mantissa << 13u);
    }
    return sign | ((exponent + 112u) << 23u) | (mantissa << 13u);
  };
  // One lane of a band pixel, as FP32 bits. The band's physical layout is checked by the caller.
  const auto band_lane = [half_bits](const payload_t &band, std::size_t pixel, std::size_t lane) {
    const auto offset = (pixel * 4u + lane) * sizeof(std::uint16_t);
    if (band.format != DXGI_FORMAT_R16G16B16A16_FLOAT || offset + sizeof(std::uint16_t) > band.bytes.size()) {
      ADD_FAILURE() << "Band lane is outside the physical FP16 payload";
      return std::uint32_t {0u};
    }
    const auto half = static_cast<std::uint16_t>(band.bytes[offset]) |
      (static_cast<std::uint16_t>(band.bytes[offset + 1u]) << 8u);
    return half_bits(static_cast<std::uint16_t>(half));
  };
  const auto assets = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  models::video_depth_estimator estimator {
    device, context, assets, config::video_t::sbs_t {}, video::host_sbs_v2_depth_model()
  };
  ASSERT_TRUE(estimator.is_valid());
  const auto wait_until_reusable = [&]() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      if (estimator.can_accept_frame()) return true;
      if (estimator.has_terminal_failure()) return false;
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  };
  const auto wait_for_receipt = [&](const models::depth_observation_views_t &publication)
    -> std::optional<receipt::receipt_t> {
    context->Flush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds {2};
    do {
      const auto batch = estimator.poll_publication_receipts();
      if (batch.failed)
        return std::nullopt;
      if (batch.current_publication && receipt::matches_publication(
            *batch.current_publication, publication.publication)) {
        return batch.current_publication;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds {1});
    } while (std::chrono::steady_clock::now() < deadline);
    return std::nullopt;
  };
  constexpr std::uint64_t first_frame = 0x10000a000ull;
  constexpr std::uint64_t first_clock = 0x200040000ull;
  std::uint64_t frame_id = first_frame, clock_us = first_clock;
  std::uint64_t subtitle_context_generation = 1u;
  models::depth_step_result_t baseline;
  std::optional<receipt::receipt_t> owner;
  tuple_t expected;
  // What every published text tuple must satisfy, whatever the picture: the identity and the
  // plane's state name the observation, the identity says whether the mask network ran for
  // it, the matte is the band's size and holds only 0, 1 and 2, the plane's count of protected
  // pixels is the matte's, and the condition agrees with the plane's state. `scene_clock` is
  // the source time of the depth the text was observed against: the observation's own when its
  // depth was inferred, the kept depth's owner's when it was kept.
  const auto expect_consistent_text_tuple = [&](
                                              const tuple_t &tuple,
                                              std::uint64_t frame,
                                              std::uint64_t clock,
                                              std::uint64_t scene_clock,
                                              bool mask_network_ran
                                            ) {
    ASSERT_EQ(tuple[identity_view].bytes.size(), v2::text_identity_word_count * sizeof(std::uint32_t));
    EXPECT_EQ(word(tuple[identity_view], 2u), mask_network_ran ? 1u : 0u);
    // Word 23 repeats word 2: with either at 0 the draw does not read the matte as this
    // observation's.
    EXPECT_EQ(word(tuple[identity_view], v2::text_identity_matte_valid_word), mask_network_ran ? 1u : 0u);
    EXPECT_EQ(word(tuple[identity_view], 4u), static_cast<std::uint32_t>(frame));
    EXPECT_EQ(word(tuple[identity_view], 5u), static_cast<std::uint32_t>(frame >> 32u));
    // Words 20 and 21 bind the mask to the scene by the clock of that depth. A kept depth's
    // clock is authenticated as its owner's only while the plane holds text against it.
    const auto identity_clock = static_cast<std::uint64_t>(word(tuple[identity_view], 20u)) |
      (static_cast<std::uint64_t>(word(tuple[identity_view], 21u)) << 32u);
    if (scene_clock == clock ||
        word(tuple[identity_view], 26u)) {
      EXPECT_EQ(identity_clock, scene_clock);
    } else {
      EXPECT_NE(identity_clock, 0u);
      EXPECT_LE(identity_clock, clock);
    }
    ASSERT_EQ(tuple[band_view].format, DXGI_FORMAT_R16G16B16A16_FLOAT);
    ASSERT_EQ(tuple[band_view].stride, 4u * sizeof(std::uint16_t));
    ASSERT_EQ(tuple[band_view].bytes.size(), std::size_t(tuple[band_view].width) * tuple[band_view].height * tuple[band_view].stride);
    ASSERT_EQ(tuple[matte_view].format, DXGI_FORMAT_R32_UINT);
    EXPECT_EQ(tuple[matte_view].width, tuple[band_view].width);
    EXPECT_EQ(tuple[matte_view].height, tuple[band_view].height);
    EXPECT_EQ(word(tuple[identity_view], 24), static_cast<std::uint32_t>(clock));
    EXPECT_EQ(word(tuple[identity_view], 25), static_cast<std::uint32_t>(clock >> 32));
    // 1 where text protects a pixel, 2 where only a line does (docs/host-sbs.md, the native pass).
    bool known_matte = true;
    for (std::size_t pixel = 0u; pixel < tuple[matte_view].bytes.size() / sizeof(std::uint32_t); ++pixel) {
      known_matte &= word(tuple[matte_view], pixel) <= 2u;
    }
    EXPECT_TRUE(known_matte);
  };
  // How an observation is submitted. A fresh one names no earlier owner, so its depth is
  // inferred. An offered one names the current owner: text does not decide about depth, so the
  // GPU decides whether the frame keeps that owner's depth, and its text is observed either
  // way. A changed subtitle context forces inference even for an offered one.
  enum class admission_e { fresh, offered, offered_after_context_change };
  const auto observe = [&](ID3D11ShaderResourceView *input, admission_e admission = admission_e::fresh) {
    ASSERT_TRUE(wait_until_reusable());
    const bool offer = admission != admission_e::fresh;
    if (offer) {
      ASSERT_TRUE(owner);
    }
    const auto request = offer ? models::make_gpu_adaptive_request(
                                   frame_id,
                                   true,
                                   &*owner,
                                   baseline.observation.publication,
                                   clock_us
                                 ) :
                                 models::gpu_adaptive_reuse_request {.observation_timestamp_us = clock_us};
    if (offer) {
      ASSERT_TRUE(request.authorize_gpu_undecided_reuse);
    }
    const auto previous_owner = owner;
    const auto old_publication = baseline.observation.publication;
    const auto submitted = estimator.estimate_depth(input, models::input_color_space::srgb,
      frame_id, false, {}, models::depth_optional_work_mode_e::ordinary, request,
      subtitle_context_generation);
    // Exactly one transaction is submitted, and the mask network takes part in it either way.
    ASSERT_NE(submitted.submission.inference_enqueued, submitted.submission.gpu_undecided_transaction_enqueued);
    if (admission == admission_e::offered) {
      EXPECT_TRUE(submitted.submission.gpu_undecided_transaction_enqueued)
        << "A frame the mask network runs on may keep its depth like any other";
    } else {
      ASSERT_TRUE(submitted.submission.inference_enqueued);
    }
    ASSERT_TRUE(submitted.submission.text_mask_inference_enqueued);
    const bool gpu_decides = submitted.submission.gpu_undecided_transaction_enqueued;
    baseline = estimator.finish_pending_depth_for_evaluation();
    ASSERT_TRUE(baseline.observation.completed_frame_valid);
    ASSERT_FALSE(baseline.observation.subtitle_work_suppressed);
    ASSERT_TRUE(baseline.observation.text_identity);
    EXPECT_EQ(baseline.observation.gpu_undecided_completion, gpu_decides);
    // The CPU learns a device-decided root's outcome only from its receipt, checked below.
    EXPECT_EQ(models::subtitle_evidence_is_exact_frame(baseline.observation), !gpu_decides);
    EXPECT_EQ(baseline.observation.completed_frame_id, frame_id);
    EXPECT_EQ(baseline.observation.final_parallax(), baseline.observation.v2_base_final_parallax.Get());
    if (previous_owner) {
      EXPECT_FALSE(estimator.publication_is_current(old_publication));
    }
    owner = wait_for_receipt(baseline.observation);
    ASSERT_TRUE(owner);
    ASSERT_TRUE(owner->depth_cache_authorized());
    // The text is this frame's own observation whether its depth was inferred or kept.
    ASSERT_TRUE(owner->subtitle_is_current());
    EXPECT_EQ(owner->subtitle_frame_id, frame_id);
    EXPECT_EQ(owner->subtitle, receipt::subtitle_disposition_e::optional_text_mask);
    if (owner->depth == receipt::depth_disposition_e::reuse) {
      ASSERT_TRUE(gpu_decides) << "Only a device-decided root can keep a depth";
      ASSERT_TRUE(previous_owner);
      EXPECT_EQ(owner->depth_owner_frame_id, previous_owner->depth_owner_frame_id);
      EXPECT_EQ(owner->depth_owner_timestamp_us, previous_owner->depth_owner_timestamp_us);
    } else {
      ASSERT_EQ(owner->depth, receipt::depth_disposition_e::infer);
      EXPECT_EQ(owner->depth_owner_frame_id, frame_id);
      EXPECT_EQ(owner->depth_owner_timestamp_us, clock_us);
    }
    ASSERT_TRUE(read_tuple(baseline.observation, expected));
    ASSERT_NO_FATAL_FAILURE(expect_consistent_text_tuple(
      expected, frame_id, clock_us, owner->depth_owner_timestamp_us, true
    ));
  };
  // The committed frame carries a subtitle. The mask network must protect it and the plane
  // must hold it; a few fresh observations are allowed for the depth and its range to settle.
  bool acquired = false;
  for (unsigned observation = 0u; observation < 8u && !acquired; ++observation) {
    if (observation != 0u) {
      ++frame_id; clock_us += 100000u;
    }
    observe(source.Get());
    ASSERT_FALSE(HasFatalFailure());
    acquired = nonempty(expected);
  }
  ASSERT_TRUE(acquired) << "The subtitle of the committed frame must be protected and held at the plane.";
  const auto original_owner_frame = owner->depth_owner_frame_id;
  const auto original_owner_clock = owner->depth_owner_timestamp_us;
  const auto verify_idle_hold = [&]() {
    const auto old_publication = baseline.observation.publication;
    const auto old_owner = *owner;
    const auto idle = estimator.try_finish_pending_depth_nonblocking(
      models::input_color_space::srgb, false
    );
    ASSERT_TRUE(idle.ready);
    EXPECT_FALSE(idle.result.observation.completed_frame_valid);
    EXPECT_FALSE(idle.result.submission.inference_enqueued);
    EXPECT_FALSE(idle.result.submission.gpu_undecided_transaction_enqueued);
    EXPECT_EQ(idle.query_count, 0u);
    const auto batch = estimator.poll_publication_receipts();
    ASSERT_FALSE(batch.failed);
    ASSERT_TRUE(batch.current_publication);
    EXPECT_EQ(batch.current_publication->expected, old_publication);
    EXPECT_EQ(batch.current_publication->depth_owner_frame_id, old_owner.depth_owner_frame_id);
    EXPECT_EQ(batch.current_publication->depth_owner_timestamp_us, old_owner.depth_owner_timestamp_us);
    EXPECT_EQ(batch.current_publication->subtitle_frame_id, old_owner.subtitle_frame_id);
    ASSERT_TRUE(estimator.publication_is_current(old_publication));
    tuple_t held;
    ASSERT_TRUE(read_tuple(baseline.observation, held));
    for (std::size_t i = 0u; i < expected.size(); ++i) {
      SCOPED_TRACE(names[i]);
      EXPECT_EQ(held[i].dimension, expected[i].dimension);
      EXPECT_EQ(held[i].format, expected[i].format);
      EXPECT_EQ(held[i].width, expected[i].width);
      EXPECT_EQ(held[i].height, expected[i].height);
      EXPECT_EQ(held[i].stride, expected[i].stride);
      EXPECT_EQ(held[i].bytes, expected[i].bytes);
    }
  };
  verify_idle_hold();
  ASSERT_FALSE(HasFatalFailure());
  verify_idle_hold();
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_EQ(owner->depth_owner_frame_id, original_owner_frame);
  EXPECT_EQ(owner->depth_owner_timestamp_us, original_owner_clock);

  // Text does not decide about depth. Offered the same picture again, the frame is the GPU's to
  // decide, and an unchanged picture keeps its depth. Its text is observed all the same: the
  // mask network runs for this frame, and the text stays protected and held against the kept
  // depth.
  const auto acquired_matte = expected[matte_view].bytes;
  ++frame_id; clock_us += 100000u;
  observe(source.Get(), admission_e::offered);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_FALSE(baseline.completion.input_domain_reset);
  EXPECT_EQ(owner->depth, receipt::depth_disposition_e::reuse) << "An unchanged picture keeps its depth";
  if (owner->depth == receipt::depth_disposition_e::reuse) {
    EXPECT_EQ(owner->depth_owner_frame_id, original_owner_frame);
    EXPECT_EQ(owner->depth_owner_timestamp_us, original_owner_clock);
    EXPECT_NE(owner->subtitle_frame_id, owner->depth_owner_frame_id);
  }
  EXPECT_EQ(expected[matte_view].bytes, acquired_matte)
    << "The mask has no memory: the same picture gives the same matte beside a kept depth";
  EXPECT_TRUE(nonempty(expected)) << "The subtitle must stay protected and held when the depth is kept.";
  verify_idle_hold();
  ASSERT_FALSE(HasFatalFailure());

  // Change the picture under a protected pixel, with room for the authored five-by-five patch.
  std::optional<std::size_t> witness;
  const auto band_width = expected[band_view].width, band_height = expected[band_view].height;
  for (UINT y = 2u; !witness && y + 2u < band_height; ++y) {
    for (UINT x = 2u; !witness && x + 2u < band_width; ++x) {
      const auto pixel = static_cast<std::size_t>(y) * band_width + x;
      if (word(expected[matte_view], pixel) == 1u) witness = pixel;
    }
  }
  ASSERT_TRUE(witness) << "A protected pixel must lie two pixels inside the band.";
  ComPtr<ID3D11ShaderResourceView> changed_source;
  const std::array<UINT, 2u> patch_center {
    static_cast<UINT>(*witness % band_width),
    static_cast<UINT>(*witness / band_width) + source_height - band_height,
  };
  ASSERT_TRUE(create_source(source_width, source_height, changed_source, patch_center));
  RecordProperty("authored_changed_patch", std::to_string(patch_center[0u]) + "," +
    std::to_string(patch_center[1u]) + ":5x5 BGRA ff00ff00");
  const auto old_band = expected[band_view].bytes;
  ++frame_id; clock_us += 100000u;
  // The changed picture is offered like any other. Whether the GPU keeps the depth for so small
  // a change or infers, the band and the mask are this frame's.
  observe(changed_source.Get(), admission_e::offered);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_FALSE(baseline.completion.input_domain_reset);
  // The published band is the changed picture's: the patch's centre is the authored green.
  EXPECT_NE(expected[band_view].bytes, old_band);
  EXPECT_EQ(band_lane(expected[band_view], *witness, 0u), std::bit_cast<std::uint32_t>(0.0f));
  EXPECT_EQ(band_lane(expected[band_view], *witness, 1u), std::bit_cast<std::uint32_t>(1.0f));
  EXPECT_EQ(band_lane(expected[band_view], *witness, 2u), std::bit_cast<std::uint32_t>(0.0f));
  verify_idle_hold();
  ASSERT_FALSE(HasFatalFailure());
  const auto changed_matte = expected[matte_view].bytes;
  const bool changed_nonempty = nonempty(expected);

  // A scope rejection can happen without changing the caller's semantic epoch. Hard disable
  // must still empty the text state, skip the mask network even for Dump, and publish Base.
  ASSERT_TRUE(wait_until_reusable());
  ++frame_id; clock_us += 100000u;
  const auto scope_domain = baseline.observation.publication.domain_tag;
  const auto disabled_request = models::make_gpu_adaptive_request(frame_id, true, &*owner, baseline.observation.publication, clock_us);
  ASSERT_TRUE(disabled_request.authorize_gpu_undecided_reuse);
  const auto disabled = estimator.estimate_depth(changed_source.Get(), models::input_color_space::srgb,
    frame_id, true, {}, models::depth_optional_work_mode_e::disable_subtitle, disabled_request,
    subtitle_context_generation);
  ASSERT_TRUE(disabled.submission.inference_enqueued);
  EXPECT_FALSE(disabled.submission.gpu_undecided_transaction_enqueued);
  EXPECT_FALSE(disabled.submission.text_mask_inference_enqueued);
  baseline = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(baseline.observation.completed_frame_valid);
  EXPECT_TRUE(baseline.observation.subtitle_work_suppressed);
  EXPECT_FALSE(baseline.completion.input_domain_reset);
  EXPECT_EQ(baseline.observation.publication.domain_tag, scope_domain);
  EXPECT_FALSE(models::subtitle_evidence_is_exact_frame(baseline.observation));
  owner = wait_for_receipt(baseline.observation);
  ASSERT_TRUE(owner);
  EXPECT_EQ(owner->subtitle, receipt::subtitle_disposition_e::suppressed);
  ASSERT_TRUE(baseline.observation.v2_base_final_parallax);
  EXPECT_EQ(baseline.observation.final_parallax(), baseline.observation.v2_base_final_parallax.Get());
  EXPECT_FALSE(baseline.observation.text_matte);
  EXPECT_FALSE(baseline.observation.subtitle_draw_publication);
  payload_t disabled_identity;
  ASSERT_TRUE(read_view(baseline.observation.text_identity.Get(), disabled_identity));
  EXPECT_TRUE(std::all_of(disabled_identity.bytes.begin(), disabled_identity.bytes.end(),
    [](const std::uint8_t byte) { return byte == 0u; }));

  // Returning to ordinary work under that same epoch starts from the emptied state. The mask
  // has no memory, so the same picture gives the same matte at once, and the text it protects
  // is held at once as well.
  owner.reset();
  ++frame_id; clock_us += 100000u;
  observe(changed_source.Get());
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_FALSE(baseline.completion.input_domain_reset);
  EXPECT_EQ(baseline.observation.publication.domain_tag, scope_domain);
  EXPECT_EQ(expected[matte_view].bytes, changed_matte);
  EXPECT_EQ(nonempty(expected), changed_nonempty);

  // An intervening disabled desktop may have been dropped while inference was busy. A later
  // changed epoch must force a fresh inference even when both admitted transactions are
  // ordinary and same-domain; the request offers reuse and observe() requires that inference
  // was forced all the same.
  ++subtitle_context_generation;
  ++frame_id; clock_us += 100000u;
  observe(changed_source.Get(), admission_e::offered_after_context_change);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_FALSE(baseline.completion.input_domain_reset);
  EXPECT_EQ(baseline.observation.publication.domain_tag, scope_domain);
  EXPECT_EQ(expected[matte_view].bytes, changed_matte);

  // An old-domain receipt is otherwise valid. A changed source extent must force/reset rather
  // than carry the old band's text state into a newly sized observation.
  ASSERT_TRUE(wait_until_reusable());
  ++frame_id; clock_us += 100000u;
  const auto old_domain = baseline.observation.publication.domain_tag;
  const auto reset_request = models::make_gpu_adaptive_request(frame_id, true, &*owner, baseline.observation.publication, clock_us);
  ASSERT_TRUE(reset_request.authorize_gpu_undecided_reuse);
  const auto resized = estimator.estimate_depth(larger_source.Get(), models::input_color_space::srgb,
    frame_id, false, {}, models::depth_optional_work_mode_e::ordinary, reset_request,
    subtitle_context_generation);
  ASSERT_TRUE(resized.submission.inference_enqueued);
  EXPECT_FALSE(resized.submission.gpu_undecided_transaction_enqueued);
  baseline = estimator.finish_pending_depth_for_evaluation();
  ASSERT_TRUE(baseline.observation.completed_frame_valid);
  EXPECT_TRUE(baseline.completion.input_domain_reset);
  EXPECT_NE(baseline.observation.publication.domain_tag, old_domain);
  ASSERT_TRUE(models::subtitle_evidence_is_exact_frame(baseline.observation));
  owner = wait_for_receipt(baseline.observation);
  ASSERT_TRUE(owner);
  ASSERT_EQ(owner->depth, receipt::depth_disposition_e::infer);
  ASSERT_TRUE(owner->subtitle_is_current());
  EXPECT_EQ(owner->depth_owner_frame_id, frame_id);
  EXPECT_EQ(owner->depth_owner_timestamp_us, clock_us);
  ASSERT_TRUE(read_tuple(baseline.observation, expected));
  ASSERT_NO_FATAL_FAILURE(expect_consistent_text_tuple(
    expected, frame_id, clock_us, clock_us, resized.submission.text_mask_inference_enqueued
  ));
  EXPECT_EQ(expected[band_view].width, 1920u);
  EXPECT_EQ(expected[band_view].height, models::text_mask_source_crop_height(1920u, 1080u));
  EXPECT_EQ(word(expected[identity_view], 8u), 1920u);
  EXPECT_EQ(word(expected[identity_view], 9u), 1080u);
  EXPECT_EQ(word(expected[identity_view], 3u), 0u);

  bool admitted = false;
  for (unsigned observation = 0u; observation < 8u; ++observation) {
    ++frame_id; clock_us += 100000u;
    observe(larger_source.Get());
    ASSERT_FALSE(HasFatalFailure());
    if (nonempty(expected)) { admitted = true; break; }
  }
  ASSERT_TRUE(admitted) << "The new extent must acquire its own nonempty tuple before testing its idle hold.";
  EXPECT_NE(owner->depth_owner_frame_id, original_owner_frame);
  EXPECT_NE(owner->depth_owner_timestamp_us, original_owner_clock);
  verify_idle_hold();
  ASSERT_FALSE(HasFatalFailure());
}

TEST(TensorRtConditionalWrapperGpuTest, AllAuthenticatedShapesBuildAndExecute) {
  const auto *enabled = std::getenv("APOLLO_RUN_TENSORRT_TESTS");
  if (!enabled || std::string_view {enabled} != "1") {
    GTEST_SKIP() << "Set APOLLO_RUN_TENSORRT_TESTS=1 for the local NVIDIA/TensorRT integration check.";
  }

  using Microsoft::WRL::ComPtr;
  // Declared first, so the device is really released after the test's other D3D11 objects.
  d3d11_device_release_fixture::device_release_t device_release;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL actual {};
  constexpr D3D_FEATURE_LEVEL requested[] = {
    D3D_FEATURE_LEVEL_11_1,
    D3D_FEATURE_LEVEL_11_0,
  };
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
    nullptr,
    D3D_DRIVER_TYPE_HARDWARE,
    nullptr,
    D3D11_CREATE_DEVICE_BGRA_SUPPORT,
    requested,
    static_cast<UINT>(std::size(requested)),
    D3D11_SDK_VERSION,
    &device,
    &actual,
    &context
  )));
  device_release.watch(context.Get());

  struct wrapper_shape_case_t {
    UINT source_width;
    UINT source_height;
    int dav2_width;
    int dav2_height;
  };
  constexpr std::array wrapper_shapes {
    wrapper_shape_case_t {1920u, 1080u, 770, 434},
    wrapper_shape_case_t {2560u, 1080u, 1022, 434},
    wrapper_shape_case_t {3440u, 1440u, 1036, 434},
    wrapper_shape_case_t {1080u, 1920u, 434, 770},
    wrapper_shape_case_t {1080u, 2560u, 434, 1022},
    wrapper_shape_case_t {1440u, 3440u, 434, 1036},
    wrapper_shape_case_t {2048u, 1536u, 574, 434},
    wrapper_shape_case_t {2388u, 1668u, 616, 434},
    wrapper_shape_case_t {2360u, 1640u, 630, 434},
    wrapper_shape_case_t {2160u, 1440u, 658, 434},
    wrapper_shape_case_t {1920u, 1200u, 700, 434},
    wrapper_shape_case_t {2160u, 1080u, 868, 434},
    wrapper_shape_case_t {2340u, 1080u, 938, 434},
    wrapper_shape_case_t {2400u, 1080u, 966, 434},
    wrapper_shape_case_t {2424u, 1080u, 980, 434},
    wrapper_shape_case_t {1536u, 2048u, 434, 574},
    wrapper_shape_case_t {1668u, 2388u, 434, 616},
    wrapper_shape_case_t {1640u, 2360u, 434, 630},
    wrapper_shape_case_t {1440u, 2160u, 434, 658},
    wrapper_shape_case_t {1200u, 1920u, 434, 700},
    wrapper_shape_case_t {1080u, 2160u, 434, 868},
    wrapper_shape_case_t {1080u, 2340u, 434, 938},
    wrapper_shape_case_t {1080u, 2400u, 434, 966},
    wrapper_shape_case_t {1080u, 2424u, 434, 980},
    wrapper_shape_case_t {1080u, 1080u, 434, 434},
  };
  static_assert(
    wrapper_shapes.size() == models::prod_zipdepth_convex2x::fixed_profile_shapes.size()
  );
  constexpr auto assets_dir = "assets";
  for (std::size_t shape_index = 0u; shape_index < wrapper_shapes.size(); ++shape_index) {
    const auto &shape = wrapper_shapes[shape_index];
    SCOPED_TRACE(
      std::to_string(shape.source_width) + 'x' + std::to_string(shape.source_height)
    );
    const std::vector<std::uint32_t> pixels(
      static_cast<std::size_t>(shape.source_width) * shape.source_height,
      0xff304050u
    );
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = shape.source_width;
    desc.Height = shape.source_height;
    desc.MipLevels = 1u;
    desc.ArraySize = 1u;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial {
      pixels.data(),
      shape.source_width * static_cast<UINT>(sizeof(std::uint32_t)),
      0u
    };
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> source;
    ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, &initial, &texture)));
    ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(
      texture.Get(), nullptr, &source
    )));

    {
      models::video_depth_estimator estimator {
        device,
        context,
        std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / assets_dir,
        config::video_t::sbs_t {},
        video::host_sbs_v2_depth_model(),
      };
      ASSERT_TRUE(estimator.is_valid());
      const auto frame_id = 0xace000u + shape_index;
      const auto submission = estimator.estimate_depth(
        source.Get(),
        models::input_color_space::srgb,
        frame_id
      );
      ASSERT_TRUE(submission.submission.inference_enqueued);
      EXPECT_FALSE(submission.submission.gpu_undecided_transaction_enqueued);
      const auto completed = estimator.finish_pending_depth_for_evaluation();
      ASSERT_TRUE(completed.observation.completed_frame_valid);
      EXPECT_EQ(completed.observation.completed_frame_id, frame_id);
      const auto high_shape = models::host_sbs_convex2x_field_shape({
        shape.dav2_width,
        shape.dav2_height,
      });
      ASSERT_TRUE(high_shape);
      EXPECT_EQ(completed.observation.raw_width, high_shape->width);
      EXPECT_EQ(completed.observation.raw_height, high_shape->height);
      EXPECT_EQ(completed.observation.field_width, high_shape->width);
      EXPECT_EQ(completed.observation.field_height, high_shape->height);
      EXPECT_TRUE(completed.observation.field_content.full(*high_shape))
        << "Full-frame phone/tablet inference must not introduce tensor padding";
      EXPECT_TRUE(models::parallax_v2_result_is_authenticated(completed.observation));
      EXPECT_FALSE(completed.observation.gpu_undecided_completion);
      EXPECT_FALSE(estimator.has_terminal_failure());
    }
  }
}

// Opt-in, GPU-resident replay of a 24-frame 1080p BGRA capture. No encoder or headset.
TEST(TensorRtFocusGpuTest, JoinedDav2AndRvmAt90Hz) {
  const auto *path = std::getenv("APOLLO_FOCUS_BGRA");
  if (!path) GTEST_SKIP() << "Set APOLLO_FOCUS_BGRA to a 24-frame 1920x1080 BGRA sequence";
  using namespace std::chrono;
  using Clock = steady_clock;
  using Microsoft::WRL::ComPtr;
  // As in a stream. With the default clock the driver's short waits take a whole tick of 15.6 ms.
  const auto cpu_scheduling = platf::testing::acquire_presentation_cpu_scheduling_for_test();
  ASSERT_TRUE(cpu_scheduling);
  d3d11_device_release_fixture::device_release_t release;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)));
  release.watch(context.Get());
  constexpr UINT width = 1920, height = 1080;
  const auto assets = std::filesystem::path {SUNSHINE_TEST_BIN_DIR}.parent_path() / "assets";
  const auto shader = assets / "shaders/directx/sbs_focus_input_cs.hlsl";
  ComPtr<ID3DBlob> blob, errors;
  ASSERT_TRUE(SUCCEEDED(D3DCompileFromFile(shader.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
    "main_cs", "cs_5_0", 0, 0, &blob, &errors)));
  ComPtr<ID3D11ComputeShader> input;
  ASSERT_TRUE(SUCCEEDED(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(),
    nullptr, &input)));
  std::array<ComPtr<ID3D11ShaderResourceView>, 24> frames;
  std::ifstream file(path, std::ios::binary);
  std::vector<std::uint32_t> pixels(width * height);
  for (auto &frame : frames) {
    ASSERT_TRUE(file.read(reinterpret_cast<char *>(pixels.data()), pixels.size() * 4));
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data {pixels.data(), width * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)));
    ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &frame)));
  }
  config::video_t::sbs_t cfg {};
  models::video_depth_estimator estimator {
    device, context, assets, cfg, video::host_sbs_v2_depth_model(),
  };
  ASSERT_TRUE(estimator.is_valid());
  EXPECT_FALSE(estimator.set_focus_shader(input.Get()));
  ASSERT_TRUE(estimator.prepare_focus_model());
  EXPECT_FALSE(estimator.focus_available());
  ASSERT_TRUE(estimator.set_focus_shader(input.Get()));
  EXPECT_TRUE(estimator.focus_available());
  EXPECT_FALSE(estimator.set_focus_shader(input.Get()));
  ComPtr<ID3D11Query> fence;
  const D3D11_QUERY_DESC desc {D3D11_QUERY_EVENT, 0};
  ASSERT_TRUE(SUCCEEDED(device->CreateQuery(&desc, &fence)));
  std::uint64_t id = 0;
  constexpr UINT warm = 24, count = 240;
  constexpr auto period = nanoseconds(1000000000 / 90);
  for (bool on : {false, true, false}) {
    std::vector<double> samples;
    UINT missed = 0, text = 0;
    auto next = Clock::now();
    for (UINT i = 0; i < warm + count; ++i) {
      if (i == warm) next = Clock::now();
      // Short final spin avoids quantizing 90 Hz to the Windows sleep interval.
      std::this_thread::sleep_until(next - milliseconds(2));
      while (Clock::now() < next) YieldProcessor();
      const auto begin = Clock::now();
      next = begin + period;
      ASSERT_TRUE(estimator.can_accept_frame());
      const auto submitted = estimator.estimate_depth(
        frames[i % frames.size()].Get(), models::input_color_space::srgb, ++id, false, {},
        models::depth_optional_work_mode_e::ordinary, {}, 0, nullptr, on);
      ASSERT_TRUE(submitted.submission.inference_enqueued);
      const auto result = estimator.finish_pending_depth_for_evaluation();
      const auto &obs = result.observation;
      ASSERT_TRUE(obs.completed_frame_valid);
      ASSERT_EQ(obs.completed_frame_id, id);
      ASSERT_EQ(obs.focus_coefficients.Get() != nullptr, on);
      if (on) {
        ASSERT_EQ(obs.focus_width, 640u);
        ASSERT_EQ(obs.focus_height, 360u);
      }
      context->End(fence.Get());
      context->Flush();
      HRESULT hr;
      do {
        hr = context->GetData(fence.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
      } while (hr == S_FALSE && Clock::now() < begin + seconds(2));
      ASSERT_EQ(hr, S_OK);
      const auto elapsed = Clock::now() - begin;
      (void) estimator.poll_publication_receipts();
      if (i >= warm) {
        samples.push_back(duration<double, std::milli>(elapsed).count());
        missed += elapsed > period;
        text += submitted.submission.text_mask_inference_enqueued;
      }
    }
    std::sort(samples.begin(), samples.end());
    std::printf("Focus90 enabled=%d n=%u text=%u p50=%.3f p95=%.3f p99=%.3f max=%.3f missed=%u\n",
      on, count, text, samples[count / 2], samples[count * 95 / 100], samples[count * 99 / 100],
      samples.back(), missed);
    EXPECT_LT(samples[count * 95 / 100], 1000.0 / 90.0);
  }

  // Outside the timed region, read back a real completion. An off submission
  // must clear all recurrent states when the same source is reactivated.
  auto read_first = [&](unsigned frame, std::vector<float> &coefficients) {
    for (bool enabled : {false, true}) {
      ASSERT_TRUE(estimator.can_accept_frame());
      const auto submitted = estimator.estimate_depth(
        frames[frame].Get(), models::input_color_space::srgb, ++id, false, {},
        models::depth_optional_work_mode_e::ordinary, {}, 0, nullptr, enabled);
      ASSERT_TRUE(submitted.submission.inference_enqueued);
      const auto result = estimator.finish_pending_depth_for_evaluation();
      const auto &obs = result.observation;
      ASSERT_EQ(obs.completed_frame_id, id);
      ASSERT_EQ(!!obs.focus_coefficients, enabled);
      (void) estimator.poll_publication_receipts();
      if (!enabled) continue;
      ComPtr<ID3D11Resource> data;
      obs.focus_coefficients->GetResource(&data);
      ComPtr<ID3D11Buffer> buffer, staging;
      ASSERT_TRUE(SUCCEEDED(data.As(&buffer)));
      D3D11_BUFFER_DESC desc {};
      buffer->GetDesc(&desc);
      const size_t count = size_t(8) * obs.focus_width * obs.focus_height;
      ASSERT_GE(desc.ByteWidth, count * sizeof(float));
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = desc.BindFlags = desc.StructureByteStride = 0;
      ASSERT_TRUE(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)));
      context->CopyResource(staging.Get(), data.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      ASSERT_TRUE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
      const auto *first = static_cast<const float *>(mapped.pData);
      coefficients.assign(first, first + count);
      context->Unmap(staging.Get(), 0);
      EXPECT_TRUE(std::all_of(coefficients.begin(), coefficients.end(), [](float v) { return std::isfinite(v); }));
      EXPECT_TRUE(std::any_of(coefficients.begin(), coefficients.end(), [](float v) { return v != 0.f; }));
    }
  };
  // Alternate captures across the two CUDA streams. A delayed RVM result
  // must never be published as the following frame's coefficient bank.
  std::vector<float> first, other, replay;
  ASSERT_NO_FATAL_FAILURE(read_first(0, first));
  ASSERT_NO_FATAL_FAILURE(read_first(11, other));
  ASSERT_NO_FATAL_FAILURE(read_first(0, replay));
  EXPECT_TRUE(first == replay);
  ASSERT_NO_FATAL_FAILURE(read_first(11, replay));
  EXPECT_TRUE(other == replay);

  // Reuse the same execution context across real browser shape and history transitions.
  for (const auto &[w, h] : std::array<std::pair<UINT, UINT>, 5> {{
         {1440, 1080}, {1080, 1080}, {600, 1067}, {1890, 810}, {1600, 900}
       }}) {
    const auto plan = models::plan_host_sbs_v2_adaptive_video_region({0, 0, w, h}, width, height);
    ASSERT_TRUE(plan) << w << "x" << h;
    const models::depth_input_region_t roi {
      .source_width = width, .source_height = height, .left = 0, .top = 0, .right = w, .bottom = h,
      .tensor_content = plan->tensor_content, .analysis_generation = id + 1,
      .authority = models::depth_analysis_authority_e::chromium_video,
    };
    const auto start = Clock::now();
    while (!estimator.can_accept_frame() && Clock::now() < start + seconds(2)) std::this_thread::yield();
    const auto submitted = estimator.estimate_depth(
      frames[0].Get(), models::input_color_space::srgb, ++id, false, roi,
      models::depth_optional_work_mode_e::ordinary, {}, 0, nullptr, true);
    ASSERT_TRUE(submitted.submission.inference_enqueued);
    const auto result = estimator.finish_pending_depth_for_evaluation();
    const auto &obs = result.observation;
    ASSERT_EQ(obs.completed_frame_id, id);
    ASSERT_TRUE(obs.focus_coefficients);
    ASSERT_EQ(obs.focus_width, std::lround(640.0 * w / std::max(w, h)));
    ASSERT_EQ(obs.focus_height, std::lround(640.0 * h / std::max(w, h)));
    (void) estimator.poll_publication_receipts();
  }
}
