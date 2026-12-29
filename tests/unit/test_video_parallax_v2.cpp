/**
 * @file tests/unit/test_video_parallax_v2.cpp
 * @brief The Parallax V2 coordinate contract and renderer authority, and the GPU trace contract.
 */
#include "test_video_support.h"

#include <src/host_sbs/eye_field.h>

TEST(ParallaxV2ContractTest, LiveModelResolverPinsAuthenticatedProductionIdentity) {
  namespace v2 = models::depth_coordinate_v2;
  ASSERT_EQ(v2::model_calibrations.size(), 1u);
  const auto &production = v2::model_calibrations.front();

  const auto live = video::host_sbs_v2_depth_model();
  EXPECT_EQ(live.name, production.depth_model);
  EXPECT_EQ(live.url, production.depth_model_url);
}

TEST(ParallaxV2ContractTest, OnlyACompleteStateRecordIsValid) {
  namespace v2 = models::depth_coordinate_v2;
  const auto state = host_sbs_test::depth_state({4.5f, 1.0f}, 0x1'0000'0002u, 1.25f);
  ASSERT_TRUE(v2::state_words_are_valid(state));
  EXPECT_TRUE(v2::state_is_authorised(state));
  EXPECT_EQ(v2::state_clock(state), 0x1'0000'0002u);

  // A record without a depth is well formed: the renderer shows the picture flat.
  v2::state_words_t empty {};
  EXPECT_FALSE(v2::state_words_are_valid(empty));
  empty[v2::state_tag] = v2::contract_tag;
  EXPECT_TRUE(v2::state_words_are_valid(empty));
  EXPECT_FALSE(v2::state_is_authorised(empty));

  for (const auto index : {v2::state_tag, v2::state_authorised}) {
    auto corrupt = state;
    corrupt[index] ^= 1u;
    EXPECT_FALSE(v2::state_words_are_valid(corrupt)) << "state word " << index;
  }
  for (std::size_t index = v2::state_far_end; index < state.size(); ++index) {
    for (const float value : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
      auto corrupt = state;
      corrupt[index] = std::bit_cast<std::uint32_t>(value);
      EXPECT_FALSE(v2::state_words_are_valid(corrupt)) << "state word " << index;
    }
  }
  const auto rejects = [&state](const std::size_t index, const float value) {
    auto wrong = state;
    wrong[index] = std::bit_cast<std::uint32_t>(value);
    EXPECT_FALSE(v2::state_words_are_valid(wrong)) << "state word " << index << " = " << value;
  };
  rejects(v2::state_scale, 0.0f);
  rejects(v2::state_in_front, -0.1f);
  rejects(v2::state_in_front, 11.1f);  // more than 12 % together with 1 % behind
  rejects(v2::state_behind, 3.2f);
  rejects(v2::state_window, 0.9f);
  rejects(v2::state_window, 1.6f);
  EXPECT_FALSE(v2::state_words_are_valid(host_sbs_test::depth_state({}, 0u)));
}

TEST(ParallaxV2ContractTest, ShaderProvenanceFailsClosed) {
  namespace v2 = models::depth_coordinate_v2;
  models::parallax_v2_shader_provenance_t identity {
    .source_closure_schema = v2::shader_source_closure_schema,
    .source_compile_flags = v2::shader_source_compile_flags,
    .source_macro_count = v2::shader_source_macro_count,
    .source_closure_sha256 = std::string {v2::shader_source_closure_sha256},
  };
  EXPECT_TRUE(models::parallax_v2_shader_provenance_matches_current_contract(identity));
  ++identity.source_closure_schema;
  EXPECT_FALSE(models::parallax_v2_shader_provenance_matches_current_contract(identity));
  identity.source_closure_schema = v2::shader_source_closure_schema;
  ++identity.source_compile_flags;
  EXPECT_FALSE(models::parallax_v2_shader_provenance_matches_current_contract(identity));
  identity.source_compile_flags = v2::shader_source_compile_flags;
  ++identity.source_macro_count;
  EXPECT_FALSE(models::parallax_v2_shader_provenance_matches_current_contract(identity));
  identity.source_macro_count = v2::shader_source_macro_count;
  identity.source_closure_sha256.assign(64u, '0');
  EXPECT_FALSE(models::parallax_v2_shader_provenance_matches_current_contract(identity));
}

TEST(ParallaxV2RendererTest, AuthenticationLatchesV2OrLiveFlat) {
  using models::host_sbs_renderer_e;
  using models::latch_host_sbs_renderer;

  EXPECT_EQ(
    latch_host_sbs_renderer(host_sbs_renderer_e::awaiting_v2, true),
    host_sbs_renderer_e::parallax_v2
  );
  EXPECT_EQ(
    latch_host_sbs_renderer(host_sbs_renderer_e::awaiting_v2, false),
    host_sbs_renderer_e::failed_flat
  );
  // Once chosen, no later frame can change geometry authority.
  EXPECT_EQ(
    latch_host_sbs_renderer(host_sbs_renderer_e::parallax_v2, false),
    host_sbs_renderer_e::parallax_v2
  );
  EXPECT_EQ(
    latch_host_sbs_renderer(host_sbs_renderer_e::failed_flat, true),
    host_sbs_renderer_e::failed_flat
  );

  EXPECT_TRUE(models::host_sbs_renderer_uses_depth_pipeline(host_sbs_renderer_e::awaiting_v2));
  EXPECT_TRUE(models::host_sbs_renderer_uses_depth_pipeline(host_sbs_renderer_e::parallax_v2));
  EXPECT_FALSE(models::host_sbs_renderer_uses_depth_pipeline(host_sbs_renderer_e::failed_flat));
  EXPECT_TRUE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2, false, true, true
  ));
  EXPECT_FALSE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::failed_flat, false, true, true
  ));
  EXPECT_FALSE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2, true, true, true
  ));
  EXPECT_FALSE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2, false, true, false
  ));
  EXPECT_TRUE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2,
    false,
    true,
    true,
    models::host_sbs_v2_max_matched_repeat_age
  ));
  EXPECT_FALSE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2,
    false,
    true,
    true,
    models::host_sbs_v2_max_matched_repeat_age + std::chrono::milliseconds(1)
  ));
  EXPECT_TRUE(models::host_sbs_matched_completion_is_current(true, models::host_sbs_v2_max_matched_repeat_age + std::chrono::hours(1)));
  EXPECT_FALSE(models::host_sbs_matched_completion_is_current(false, models::host_sbs_v2_max_matched_repeat_age + std::chrono::milliseconds(1)));
  EXPECT_TRUE(models::host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2,
    false,
    true,
    true,
    models::host_sbs_v2_max_matched_repeat_age + std::chrono::hours(1),
    true
  ));
  EXPECT_TRUE(models::host_sbs_packed_output_can_enter_presentation_cache(true, true));
  EXPECT_FALSE(models::host_sbs_packed_output_can_enter_presentation_cache(false, true));
  EXPECT_FALSE(models::host_sbs_packed_output_can_enter_presentation_cache(true, false));
  EXPECT_EQ(
    models::fail_host_sbs_renderer_flat(host_sbs_renderer_e::parallax_v2),
    host_sbs_renderer_e::failed_flat
  );
  EXPECT_EQ(
    models::fail_host_sbs_renderer_flat(host_sbs_renderer_e::awaiting_v2),
    host_sbs_renderer_e::failed_flat
  );
  EXPECT_EQ(
    models::fail_host_sbs_renderer_flat(host_sbs_renderer_e::failed_flat),
    host_sbs_renderer_e::failed_flat
  );
}

TEST(ParallaxV2RendererTest, OpaqueRenderedHitBridgesOnePendingTimeout) {
  using models::host_sbs_packed_output_can_enter_presentation_cache;
  using models::host_sbs_renderer_e;
  using models::host_sbs_should_repeat_packed_presentation;

  // Deterministic scheduler sequence: a completed authenticated opaque draw seeds only its
  // self-contained packed pixels, then a later pending unit misses the bounded render poll.
  const bool packed_after_opaque_hit =
    host_sbs_packed_output_can_enter_presentation_cache(true, true);
  ASSERT_TRUE(packed_after_opaque_hit);
  EXPECT_TRUE(host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2,
    false,
    packed_after_opaque_hit,
    true,
    std::chrono::milliseconds {1}
  ));

  // A route/domain reset revokes presentation continuity, and a changed source remains bounded by
  // the existing 250 ms age. Static source wiring below proves no semantic lineage is admitted.
  EXPECT_FALSE(host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2,
    false,
    packed_after_opaque_hit,
    false,
    std::chrono::milliseconds {1}
  ));
  EXPECT_FALSE(host_sbs_should_repeat_packed_presentation(
    host_sbs_renderer_e::parallax_v2,
    false,
    packed_after_opaque_hit,
    true,
    models::host_sbs_v2_max_matched_repeat_age + std::chrono::milliseconds {1}
  ));
}

TEST(ParallaxV2RendererTest, ProtectedFullSourcePackedPixelsRequireCurrentWindowRoute) {
  const models::host_subtitle_context::presentation_authority_t protected_fullscreen {5u, 5u, 7u, false};
  const models::host_subtitle_context::presentation_authority_t current_modal {0u, 0u, 8u, true};
  // An unchanged source bypasses the usual repeat age, but cannot preserve a pre-move
  // positioned subtitle composite while its semantic owner remains the same.
  for (const auto positioned_output : {false, true}) {
    EXPECT_EQ(models::host_sbs_should_repeat_packed_presentation(
      models::host_sbs_renderer_e::parallax_v2, false, true,
      protected_fullscreen.permits_packed_repeat(current_modal, positioned_output),
      std::chrono::hours {1}, true), !positioned_output);
  }
}

TEST(ParallaxV2RendererTest, SubtitleEligibilityRestrictsDumpToEligibleVideoContexts) {
  using models::depth_optional_work_allows_gpu_undecided;
  using models::depth_optional_work_mode_e;
  using models::depth_optional_work_suppresses_subtitle;
  using models::select_depth_optional_work_mode;
  EXPECT_EQ(select_depth_optional_work_mode(), depth_optional_work_mode_e::ordinary);
  EXPECT_EQ(select_depth_optional_work_mode(true, false), depth_optional_work_mode_e::suppress_subtitle);
  // An explicit diagnostic snapshot remains a complete exact-frame observation.
  EXPECT_EQ(select_depth_optional_work_mode(true, true), depth_optional_work_mode_e::ordinary);
  for (const bool moving : {false, true}) {
    for (const bool dumping : {false, true}) {
      EXPECT_EQ(select_depth_optional_work_mode(moving, dumping, false),
        depth_optional_work_mode_e::disable_subtitle);
    }
  }
  EXPECT_TRUE(depth_optional_work_allows_gpu_undecided(depth_optional_work_mode_e::ordinary));
  EXPECT_FALSE(depth_optional_work_allows_gpu_undecided(depth_optional_work_mode_e::suppress_subtitle));
  EXPECT_FALSE(depth_optional_work_allows_gpu_undecided(depth_optional_work_mode_e::disable_subtitle));
  EXPECT_FALSE(depth_optional_work_suppresses_subtitle(depth_optional_work_mode_e::ordinary));
  EXPECT_TRUE(depth_optional_work_suppresses_subtitle(depth_optional_work_mode_e::suppress_subtitle));
  EXPECT_TRUE(depth_optional_work_suppresses_subtitle(depth_optional_work_mode_e::disable_subtitle));
}

TEST(ParallaxV2RendererTest, OptionalTextMaskWrapperTopologyDoesNotTrackPerFrameWorkMode) {
  using models::conditional_optional_child_policy_e;
  using models::conditional_optional_topology_selection_t;
  using models::select_conditional_optional_topology;

  // Once a superset is instantiated, an optional-unarmed or suppressed transaction retains it.
  EXPECT_EQ(
    select_conditional_optional_topology(
      true, true, false,
      conditional_optional_child_policy_e::retain_if_present
    ),
    (conditional_optional_topology_selection_t {
      .reuse_existing = true,
      .build_with_optional = false,
    })
  );
  // A depth-only wrapper is equally reusable while optional work remains unarmed.
  EXPECT_EQ(
    select_conditional_optional_topology(
      true, false, false,
      conditional_optional_child_policy_e::retain_if_present
    ),
    (conditional_optional_topology_selection_t {
      .reuse_existing = true,
      .build_with_optional = false,
    })
  );
  // A changed base signature may not instantiate a text mask graph from unmapped stale operands.
  EXPECT_EQ(
    select_conditional_optional_topology(
      false, true, false,
      conditional_optional_child_policy_e::retain_if_present
    ),
    (conditional_optional_topology_selection_t {
      .reuse_existing = false,
      .build_with_optional = false,
    })
  );
  // A mapped, validated text mask child upgrades depth-only and replaces a different text mask signature.
  EXPECT_TRUE(select_conditional_optional_topology(
    true, false, false,
    conditional_optional_child_policy_e::build_ready
  ).build_with_optional);
  EXPECT_FALSE(select_conditional_optional_topology(
    true, true, false,
    conditional_optional_child_policy_e::build_ready
  ).reuse_existing);
  EXPECT_TRUE(select_conditional_optional_topology(
    true, true, true,
    conditional_optional_child_policy_e::build_ready
  ).reuse_existing);
  // Permanent text mask loss removes a retained sibling exactly once.
  EXPECT_EQ(
    select_conditional_optional_topology(
      true, true, false,
      conditional_optional_child_policy_e::disabled
    ),
    (conditional_optional_topology_selection_t {
      .reuse_existing = false,
      .build_with_optional = false,
    })
  );
  EXPECT_TRUE(select_conditional_optional_topology(
    true, false, false,
    conditional_optional_child_policy_e::disabled
  ).reuse_existing);
}

TEST(ParallaxV2RendererTest, AuthenticationRejectsMissingOrTamperedIdentity) {
  using Microsoft::WRL::ComPtr;
  namespace v2 = models::depth_coordinate_v2;

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL feature_level {};
  constexpr D3D_FEATURE_LEVEL requested_levels[] {D3D_FEATURE_LEVEL_11_0};
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
    nullptr,
    D3D_DRIVER_TYPE_WARP,
    nullptr,
    0,
    requested_levels,
    static_cast<UINT>(std::size(requested_levels)),
    D3D11_SDK_VERSION,
    &device,
    &feature_level,
    &context
  )));

  D3D11_TEXTURE2D_DESC desc {};
  desc.Width = 1;
  desc.Height = 1;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> view;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)));

  const auto create_r32_float_view = [&device](const UINT width, const UINT height) {
    D3D11_TEXTURE2D_DESC field_desc {};
    field_desc.Width = width;
    field_desc.Height = height;
    field_desc.MipLevels = 1;
    field_desc.ArraySize = 1;
    field_desc.Format = DXGI_FORMAT_R32_FLOAT;
    field_desc.SampleDesc.Count = 1;
    field_desc.Usage = D3D11_USAGE_DEFAULT;
    field_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> field_texture;
    ComPtr<ID3D11ShaderResourceView> created_view;
    EXPECT_TRUE(SUCCEEDED(device->CreateTexture2D(&field_desc, nullptr, &field_texture)));
    if (field_texture) {
      EXPECT_TRUE(SUCCEEDED(device->CreateShaderResourceView(field_texture.Get(), nullptr, &created_view)));
    }
    return created_view;
  };
  // Base with the two fields that the renderer looks a picture up through. The rows cover the
  // picture itself, which is smaller than the field where a video window is padded.
  const auto create_field = [&create_r32_float_view](const UINT width, const UINT height, models::depth_tensor_content_rect_t picture = {}) {
    auto base = create_r32_float_view(width, height);
    if (!picture.width()) {
      picture = {0u, 0u, width, height};
    }
    EXPECT_TRUE(models::host_sbs_eye_field::attach(
      base.Get(),
      create_r32_float_view(width, height * 2u).Get(),
      create_r32_float_view((picture.width() + 3u) / 4u, (picture.height() + 3u) / 4u).Get()
    ));
    return base;
  };

  const auto &calibration = v2::model_calibrations.front();
  models::depth_observation_views_t result;
  result.v2_base_final_parallax = create_field(770u, 434u);
  result.v2_state = view;
  result.text_identity = view;
  result.raw_model_provenance =
    std::make_shared<const models::raw_model_provenance_t>(
      models::raw_model_provenance_t {
        .depth_model = std::string {calibration.depth_model},
        .depth_model_url = std::string {calibration.depth_model_url},
        .onnx_sha256 = std::string {calibration.onnx_sha256},
        .preprocess_profile = std::string {calibration.preprocess.profile},
        .preprocess_source_closure_sha256 =
          std::string {calibration.preprocess.source_closure_sha256},
      }
    );
  result.parallax_v2_shader_provenance =
    std::make_shared<const models::parallax_v2_shader_provenance_t>(
      models::parallax_v2_shader_provenance_t {
        .source_closure_schema = v2::shader_source_closure_schema,
        .source_compile_flags = v2::shader_source_compile_flags,
        .source_macro_count = v2::shader_source_macro_count,
        .source_closure_sha256 = std::string {v2::shader_source_closure_sha256},
      }
    );
  result.raw_width = 770;
  result.raw_height = 434;
  result.field_width = 770;
  result.field_height = 434;
  result.field_content = {0u, 0u, 770u, 434u};
  result.completed_frame_valid = true;
  result.completed_frame_id = 1;
  result.parallax_v2_producer_active = true;
  result.depth_setting = {4.5f, 1.0f};
  result.input_region = {
    .source_width = 1920u,
    .source_height = 1080u,
    .left = 0u,
    .top = 0u,
    .right = 1920u,
    .bottom = 1080u,
    .tensor_content = {0u, 0u, 770u, 434u},
  };
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(result))
    << "a coarse DAV2 result without the required composite is no production authority";
  EXPECT_TRUE(models::subtitle_evidence_is_exact_frame(result));

  using namespace models::prod_zipdepth_convex2x;
  auto composite_identity = models::composite_depth_runtime_provenance_t {
    .model = std::string {logical_model},
    .onnx_sha256 = std::string {fused_onnx_sha256},
    .embedded_dav2_onnx_sha256 = std::string {dav2_onnx_sha256},
    .zipdepth_checkpoint_sha256 = std::string {zipdepth_checkpoint_sha256},
    .guidance_preprocess_source_closure_sha256 =
      std::string {calibration.preprocess.source_closure_sha256},
    .engine_recipe = std::string {engine_recipe},
    .engine_artifact = std::string {logical_model} + "." +
                       std::string {engine_recipe} +
                       ".cache-" + std::string(64u, 'a') + ".engine",
    .active_engine_manifest =
      std::string {logical_model} + ".active-engine.json",
  };
  auto fused_result = result;
  fused_result.composite_depth_runtime_provenance =
    std::make_shared<const models::composite_depth_runtime_provenance_t>(
      composite_identity
    );
  fused_result.guidance_width = 1540;
  fused_result.guidance_height = 868;
  fused_result.refined_width = 1540;
  fused_result.refined_height = 868;

  auto refined_result = fused_result;
  refined_result.v2_base_final_parallax = create_field(1540u, 868u);
  refined_result.raw_width = 1540;
  refined_result.raw_height = 868;
  refined_result.field_width = 1540;
  refined_result.field_height = 868;
  refined_result.field_content = {0u, 0u, 1540u, 868u};
  refined_result.input_region.tensor_content = {0u, 0u, 1540u, 868u};
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(refined_result));

  {
    models::host_sbs_observation_handoff::observation_handoff_t selection;
    selection.select({.observation = refined_result});
    ASSERT_TRUE(selection.authenticate_structure());
    ASSERT_TRUE(selection.accept_submission({.submission = {.inference_enqueued = true}}, true));
    EXPECT_TRUE(selection.has_authenticated_structure());

    models::host_sbs_observation_handoff::observation_handoff_t retained;
    retained.select_retained(selection);
    EXPECT_TRUE(retained.has_authenticated_structure());
    EXPECT_FALSE(retained.step().submission.inference_enqueued);

    // A substituted view with the same numeric frame/publication identity is a new selection.
    auto wrong_view = refined_result;
    wrong_view.v2_base_final_parallax = create_r32_float_view(1540u, 868u);
    EXPECT_FALSE(selection.accept_submission({.observation = std::move(wrong_view)}, true));
    EXPECT_FALSE(selection.has_authenticated_structure());
    EXPECT_FALSE(selection.authenticate_structure());
    EXPECT_TRUE(retained.authenticate_structure());

    selection.select({.observation = refined_result});
    EXPECT_FALSE(selection.has_authenticated_structure());
    EXPECT_TRUE(selection.authenticate_structure());
    selection.select_retained(retained);
    EXPECT_TRUE(selection.has_authenticated_structure());
    selection.reset();
    EXPECT_FALSE(selection.authenticate_structure());
  }

  const models::depth_source_rect_t video_rect {100u, 80u, 1460u, 980u};
  const auto coarse_video_plan = models::plan_host_sbs_v2_adaptive_video_region(
    video_rect, 1920u, 1080u
  );
  ASSERT_TRUE(coarse_video_plan);
  ASSERT_EQ(coarse_video_plan->tensor_shape, (models::depth_tensor_shape_t {658, 434}));
  const auto high_video_content = models::host_sbs_convex2x_content_rect(
    coarse_video_plan->tensor_content, coarse_video_plan->tensor_shape
  );
  ASSERT_TRUE(high_video_content);
  auto refined_video_region = refined_result;
  refined_video_region.v2_base_final_parallax = create_field(1316u, 868u, *high_video_content);
  refined_video_region.raw_width = 1316;
  refined_video_region.field_width = 1316;
  refined_video_region.guidance_width = 1316;
  refined_video_region.refined_width = 1316;
  refined_video_region.input_region = {
    .source_width = 1920u,
    .source_height = 1080u,
    .left = video_rect.left,
    .top = video_rect.top,
    .right = video_rect.right,
    .bottom = video_rect.bottom,
    .tensor_content = *high_video_content,
    .analysis_generation = 7u,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  refined_video_region.field_content = *high_video_content;
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(refined_video_region));
  ASSERT_GT(high_video_content->left, 0u);
  auto rows_of_the_padding = refined_video_region;
  rows_of_the_padding.v2_base_final_parallax = create_field(1316u, 868u);
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(rows_of_the_padding));

  // An internally consistent old capture-sized ROI is still the wrong profile for this window.
  const auto capture_plan = models::plan_host_sbs_v2_video_region(video_rect, 1920u, 1080u, {770, 434});
  ASSERT_TRUE(capture_plan);
  const auto capture_content = models::host_sbs_convex2x_content_rect(
    capture_plan->tensor_content, capture_plan->tensor_shape
  );
  ASSERT_TRUE(capture_content);
  auto stale_capture_profile = refined_result;
  stale_capture_profile.input_region = refined_video_region.input_region;
  stale_capture_profile.input_region.tensor_content = *capture_content;
  stale_capture_profile.field_content = *capture_content;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(stale_capture_profile));

  auto coarse_content_on_high_grid = refined_video_region;
  coarse_content_on_high_grid.input_region.tensor_content =
    coarse_video_plan->tensor_content;
  coarse_content_on_high_grid.field_content = coarse_video_plan->tensor_content;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(coarse_content_on_high_grid));

  auto fused_portrait_fallback = fused_result;
  fused_portrait_fallback.v2_base_final_parallax = create_field(868u, 1540u);
  fused_portrait_fallback.raw_width = 868;
  fused_portrait_fallback.raw_height = 1540;
  fused_portrait_fallback.field_width = 868;
  fused_portrait_fallback.field_height = 1540;
  fused_portrait_fallback.guidance_width = 868;
  fused_portrait_fallback.guidance_height = 1540;
  fused_portrait_fallback.refined_width = 868;
  fused_portrait_fallback.refined_height = 1540;
  fused_portrait_fallback.field_content = {0u, 0u, 868u, 1540u};
  fused_portrait_fallback.input_region = {
    .source_width = 1080u,
    .source_height = 1920u,
    .left = 0u,
    .top = 0u,
    .right = 1080u,
    .bottom = 1920u,
    .tensor_content = {0u, 0u, 868u, 1540u},
  };
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(fused_portrait_fallback));

  const auto expect_rejected_composite = [&](const auto &mutate) {
    auto tampered_identity = composite_identity;
    mutate(tampered_identity);
    auto tampered_result = refined_result;
    tampered_result.composite_depth_runtime_provenance =
      std::make_shared<const models::composite_depth_runtime_provenance_t>(
        std::move(tampered_identity)
      );
    EXPECT_FALSE(models::parallax_v2_result_is_authenticated(tampered_result));
  };
  expect_rejected_composite([](auto &identity) { identity.model += "-wrong"; });
  // Change the first digit whatever it is: a fixed replacement is no tampering when the frozen
  // hash happens to start with that digit.
  const auto change_first_digit = [](std::string &digest) {
    digest[0] = digest[0] == '0' ? '1' : '0';
  };
  expect_rejected_composite([&](auto &identity) { change_first_digit(identity.onnx_sha256); });
  expect_rejected_composite([&](auto &identity) {
    change_first_digit(identity.embedded_dav2_onnx_sha256);
  });
  expect_rejected_composite([&](auto &identity) {
    change_first_digit(identity.zipdepth_checkpoint_sha256);
  });
  expect_rejected_composite([&](auto &identity) {
    change_first_digit(identity.guidance_preprocess_source_closure_sha256);
  });
  expect_rejected_composite([](auto &identity) { identity.engine_recipe += "-wrong"; });
  expect_rejected_composite([](auto &identity) { identity.engine_artifact += ".wrong"; });
  expect_rejected_composite([](auto &identity) {
    identity.active_engine_manifest += ".wrong";
  });
  auto wrong_composite_shape = refined_result;
  wrong_composite_shape.refined_width -= 1;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_composite_shape));
  auto half_snapshot = refined_result;
  half_snapshot.guidance_model_input_snapshot = view;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(half_snapshot));
  auto aliased_snapshots = refined_result;
  aliased_snapshots.model_input_snapshot = view;
  aliased_snapshots.raw_model_depth_snapshot = view;
  aliased_snapshots.guidance_model_input_snapshot =
    aliased_snapshots.model_input_snapshot;
  aliased_snapshots.refined_model_depth_snapshot =
    aliased_snapshots.raw_model_depth_snapshot;
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(aliased_snapshots));
  auto duplicated_compatibility_snapshot = aliased_snapshots;
  duplicated_compatibility_snapshot.guidance_model_input_snapshot =
    refined_result.v2_base_final_parallax;
  EXPECT_FALSE(
    models::parallax_v2_result_is_authenticated(duplicated_compatibility_snapshot)
  );

  auto subtitle_suppressed = refined_result;
  subtitle_suppressed.subtitle_work_suppressed = true;
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(subtitle_suppressed));
  EXPECT_FALSE(models::subtitle_evidence_is_exact_frame(subtitle_suppressed));

  auto gpu_undecided = refined_result;
  gpu_undecided.gpu_undecided_completion = true;
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(gpu_undecided));
  EXPECT_FALSE(models::subtitle_evidence_is_exact_frame(gpu_undecided))
    << "the CPU cannot tell a device-decided root's own observation from a malformed root's held tuple before its receipt";

  // The scene's field is Base, and a result without it is rejected.
  auto missing_base = refined_result;
  EXPECT_EQ(missing_base.final_parallax(), missing_base.v2_base_final_parallax.Get());
  missing_base.v2_base_final_parallax.Reset();
  EXPECT_FALSE(missing_base.final_parallax());
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_base));

  // Without both of its companions the renderer has nothing to look the picture up through.
  auto base_without_companions = refined_result;
  base_without_companions.v2_base_final_parallax = create_r32_float_view(1540u, 868u);
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(base_without_companions));

  // Companions of another size belong to another Base.
  for (const auto &[eyes_height, rows_width] : {std::pair {868u, 385u}, std::pair {1736u, 384u}}) {
    auto foreign_companions = refined_result;
    foreign_companions.v2_base_final_parallax = create_r32_float_view(1540u, 868u);
    ASSERT_TRUE(models::host_sbs_eye_field::attach(
      foreign_companions.v2_base_final_parallax.Get(),
      create_r32_float_view(1540u, eyes_height).Get(),
      create_r32_float_view(rows_width, 217u).Get()
    ));
    EXPECT_FALSE(models::parallax_v2_result_is_authenticated(foreign_companions));
  }

  auto wrong_field_extent = refined_result;
  wrong_field_extent.v2_base_final_parallax = create_field(770u, 434u);
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_field_extent));

  D3D11_TEXTURE2D_DESC wrong_format_desc {};
  wrong_format_desc.Width = 1540u;
  wrong_format_desc.Height = 868u;
  wrong_format_desc.MipLevels = 1u;
  wrong_format_desc.ArraySize = 1u;
  wrong_format_desc.Format = DXGI_FORMAT_R16_FLOAT;
  wrong_format_desc.SampleDesc.Count = 1u;
  wrong_format_desc.Usage = D3D11_USAGE_DEFAULT;
  wrong_format_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> wrong_format_texture;
  ComPtr<ID3D11ShaderResourceView> wrong_format_view;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(
    &wrong_format_desc, nullptr, &wrong_format_texture
  )));
  ASSERT_TRUE(SUCCEEDED(device->CreateShaderResourceView(
    wrong_format_texture.Get(), nullptr, &wrong_format_view
  )));
  auto wrong_field_format = refined_result;
  const auto companions = models::host_sbs_eye_field::companions(refined_result.v2_base_final_parallax.Get());
  ASSERT_TRUE(companions);
  ASSERT_TRUE(models::host_sbs_eye_field::attach(wrong_format_view.Get(), companions.eyes.Get(), companions.rows.Get()));
  wrong_field_format.v2_base_final_parallax = wrong_format_view;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_field_format));

  auto wrong_field_shape = refined_result;
  ++wrong_field_shape.field_width;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_field_shape));

  auto wrong_field_content = refined_result;
  --wrong_field_content.field_content.right;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_field_content));

  auto refined_without_composite = refined_result;
  refined_without_composite.composite_depth_runtime_provenance.reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(refined_without_composite));

  auto wrong_refined_field_shape = refined_result;
  --wrong_refined_field_shape.field_width;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_refined_field_shape));

  auto wrong_refined_field_content = refined_result;
  --wrong_refined_field_content.field_content.right;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_refined_field_content));

  auto split_grid_portrait = fused_portrait_fallback;
  split_grid_portrait.raw_width = 434;
  split_grid_portrait.raw_height = 770;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(split_grid_portrait));

  auto missing_input_region = refined_result;
  missing_input_region.input_region = {};
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_input_region));

  auto missing_resource = refined_result;
  missing_resource.v2_state.Reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_resource));

  auto missing_subtitle_state = refined_result;
  missing_subtitle_state.text_identity.Reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_subtitle_state));

  struct supported_shape_t {
    std::uint32_t source_width;
    std::uint32_t source_height;
    int depth_width;
    int depth_height;
  };

  const std::array supported_shapes {
    supported_shape_t {1920u, 1080u, 1540, 868},
    supported_shape_t {2560u, 1080u, 2044, 868},
    supported_shape_t {3440u, 1440u, 2072, 868},
    supported_shape_t {1080u, 1920u, 868, 1540},
    supported_shape_t {1080u, 2560u, 868, 2044},
    supported_shape_t {1440u, 3440u, 868, 2072},
    supported_shape_t {2048u, 1536u, 1148, 868},
    supported_shape_t {2388u, 1668u, 1232, 868},
    supported_shape_t {2360u, 1640u, 1260, 868},
    supported_shape_t {2160u, 1440u, 1316, 868},
    supported_shape_t {1920u, 1200u, 1400, 868},
    supported_shape_t {2160u, 1080u, 1736, 868},
    supported_shape_t {2340u, 1080u, 1876, 868},
    supported_shape_t {2400u, 1080u, 1932, 868},
    supported_shape_t {2424u, 1080u, 1960, 868},
    supported_shape_t {1536u, 2048u, 868, 1148},
    supported_shape_t {1668u, 2388u, 868, 1232},
    supported_shape_t {1640u, 2360u, 868, 1260},
    supported_shape_t {1440u, 2160u, 868, 1316},
    supported_shape_t {1200u, 1920u, 868, 1400},
    supported_shape_t {1080u, 2160u, 868, 1736},
    supported_shape_t {1080u, 2340u, 868, 1876},
    supported_shape_t {1080u, 2400u, 868, 1932},
    supported_shape_t {1080u, 2424u, 868, 1960},
    supported_shape_t {1080u, 1080u, 868, 868},
  };
  for (const auto &[source_width, source_height, width, height] : supported_shapes) {
    auto supported_shape = refined_result;
    supported_shape.v2_base_final_parallax = create_field(static_cast<UINT>(width), static_cast<UINT>(height));
    supported_shape.raw_width = width;
    supported_shape.raw_height = height;
    supported_shape.field_width = width;
    supported_shape.field_height = height;
    supported_shape.guidance_width = width;
    supported_shape.guidance_height = height;
    supported_shape.refined_width = width;
    supported_shape.refined_height = height;
    supported_shape.field_content = {
      0u, 0u,
      static_cast<std::uint32_t>(width),
      static_cast<std::uint32_t>(height),
    };
    supported_shape.input_region = {
      .source_width = source_width,
      .source_height = source_height,
      .left = 0u,
      .top = 0u,
      .right = source_width,
      .bottom = source_height,
      .tensor_content = {
        0u, 0u,
        static_cast<std::uint32_t>(width),
        static_cast<std::uint32_t>(height),
      },
    };
    EXPECT_TRUE(models::parallax_v2_result_is_authenticated(supported_shape))
      << width << 'x' << height;
  }

  auto video_region = refined_result;
  video_region.field_content = {0u, 0u, 1540u, 866u};
  video_region.input_region = {
    .source_width = 3840u,
    .source_height = 2160u,
    .left = 820u,
    .top = 510u,
    .right = 2471u,
    .bottom = 1439u,
    .tensor_content = {0u, 0u, 1540u, 866u},
    .analysis_generation = 7u,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(video_region));

  auto missing_video_identity = video_region;
  missing_video_identity.input_region.analysis_generation = 0u;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_video_identity));

  auto analysis_shape_mismatch = video_region;
  analysis_shape_mismatch.input_region.right -= 300u;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(analysis_shape_mismatch));

  auto partial_full_source = refined_result;
  partial_full_source.input_region.left = 1u;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(partial_full_source));

  auto wrong_shape = refined_result;
  wrong_shape.raw_width = 1008;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_shape));

  auto wrong_shader = refined_result;
  auto shader = *refined_result.parallax_v2_shader_provenance;
  shader.source_closure_sha256 = std::string(64u, '0');
  wrong_shader.parallax_v2_shader_provenance =
    std::make_shared<const models::parallax_v2_shader_provenance_t>(shader);
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_shader));

  auto wrong_setting = refined_result;
  wrong_setting.depth_setting = {11.5f, 1.0f};
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_setting));

  for (const float multiplier : {0.9f, 1.6f, std::numeric_limits<float>::quiet_NaN()}) {
    auto wrong_multiplier = refined_result;
    wrong_multiplier.window_multiplier = multiplier;
    EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_multiplier)) << multiplier;
  }
}

TEST(HostSbsGpuTraceContractTest, ProductionTraceWorkIsDiagnosticsOnly) {
  const auto source = read_video_depth_estimator_sources();
  ASSERT_FALSE(source.empty());
  EXPECT_NE(
    source.find("if (diagnostics_enabled) {\n        initialize_gpu_trace();\n      }"),
    std::string::npos
  ) << "normal production must not compile or allocate the diagnostic trace";
  const auto dispatch = source.find("void dispatch_pending_gpu_completion_trace()");
  ASSERT_NE(dispatch, std::string::npos);
  const auto dispatch_end = source.find("void update_throughput_stats()", dispatch);
  ASSERT_NE(dispatch_end, std::string::npos);
  const auto body = source.substr(dispatch, dispatch_end - dispatch);
  EXPECT_NE(body.find("if (!diagnostics_enabled)"), std::string::npos);
  EXPECT_NE(body.find("pending_gpu_trace_append = {};"), std::string::npos);
  EXPECT_LT(
    body.find("if (!diagnostics_enabled)"),
    body.find("context->CopyResource(")
  ) << "diagnostics-off must return before trace copy or dispatch work";
}

TEST(ParallaxV2ContractTest, DebugDumpUsesNonblockingGpuStagingBeforeCpuPublication) {
  const auto source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump.cpp"
  );
  const auto async_source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump_async.h"
  );
  const auto package_source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump_package.cpp"
  );
  const auto staging_source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump_staging.cpp"
  );
  ASSERT_FALSE(source.empty());
  ASSERT_FALSE(async_source.empty());
  ASSERT_FALSE(package_source.empty());
  ASSERT_FALSE(staging_source.empty());

  // The package writer and its stage helpers end its translation unit.
  const auto publisher = package_source.rfind(
    "dump_publish_result publish_captured_dump(const captured_dump_job &job)"
  );
  const auto poll = source.find("void dumper::poll_pending_readback(");
  const auto capture = source.find("bool dumper::maybe_dump(");
  ASSERT_NE(publisher, std::string::npos);
  ASSERT_NE(poll, std::string::npos);
  ASSERT_NE(capture, std::string::npos);
  ASSERT_LT(poll, capture);

  const auto publisher_body = package_source.substr(publisher);
  const auto poll_body = source.substr(poll, capture - poll);
  const auto capture_body = source.substr(capture);
  EXPECT_NE(publisher_body.find("write_color_preview("), std::string::npos);
  EXPECT_NE(publisher_body.find("models::file_sha256_hex("), std::string::npos);
  EXPECT_NE(
    publisher_body.find("std::filesystem::create_directories("),
    std::string::npos
  );
  EXPECT_EQ(publisher_body.find("read_texture(device"), std::string::npos);
  EXPECT_EQ(publisher_body.find("ID3D11DeviceContext"), std::string::npos);
  EXPECT_EQ(package_source.find("ID3D11DeviceContext"), std::string::npos);

  const auto enqueue = poll_body.find("worker_state->enqueue(");
  ASSERT_NE(enqueue, std::string::npos);
  EXPECT_NE(source.find("D3D11_ASYNC_GETDATA_DONOTFLUSH"), std::string::npos);
  EXPECT_NE(staging_source.find("D3D11_MAP_FLAG_DO_NOT_WAIT"), std::string::npos);
  EXPECT_NE(capture_body.find("stage_texture("), std::string::npos);
  EXPECT_NE(capture_body.find("stage_buffer("), std::string::npos);
  EXPECT_NE(capture_body.find("ctx->End(pending->completion.Get())"), std::string::npos);
  EXPECT_EQ(capture_body.find("ctx->Map("), std::string::npos);
  EXPECT_EQ(capture_body.find("GetData("), std::string::npos);
  EXPECT_EQ(poll_body.find("ctx->CopyResource("), std::string::npos);
  EXPECT_EQ(poll_body.find("write_png("), std::string::npos);
  EXPECT_EQ(
    poll_body.find("models::file_sha256_hex("),
    std::string::npos
  );
  EXPECT_EQ(
    poll_body.find("std::filesystem::create_directories("),
    std::string::npos
  );

  EXPECT_NE(async_source.find("std::jthread worker_;"), std::string::npos);
  EXPECT_NE(
    async_source.find("process_publication_queue()"),
    std::string::npos
  );
  EXPECT_NE(source.find("dumper::~dumper()"), std::string::npos);
  EXPECT_NE(source.find("async_.reset();"), std::string::npos);
  EXPECT_NE(
    capture_body.find("job.completed.source = nullptr;"),
    std::string::npos
  );
  EXPECT_NE(
    capture_body.find("detail::button_request_guard button_request"),
    std::string::npos
  );
  EXPECT_NE(
    poll_body.find("worker_state->record_publication_failure("),
    std::string::npos
  );
  EXPECT_NE(source.find("async_->cancel_retries(button_request_);"), std::string::npos);

  const auto header = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump.h"
  );
  ASSERT_FALSE(header.empty());
  EXPECT_NE(
    header.find("std::unique_ptr<detail::pending_gpu_capture> pending_gpu_capture_"),
    std::string::npos
  );
  EXPECT_NE(capture_body.find("pending_gpu_capture_ = std::move(pending)"), std::string::npos);
  EXPECT_NE(
    source.find("if (pending_gpu_capture_ || (async_ && async_->busy()))"),
    std::string::npos
  );
}

TEST(ParallaxV2ContractTest, DebugDumpStagingPreservesEventAndRequestOrdering) {
  const auto source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump.cpp"
  );
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  ASSERT_FALSE(source.empty());
  ASSERT_FALSE(display.empty());

  const auto prepare = source.find("bool dumper::prepare_requested_v2_frame(");
  const auto poll = source.find("void dumper::poll_pending_readback(");
  const auto submit = source.find("bool dumper::maybe_dump(");
  ASSERT_NE(prepare, std::string::npos);
  ASSERT_NE(poll, std::string::npos);
  ASSERT_NE(submit, std::string::npos);
  ASSERT_LT(prepare, poll);
  ASSERT_LT(poll, submit);

  const auto prepare_body = source.substr(prepare, poll - prepare);
  const auto poll_body = source.substr(poll, submit - poll);
  const auto submit_body = source.substr(submit);
  EXPECT_EQ(prepare_body.find("Map("), std::string::npos);
  EXPECT_EQ(prepare_body.find("GetData("), std::string::npos);
  EXPECT_EQ(submit_body.find("Map("), std::string::npos);
  EXPECT_EQ(submit_body.find("GetData("), std::string::npos);

  const auto get_data = poll_body.find("ctx->GetData(");
  const auto gpu_ready = poll_body.find("pending.gpu_ready = true");
  const auto collect = poll_body.find("collection_budget budget(poll_started)");
  ASSERT_NE(get_data, std::string::npos);
  ASSERT_NE(gpu_ready, std::string::npos);
  ASSERT_NE(collect, std::string::npos);
  EXPECT_LT(get_data, gpu_ready);
  EXPECT_LT(gpu_ready, collect);
  EXPECT_LT(get_data, collect);
  EXPECT_NE(
    poll_body.find("D3D11_ASYNC_GETDATA_DONOTFLUSH", get_data),
    std::string::npos
  );
  EXPECT_NE(
    poll_body.find("while (pending_gpu_capture_)"),
    std::string::npos
  );
  EXPECT_NE(
    poll_body.find("if (budget.exhausted())"),
    std::string::npos
  );
  const auto first_stage = submit_body.find("stage_texture(");
  const auto event_end = submit_body.find("ctx->End(pending->completion.Get())");
  const auto publish_pending = submit_body.find(
    "pending_gpu_capture_ = std::move(pending)"
  );
  ASSERT_NE(first_stage, std::string::npos);
  ASSERT_NE(event_end, std::string::npos);
  ASSERT_NE(publish_pending, std::string::npos);
  EXPECT_LT(first_stage, event_end);
  EXPECT_LT(event_end, publish_pending);

  const auto readback_poll = display.find("sbs_dumper.poll_pending_readback(");
  // The conversion samples the request after its readback poll. The step between conversions
  // only declines to run while a request is open.
  const auto request_poll = display.find("const bool snapshot_debug_inputs = sbs_dumper.snapshot_requested();");
  ASSERT_NE(readback_poll, std::string::npos);
  ASSERT_NE(request_poll, std::string::npos);
  EXPECT_LT(readback_poll, request_poll);
  EXPECT_NE(display.find("sbs_dumper.needs_conversion_poll()"), std::string::npos);
  EXPECT_NE(source.find("next_file_trigger_poll_"), std::string::npos);
  EXPECT_NE(source.find("std::filesystem::exists(dir_ / \"dump.trigger\""), std::string::npos);
}

TEST(ParallaxV2ContractTest, GpuTimerKeepsEveryNotReadyTimestampPending) {
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  ASSERT_FALSE(display.empty());

  // That a slot with a query not ready stays pending and is read later, and what a finished
  // slot reports, are run on a device in tests/unit/platform/test_sbs_gpu_timer_ring_gpu.cpp.
  // A run cannot see which flag a read passes or what a failed read would do, so those stay
  // read from the ring's text.
  const auto ring = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_gpu_timer_ring.h"
  );
  ASSERT_FALSE(ring.empty());
  const auto resolve = ring.find("void resolve(ID3D11DeviceContext *context, Sink &&sink)");
  const auto begin = ring.find("slot_t *begin(ID3D11DeviceContext *context", resolve);
  ASSERT_NE(resolve, std::string::npos);
  ASSERT_NE(begin, std::string::npos);
  const auto body = ring.substr(resolve, begin - resolve);

  EXPECT_EQ(body.find("SUCCEEDED(start_status)"), std::string::npos);
  EXPECT_EQ(body.find("matched_copy_end - start"), std::string::npos)
    << "The copy timer must not include prior completed-depth postprocess.";
  const auto not_ready = body.find("start_status == S_FALSE");
  const auto retire_failure = body.find("start_status != S_OK");
  const auto retire_slot = body.find("slot.pending = false", retire_failure);
  ASSERT_NE(not_ready, std::string::npos);
  ASSERT_NE(retire_failure, std::string::npos);
  ASSERT_NE(retire_slot, std::string::npos);
  EXPECT_LT(not_ready, retire_failure);
  EXPECT_LT(retire_failure, retire_slot);
  for (const auto *blocking : {"Flush(", "sleep_for"}) {
    EXPECT_EQ(body.find(blocking), std::string::npos) << blocking;
  }

  const auto count = [&body](const std::string_view text) {
    std::size_t found = 0;
    for (auto at = body.find(text); at != std::string::npos; at = body.find(text, at + 1u)) {
      ++found;
    }
    return found;
  };
  EXPECT_GT(count("GetData("), 0u);
  EXPECT_EQ(count("D3D11_ASYNC_GETDATA_DONOTFLUSH"), count("GetData("));

  const auto prepare_function = display.find("bool prepare_matched_frame(");
  const auto copy_start = display.find(
    "sbs_gpu_timers.mark_matched_copy_start(device_ctx.get(), gpu_timer);",
    prepare_function
  );
  const auto private_copy = display.find(
    "device_ctx->CopyResource(slot.texture.get(), source);",
    copy_start
  );
  const auto copy_end = display.find(
    "sbs_gpu_timers.mark_matched_copy_end(device_ctx.get(), gpu_timer, true);",
    private_copy
  );
  ASSERT_NE(prepare_function, std::string::npos);
  ASSERT_NE(copy_start, std::string::npos);
  ASSERT_NE(private_copy, std::string::npos);
  ASSERT_NE(copy_end, std::string::npos);
  EXPECT_LT(copy_start, private_copy);
  EXPECT_LT(private_copy, copy_end);

  EXPECT_NE(
    display.find(
      "const bool timing_has_sbs_composite = !repeat_matched_output;"
    ),
    std::string::npos
  );
  EXPECT_NE(
    display.find("sbs_gpu_timers.mark_warp_start(device_ctx.get(), gpu_timer, timing_has_sbs_composite);"),
    std::string::npos
  );
}

TEST(ParallaxV2ContractTest, DebugDumpAcceptsAdvertisedWindowsCaptureColorFormats) {
  // Staging admits the formats; the package names and previews them.
  const auto staging = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump_staging.cpp"
  );
  const auto package = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump_package.cpp"
  );
  ASSERT_FALSE(staging.empty());
  ASSERT_FALSE(package.empty());
  const auto dump = staging + package;
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  ASSERT_FALSE(dump.empty());
  ASSERT_FALSE(display.empty());

  for (const auto *format : {
         "DXGI_FORMAT_B8G8R8A8_UNORM",
         "DXGI_FORMAT_B8G8R8X8_UNORM",
         "DXGI_FORMAT_R8G8B8A8_UNORM",
         "DXGI_FORMAT_R16G16B16A16_FLOAT",
       }) {
    EXPECT_NE(display.find(format), std::string::npos) << format;
    EXPECT_NE(dump.find(format), std::string::npos) << format;
  }
  EXPECT_NE(
    dump.find("case DXGI_FORMAT_B8G8R8X8_UNORM:\n        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:"),
    std::string::npos
  );
  EXPECT_NE(
    dump.find(
      "case DXGI_FORMAT_B8G8R8X8_UNORM:\n          return \"DXGI_FORMAT_B8G8R8X8_UNORM\";"
    ),
    std::string::npos
  );
  EXPECT_NE(
    dump.find("case DXGI_FORMAT_B8G8R8X8_UNORM:\n            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:"),
    std::string::npos
  );
}
