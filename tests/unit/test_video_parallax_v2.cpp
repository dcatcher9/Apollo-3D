/**
 * @file tests/unit/test_video_parallax_v2.cpp
 * @brief The Parallax V2 coordinate contract and renderer authority, and the GPU trace contract.
 */
#include "test_video_support.h"

TEST(ParallaxV2ContractTest, LiveModelResolverPinsAuthenticatedProductionIdentity) {
  namespace v2 = models::depth_coordinate_v2;
  ASSERT_EQ(v2::model_calibrations.size(), 1u);
  const auto &production = v2::model_calibrations.front();

  const auto live = video::host_sbs_v2_depth_model();
  EXPECT_EQ(live.name, production.depth_model);
  EXPECT_EQ(live.url, production.depth_model_url);
}

TEST(ParallaxV2ContractTest, SerializedRendererStateFailsClosedOnAnyBrokenSeal) {
  namespace v2 = models::depth_coordinate_v2;
  const float raw_scale = v2::model_calibrations.front().raw_coordinate_scale;

  auto empty = v2::state_initial_words;
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(empty, raw_scale));

  auto initialized = empty;
  initialized[v2::center] = std::bit_cast<std::uint32_t>(0.25f);
  // Exercise the tightest valid divisor, including a seed at maximum strength.
  initialized[v2::inverse_scale] =
    std::bit_cast<std::uint32_t>(1.0f / (raw_scale * v2::host_floor_min_ratio));
  initialized[v2::calibration_revision] = 1u;
  initialized[v2::frame_valid] = std::bit_cast<std::uint32_t>(1.0f);
  initialized[v2::renderer_authorization_bits] = v2::contract_tag;
  host_sbs_test::seal_adaptive_camera(initialized);
  ASSERT_TRUE(v2::parallax_state_words_are_authenticated(initialized, raw_scale));

  for (const auto index : {
         v2::contract_tag_bits,
         v2::camera_center_integrity_bits,
         v2::renderer_authorization_bits,
         v2::joint_plane_mode_bits,
       }) {
    auto corrupt = initialized;
    corrupt[index] ^= 1u;
    EXPECT_FALSE(v2::parallax_state_words_are_authenticated(corrupt, raw_scale))
      << "state word " << index << " was not authenticated";
  }
  EXPECT_FALSE(v2::parallax_state_words_are_authenticated(initialized, raw_scale * 1.01f));
}

TEST(ParallaxV2ContractTest, AdaptiveStateBindsModeClockAndModelScaleFloor) {
  namespace v2 = models::depth_coordinate_v2;
  const float raw_scale = v2::model_calibrations.front().raw_coordinate_scale;
  auto state = v2::state_initial_words;
  const auto seal = [](v2::state_words_t &words) {
    words[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(words);
  };
  ASSERT_TRUE(v2::parallax_state_words_are_authenticated(state, raw_scale, v2::adaptive_policy_id));
  EXPECT_FALSE(v2::parallax_state_words_are_authenticated(state, raw_scale, 0u));
  state[v2::center] = std::bit_cast<std::uint32_t>(2.4f);
  state[v2::inverse_scale] = std::bit_cast<std::uint32_t>(1.0f / raw_scale);
  state[v2::calibration_revision] = 2u;
  state[v2::frame_valid] = std::bit_cast<std::uint32_t>(1.0f);
  state[v2::renderer_authorization_bits] = v2::contract_tag;
  state[v2::gain_last_observation_low] = 100000u;
  state[v2::gain_clock_armed] = 1u;
  state[v2::gain_seed_count] = 1u;
  state[v2::gain_target_zero] = state[v2::center];
  state[v2::gain_target_inverse_scale] = state[v2::inverse_scale];
  state[v2::gain_target_nearest] = std::bit_cast<std::uint32_t>(raw_scale);
  state[v2::gain_display_limit] = std::bit_cast<std::uint32_t>(v2::direct_container_limit);
  state[v2::gain_seed_first_low] = state[v2::gain_seed_last_low] = 100000u;
  state[v2::gain_seed_mean_nearest] = state[v2::gain_target_nearest];
  state[v2::gain_seed_mean_zero] = state[v2::center];
  seal(state);
  ASSERT_TRUE(v2::parallax_state_words_are_authenticated(state, raw_scale, 3u));
  for (const std::uint32_t mode : {0u, 1u, 2u, 4u}) {
    auto corrupt = state;
    corrupt[v2::joint_plane_mode_bits] = mode;
    seal(corrupt);
    EXPECT_FALSE(v2::parallax_state_words_are_authenticated(corrupt, raw_scale));
  }
  for (const float inverse : {0.0f, -1.0f, 1.0f,
         std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
    auto corrupt = state;
    corrupt[v2::inverse_scale] = std::bit_cast<std::uint32_t>(inverse);
    seal(corrupt);
    EXPECT_FALSE(v2::parallax_state_words_are_authenticated(corrupt, raw_scale));
  }
  for (std::size_t word = v2::gain_last_observation_low; word < state.size(); ++word) {
    auto corrupt = state;
    corrupt[word] ^= 1u;
    EXPECT_FALSE(v2::parallax_state_words_are_authenticated(corrupt, raw_scale)) << word;
  }
  // An unavailable observation retains the complete sealed camera but removes render authority.
  state[v2::frame_valid] = std::bit_cast<std::uint32_t>(0.0f);
  state[v2::renderer_authorization_bits] = 0u;
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(state, raw_scale, 3u));
  state[v2::center] = state[v2::inverse_scale] = 0u;
  std::fill(state.begin() + v2::gain_last_observation_low, state.end(), 0u);
  seal(state);
  EXPECT_TRUE(v2::parallax_state_words_are_authenticated(state, raw_scale, 3u));
}

TEST(ParallaxV2ContractTest, VerticalMotionRefreshesOnceWithoutChangingGain) {
  models::depth_coordinate_v2::live_pop_t pad {2.f};
  const auto gain = pad.gain();
  for (float y : {0.2f, 0.21f, 0.4f, -0.2f, 0.f}) {
    pad.request(2.f, y);
    EXPECT_TRUE(pad.admit_root());
    EXPECT_EQ(pad.adjustment(), y);
    EXPECT_EQ(pad.gain(), gain);
    EXPECT_FALSE(pad.admit_root());
  }
  pad.request(3.f, .81f);
  EXPECT_FALSE(pad.admit_root());
  pad.request(3.f, -.21f);
  EXPECT_FALSE(pad.admit_root());
  pad.request(3.f, -.12f);
  EXPECT_TRUE(pad.admit_root());
  EXPECT_EQ(pad.adjustment(), -.12f);
  EXPECT_EQ(pad.strength(), 3.f);
}

TEST(ParallaxV2ContractTest, AChangedStrengthStartsWithAnAdmittedRootAndAsksForItOnce) {
  namespace v2 = models::depth_coordinate_v2;
  v2::live_pop_t pop {1.75f};
  EXPECT_FLOAT_EQ(pop.strength(), 1.75f);
  EXPECT_FLOAT_EQ(pop.gain(), v2::requested_gain_for_config(1.75f));
  // The same strength again changes nothing, however often it is handed in.
  pop.request(1.75f);
  EXPECT_FALSE(pop.admit_root());

  // A new strength waits for a root: an observation that completes before one is admitted
  // still reports what its field was mapped with.
  pop.request(2.5f);
  EXPECT_FLOAT_EQ(pop.strength(), 1.75f);
  EXPECT_TRUE(pop.admit_root());
  EXPECT_FLOAT_EQ(pop.strength(), 2.5f);
  EXPECT_FLOAT_EQ(pop.gain(), v2::requested_gain_for_config(2.5f));
  EXPECT_TRUE(v2::parallax_runtime_constants_are_valid(v2::model_calibrations.front().raw_coordinate_scale, pop.strength(), pop.gain()));
  EXPECT_FALSE(pop.admit_root());

  // Only the last of several values handed in between two roots is taken.
  pop.request(1.5f);
  pop.request(2.0f);
  EXPECT_TRUE(pop.admit_root());
  EXPECT_FLOAT_EQ(pop.strength(), 2.0f);
  // Going back to the active strength before a root is admitted asks for nothing.
  pop.request(2.25f);
  pop.request(2.0f);
  EXPECT_FALSE(pop.admit_root());

  // A value no gain can be made from leaves the strength alone.
  for (const float invalid : {0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
    pop.request(invalid);
    EXPECT_FALSE(pop.admit_root()) << invalid;
    EXPECT_FLOAT_EQ(pop.strength(), 2.0f);
  }
}

TEST(ParallaxV2ContractTest, RuntimeConstantsAndShaderProvenanceFailClosed) {
  namespace v2 = models::depth_coordinate_v2;
  const float raw_scale = v2::model_calibrations.front().raw_coordinate_scale;
  constexpr float pop = 1.75f;
  const float gain = v2::requested_gain_for_config(pop);

  EXPECT_TRUE(v2::parallax_runtime_constants_are_valid(raw_scale, pop, gain));
  EXPECT_FALSE(v2::parallax_runtime_constants_are_valid(0.0f, pop, gain));
  EXPECT_FALSE(v2::parallax_runtime_constants_are_valid(raw_scale, 0.0f, 0.0f));
  EXPECT_FALSE(v2::parallax_runtime_constants_are_valid(raw_scale, -pop, gain));
  EXPECT_FALSE(v2::parallax_runtime_constants_are_valid(raw_scale, pop, gain * 2.0f));
  EXPECT_FALSE(v2::parallax_runtime_constants_are_valid(
    raw_scale,
    std::numeric_limits<float>::quiet_NaN(),
    gain
  ));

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

  const auto create_r32_float_view = [&device](
    const UINT width,
    const UINT height,
    ComPtr<ID3D11ShaderResourceView> &created_view
  ) {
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
    return SUCCEEDED(device->CreateTexture2D(
             &field_desc, nullptr, &field_texture
           )) &&
           SUCCEEDED(device->CreateShaderResourceView(
             field_texture.Get(), nullptr, &created_view
           ));
  };
  const auto create_field_views = [&create_r32_float_view](
    const UINT width,
    const UINT height,
    std::array<ComPtr<ID3D11ShaderResourceView>, 4u> &views
  ) {
    for (auto &field_view : views) {
      if (!create_r32_float_view(width, height, field_view)) {
        return false;
      }
    }
    return true;
  };

  // The candidate, the vertical majorant, the vertical share and Base, each its own texture.
  std::array<ComPtr<ID3D11ShaderResourceView>, 4u> coarse_field_views;
  ASSERT_TRUE(create_field_views(770u, 434u, coarse_field_views));

  const auto &calibration = v2::model_calibrations.front();
  models::depth_observation_views_t result;
  result.v2_candidate_parallax = coarse_field_views[0];
  result.v2_vertical_majorant = coarse_field_views[1];
  result.v2_vertical_conditioned = coarse_field_views[2];
  result.v2_base_final_parallax = coarse_field_views[3];
  result.v2_state = view;
  result.v2_frame_stats = view;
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
  result.parallax_v2_raw_coordinate_scale = calibration.raw_coordinate_scale;
  result.parallax_v2_requested_pop_strength = 2.0f;
  result.parallax_v2_requested_gain = v2::requested_gain_for_config(2.0f);
  result.input_region = {
    .source_width = 1920u,
    .source_height = 1080u,
    .left = 0u,
    .top = 0u,
    .right = 1920u,
    .bottom = 1080u,
    .tensor_content = {0u, 0u, 770u, 434u},
  };
  EXPECT_FALSE(result.v2_coordinate);
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(result))
    << "a coarse DAV2 result without the required composite is no longer production authority";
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

  std::array<ComPtr<ID3D11ShaderResourceView>, 4u> refined_field_views;
  ASSERT_TRUE(create_field_views(1540u, 868u, refined_field_views));
  auto refined_result = fused_result;
  refined_result.v2_candidate_parallax = refined_field_views[0];
  refined_result.v2_vertical_majorant = refined_field_views[1];
  refined_result.v2_vertical_conditioned = refined_field_views[2];
  refined_result.v2_base_final_parallax = refined_field_views[3];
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
    wrong_view.v2_base_final_parallax = refined_result.v2_vertical_conditioned;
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

  auto adaptive_result = refined_result;
  adaptive_result.parallax_v2_joint_plane_mode = 3u;
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(adaptive_result));
  for (const std::uint32_t mode : {0u, 1u, 2u, 4u, 0xffffffffu}) {
    auto unknown_mode = refined_result;
    unknown_mode.parallax_v2_joint_plane_mode = mode;
    EXPECT_FALSE(models::parallax_v2_result_is_authenticated(unknown_mode)) << mode;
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
  std::array<ComPtr<ID3D11ShaderResourceView>, 4u> video_field_views;
  ASSERT_TRUE(create_field_views(1316u, 868u, video_field_views));
  auto refined_video_region = refined_result;
  refined_video_region.v2_candidate_parallax = video_field_views[0];
  refined_video_region.v2_vertical_majorant = video_field_views[1];
  refined_video_region.v2_vertical_conditioned = video_field_views[2];
  refined_video_region.v2_base_final_parallax = video_field_views[3];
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
  for (const bool omitted : {false, true}) {
    for (unsigned present = 0u; present < 8u; ++present) {
      auto roi = refined_video_region;
      roi.base_diagnostics_omitted = omitted;
      if ((present & 1u) == 0u) {
        roi.v2_candidate_parallax.Reset();
      }
      if ((present & 2u) == 0u) {
        roi.v2_vertical_majorant.Reset();
      }
      if ((present & 4u) == 0u) {
        roi.v2_vertical_conditioned.Reset();
      }
      EXPECT_EQ(models::parallax_v2_result_is_authenticated(roi), present == (omitted ? 0u : 7u)) << "omitted=" << omitted << ", present=" << present;
    }
  }

  auto invalid_vertical_view = refined_video_region;
  invalid_vertical_view.v2_vertical_conditioned = video_field_views[3];
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(invalid_vertical_view));

  auto omitted_without_base = refined_video_region;
  omitted_without_base.base_diagnostics_omitted = true;
  omitted_without_base.v2_candidate_parallax.Reset();
  omitted_without_base.v2_vertical_majorant.Reset();
  omitted_without_base.v2_vertical_conditioned.Reset();
  omitted_without_base.v2_base_final_parallax.Reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(omitted_without_base));

  auto coarse_content_on_high_grid = refined_video_region;
  coarse_content_on_high_grid.input_region.tensor_content =
    coarse_video_plan->tensor_content;
  coarse_content_on_high_grid.field_content = coarse_video_plan->tensor_content;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(coarse_content_on_high_grid));

  std::array<ComPtr<ID3D11ShaderResourceView>, 4u> portrait_field_views;
  ASSERT_TRUE(create_field_views(868u, 1540u, portrait_field_views));
  auto fused_portrait_fallback = fused_result;
  fused_portrait_fallback.v2_candidate_parallax = portrait_field_views[0];
  fused_portrait_fallback.v2_vertical_majorant = portrait_field_views[1];
  fused_portrait_fallback.v2_vertical_conditioned = portrait_field_views[2];
  fused_portrait_fallback.v2_base_final_parallax = portrait_field_views[3];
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
    refined_field_views[0];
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

  auto wrong_field_extent = refined_result;
  wrong_field_extent.v2_candidate_parallax = view;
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
  wrong_field_format.v2_candidate_parallax = wrong_format_view;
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

  auto refined_field_uses_coarse_texture = refined_result;
  refined_field_uses_coarse_texture.v2_candidate_parallax = coarse_field_views[0];
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(refined_field_uses_coarse_texture));

  auto refined_field_aliases_stage = refined_result;
  refined_field_aliases_stage.v2_base_final_parallax =
    refined_field_aliases_stage.v2_vertical_conditioned;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(refined_field_aliases_stage));

  auto split_grid_portrait = fused_portrait_fallback;
  split_grid_portrait.raw_width = 434;
  split_grid_portrait.raw_height = 770;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(split_grid_portrait));

  auto missing_input_region = refined_result;
  missing_input_region.input_region = {};
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_input_region));

  auto dump_augmented = refined_result;
  ComPtr<ID3D11ShaderResourceView> coordinate_view;
  ASSERT_TRUE(create_r32_float_view(1540u, 868u, coordinate_view));
  dump_augmented.v2_coordinate = coordinate_view;
  EXPECT_TRUE(models::parallax_v2_result_is_authenticated(dump_augmented));

  auto coordinate_aliases_field = dump_augmented;
  coordinate_aliases_field.v2_coordinate = coordinate_aliases_field.v2_candidate_parallax;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(coordinate_aliases_field));

  auto wrong_coordinate_extent = dump_augmented;
  wrong_coordinate_extent.v2_coordinate = view;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_coordinate_extent));

  auto missing_resource = refined_result;
  missing_resource.v2_state.Reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_resource));

  auto missing_vertical_majorant = refined_result;
  missing_vertical_majorant.v2_vertical_majorant.Reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_vertical_majorant));

  auto missing_vertical_conditioned = refined_result;
  missing_vertical_conditioned.v2_vertical_conditioned.Reset();
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(missing_vertical_conditioned));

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
    std::array<ComPtr<ID3D11ShaderResourceView>, 4u> supported_field_views;
    ASSERT_TRUE(create_field_views(
      static_cast<UINT>(width),
      static_cast<UINT>(height),
      supported_field_views
    ));
    auto supported_shape = refined_result;
    supported_shape.v2_candidate_parallax = supported_field_views[0];
    supported_shape.v2_vertical_majorant = supported_field_views[1];
    supported_shape.v2_vertical_conditioned = supported_field_views[2];
    supported_shape.v2_base_final_parallax = supported_field_views[3];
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

  auto wrong_gain = refined_result;
  wrong_gain.parallax_v2_requested_gain *= 2.0f;
  EXPECT_FALSE(models::parallax_v2_result_is_authenticated(wrong_gain));
}

TEST(HostSbsGpuTraceContractTest, ProductionTraceWorkIsDiagnosticsOnly) {
  const auto source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/video_depth_estimator.cpp"
  );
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

  const auto resolve = display.find("void resolve_sbs_gpu_timers()");
  const auto begin = display.find("sbs_gpu_timer_slot_t *begin_sbs_gpu_timer()", resolve);
  ASSERT_NE(resolve, std::string::npos);
  ASSERT_NE(begin, std::string::npos);
  const auto body = display.substr(resolve, begin - resolve);

  EXPECT_NE(body.find("if (ready == S_FALSE)"), std::string::npos);
  EXPECT_NE(body.find("if (ready != S_OK)"), std::string::npos);
  EXPECT_NE(body.find("start_status == S_FALSE"), std::string::npos);
  EXPECT_NE(body.find("matched_copy_start_status == S_FALSE"), std::string::npos);
  EXPECT_NE(body.find("convert_status == S_FALSE"), std::string::npos);
  EXPECT_NE(body.find("start_status != S_OK"), std::string::npos);
  EXPECT_NE(body.find("matched_copy_start_status != S_OK"), std::string::npos);
  EXPECT_NE(body.find("convert_status != S_OK"), std::string::npos);
  EXPECT_EQ(body.find("SUCCEEDED(start_status)"), std::string::npos);
  EXPECT_NE(
    body.find("matched_copy_end - matched_copy_start"),
    std::string::npos
  );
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

  std::size_t nonflushing_queries = 0;
  for (std::size_t offset = 0;
       (offset = body.find("D3D11_ASYNC_GETDATA_DONOTFLUSH", offset)) !=
       std::string::npos;
       offset += 1) {
    ++nonflushing_queries;
  }
  EXPECT_EQ(nonflushing_queries, 7u);

  const auto prepare_function = display.find("bool prepare_matched_frame(");
  const auto copy_start = display.find(
    "mark_sbs_matched_copy_start(gpu_timer);",
    prepare_function
  );
  const auto private_copy = display.find(
    "device_ctx->CopyResource(slot.texture.get(), source);",
    copy_start
  );
  const auto copy_end = display.find(
    "mark_sbs_matched_copy_end(gpu_timer, true);",
    private_copy
  );
  ASSERT_NE(prepare_function, std::string::npos);
  ASSERT_NE(copy_start, std::string::npos);
  ASSERT_NE(private_copy, std::string::npos);
  ASSERT_NE(copy_end, std::string::npos);
  EXPECT_LT(copy_start, private_copy);
  EXPECT_LT(private_copy, copy_end);
  EXPECT_NE(display.find("if (slot->matched_copy_ended)"), std::string::npos);
  EXPECT_NE(
    display.find("slot->has_matched_copy = slot->has_matched_copy || submitted;"),
    std::string::npos
  );

  EXPECT_NE(
    display.find(
      "const bool timing_has_sbs_composite = !repeat_matched_output;"
    ),
    std::string::npos
  );
  EXPECT_NE(
    display.find("mark_sbs_warp_start(gpu_timer, timing_has_sbs_composite);"),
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

TEST(ParallaxV2ContractTest, CalibrationRevisionRejectsReservedSentinel) {
  namespace v2 = models::depth_coordinate_v2;
  EXPECT_TRUE(v2::calibration_revision_word_is_valid(0u));
  EXPECT_TRUE(v2::calibration_revision_word_is_valid(1u));
  EXPECT_FALSE(v2::calibration_revision_word_is_valid(v2::reserved_calibration_revision));
  EXPECT_FALSE(v2::acquired_calibration_revision_is_valid(0u));
  EXPECT_TRUE(v2::acquired_calibration_revision_is_valid(1u));
  EXPECT_FALSE(v2::acquired_calibration_revision_is_valid(
    v2::reserved_calibration_revision
  ));
}
