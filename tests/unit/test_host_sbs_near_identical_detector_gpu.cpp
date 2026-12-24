/**
 * @file tests/unit/test_host_sbs_near_identical_detector_gpu.cpp
 * @brief The near-identical detector shaders on a D3D11 device.
 */
#include "test_host_sbs_near_identical_detector_gpu_fixture.h"

TEST(HostSbsNearIdenticalDetectorGpuTest, PublishesAuthenticatedQuietProposalOnly) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    models::near_identical_proposal_magic
  );
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::request_magic)],
    models::near_identical_request_magic
  );
  for (std::size_t index = word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index < models::near_identical_gpu_decision_word_count;
       index += 4u) {
    EXPECT_EQ(decision[index], 0u) << "indirect X word " << index;
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, NonfiniteInputInfers) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto previous = uniform_model_input();
  decision_words_t decision {};
  auto nonfinite = previous;
  nonfinite[field_width + 1u] = std::numeric_limits<float>::quiet_NaN();
  ASSERT_TRUE(fixture.run_detector(
    nonfinite, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ReductionGroupCountMustMatchTensorShape) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count + 1u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );

  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    decision,
    error,
    request_token,
    reduction_group_count + 1u
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_reduce_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ProposalWritesNoArgumentRecordAndNeedsAnAuthenticatedRequest) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  decision_words_t decision {};
  ASSERT_TRUE(fixture.initialize_and_read_transaction(true, decision, error)) << error;
  expect_reserved_words_zero(decision);

  const auto previous = uniform_model_input();
  ASSERT_TRUE(fixture.run_detector(
    previous,
    previous,
    health_state(),
    decision,
    error,
    reduction_group_count,
    true
  )) << error;
  ASSERT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );
  expect_reserved_words_zero(decision);

  for (const auto retired_work : {8u, 16u}) {
    ASSERT_TRUE(fixture.run_detector(
      previous, previous, health_state(), decision, error,
      reduction_group_count, retired_work
    )) << error;
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision_magic)], 0u);
    expect_reserved_words_zero(decision);
  }

  ASSERT_TRUE(fixture.run_detector(
    previous,
    previous,
    health_state(),
    decision,
    error,
    reduction_group_count,
    1u << 2u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    0u
  ) << "retired flag 4 is not authenticated";
  expect_reserved_words_zero(decision);

  auto changed = previous;
  add_first_content_pixel_deltas(changed, 786u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    changed,
    previous,
    health_state(),
    decision,
    error,
    reduction_group_count,
    true
  )) << error;
  ASSERT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
  // A proposal prepares no band cut, whichever branch it names. The host dispatches that itself,
  // for a forced root and for one the GPU decides alike.
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    models::near_identical_proposal_magic
  );
  expect_reserved_words_zero(decision);

  ASSERT_TRUE(fixture.run_detector(
    changed,
    previous,
    health_state(),
    decision,
    error,
    reduction_group_count + 1u,
    true
  )) << error;
  expect_reserved_words_zero(decision);
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    0u
  ) << "A malformed detector request publishes no proposal";

  const cuda_conditional_graph::decision_record_t proposal {
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_cookie)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_token_low)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_token_high)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_token_low_cookie)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_token_high_cookie)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    decision[word(models::near_identical_gpu_decision_word_e::decision_reserved)],
  };
  const cuda_conditional_graph::request_record_t request {
    decision[word(models::near_identical_gpu_decision_word_e::request_token_low)],
    decision[word(models::near_identical_gpu_decision_word_e::request_token_high)],
    decision[word(models::near_identical_gpu_decision_word_e::request_token_low_cookie)],
    decision[word(models::near_identical_gpu_decision_word_e::request_token_high_cookie)],
    decision[word(models::near_identical_gpu_decision_word_e::request_magic)],
    decision[word(models::near_identical_gpu_decision_word_e::request_work_flags)],
    decision[word(models::near_identical_gpu_decision_word_e::request_work_flags_cookie)],
    decision[word(models::near_identical_gpu_decision_word_e::request_reserved)],
  };
  const auto receipt = cuda_conditional_graph::resolve_proposal(
    proposal, request, true
  );
  EXPECT_EQ(
    receipt.decision,
    static_cast<std::uint32_t>(cuda_conditional_graph::branch_e::infer)
  );
  EXPECT_FALSE(cuda_conditional_graph::authenticated_optional_text_mask_receipt(
    receipt, request
  )) << "The CUDA setter must fail depth open without running text mask";
  EXPECT_EQ(receipt.reserved, 0u);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, InferOwnerHasNoAgeOrCountExpiryButRejectsInvalidOrder) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto input = uniform_model_input();
  decision_words_t decision {};

  // A valid fixed inference owner does not expire as more source frames or time pass.
  ASSERT_TRUE(fixture.run_detector(
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count,
    models::near_identical_work_optional_text_mask,
    current_frame_id - 4u,
    owner_observation_timestamp_us,
    owner_observation_timestamp_us + 99'999u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    models::near_identical_proposal_magic
  );
  expect_reserved_words_zero(decision);

  // Crossing the former frame-count limit retains the same owner.
  ASSERT_TRUE(fixture.run_detector(
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count,
    0u,
    current_frame_id - 5u,
    owner_observation_timestamp_us,
    owner_observation_timestamp_us + 99'999u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  // Equality with the former time limit is also valid.
  ASSERT_TRUE(fixture.run_detector(
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count,
    0u,
    baseline_frame_id,
    owner_observation_timestamp_us,
    owner_observation_timestamp_us + 100'000u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  // Exercise high-word frame and timestamp distances; no narrowing delta may expire the owner.
  ASSERT_TRUE(fixture.run_detector(
    input, input, health_state(), decision, error, reduction_group_count, 0u,
    1u, owner_observation_timestamp_us,
    owner_observation_timestamp_us + (std::uint64_t {1} << 32u) + 17u
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
            static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse));

  // An owner at/after the current frame is never a valid comparison baseline.
  for (const auto invalid_owner : {std::uint64_t {0u}, current_frame_id, current_frame_id + 1u}) {
    ASSERT_TRUE(fixture.run_detector(
      input, input, health_state(), decision, error, reduction_group_count, 0u,
      invalid_owner, owner_observation_timestamp_us, current_observation_timestamp_us
    )) << error;
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
              static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer));
  }

  // Missing or regressed observation clocks cannot authenticate an otherwise matching owner.
  ASSERT_TRUE(fixture.run_detector(
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count,
    0u,
    baseline_frame_id,
    0u,
    current_observation_timestamp_us
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
  ASSERT_TRUE(fixture.run_detector(
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count,
    0u,
    baseline_frame_id,
    owner_observation_timestamp_us,
    owner_observation_timestamp_us - 1u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, VolumePreservesRampsBordersAndHistoryAndAccentsBroadCurves) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  // Authored in depth units. Put a ramp, crest, trough and hard step on separate rows.
  std::vector<float> raw(field_texels, 0.5f);
  constexpr UINT cx = 48u;
  for (UINT y = 0; y < field_height; ++y) {
    for (UINT x = 0; x < field_width; ++x) {
      const float dx = static_cast<float>(x) - cx;
      float &v = raw[y * field_width + x];
      if (y < 20u) v += dx / 512.f;
      else if (y < 40u) v -= std::min(0.25f, dx * dx / 1024.f);
      else if (y < 60u) v += std::min(0.25f, dx * dx / 1024.f);
      else if (x >= cx) v += 1.f;
    }
  }
  const std::vector<std::uint32_t> unused_mask(field_texels);
  const auto run = [&](std::uint32_t mode, fused_map_result_t &out, const float *alpha = nullptr,
                       float weight = 1.f, std::uint32_t control = 0u) {
    return fixture.run_fused_map(
      raw, uniform_model_input(), unused_mask, health_state(), valid_minmax_ema,
      authenticated_mapping_state(), baseline_frame_id, owner_observation_timestamp_us,
      out, error, content, tile_group_width, tile_group_height, false, 0u, 0u, false, &mode, alpha, false, weight, control
    );
  };
  fused_map_result_t linear, enhanced, invalid, missing, background, uncertain;
  // Volume is independent of Focus. Even a bound legacy matte must have
  // no effect on the result for the same depth field.
  const float person = 1.f, empty = 0.f, partial = 0.9f;
  ASSERT_TRUE(run(0u, linear, &person)) << error;
  ASSERT_TRUE(run(1u, enhanced, &person)) << error;
  fused_map_result_t left, half, right, corrupt;
  namespace v2 = models::depth_coordinate_v2;
  ASSERT_TRUE(run(1u, left, &person, v2::volume_weight_for_pop(1.5f))) << error;
  ASSERT_TRUE(run(1u, half, &person, v2::volume_weight_for_pop(1.75f))) << error;
  ASSERT_TRUE(run(1u, right, &person, v2::volume_weight_for_pop(3.5f))) << error;
  ASSERT_TRUE(run(1u, corrupt, &person, 2.01f)) << error;
  EXPECT_EQ(left.output, linear.output);
  const auto crest = 30u * field_width + cx;
  EXPECT_GT(right.output[crest], enhanced.output[crest]);
  ASSERT_TRUE(run(1u, missing)) << error;
  ASSERT_TRUE(run(1u, background, &empty)) << error;
  ASSERT_TRUE(run(1u, uncertain, &partial)) << error;
  EXPECT_EQ(enhanced.output, uncertain.output);
  EXPECT_EQ(enhanced.output, missing.output);
  EXPECT_EQ(enhanced.output, background.output);
  ASSERT_TRUE(run(2u, invalid)) << error;
  EXPECT_EQ(linear.owner, enhanced.owner);
  EXPECT_EQ(linear.previous_model_input, enhanced.previous_model_input);
  EXPECT_GT(enhanced.output[30 * field_width + cx], linear.output[30 * field_width + cx]);
  EXPECT_LT(enhanced.output[50 * field_width + cx], linear.output[50 * field_width + cx]);
  for (UINT i = 0; i < field_texels; ++i) {
    const auto x = i % field_width;
    const auto y = i / field_width;
    ASSERT_EQ(invalid.output[i], 0.f);
    ASSERT_EQ(corrupt.output[i], 0.f);
    ASSERT_NEAR(half.output[i], 0.5f * (linear.output[i] + enhanced.output[i]), 1e-8f);
    ASSERT_LE(std::abs(linear.output[i] - right.output[i]), 0.001001f);
    ASSERT_LE(std::abs(linear.output[i] - enhanced.output[i]), 0.001001f);
    if (y == 10u || y == 70u || x <= 8u || x >= 60u || y >= content.bottom) {
      ASSERT_EQ(linear.output[i], enhanced.output[i]) << x << "," << y;
    }
  }
  // The independent map is a scratch reference for relief. Display clipping
  // here used to manufacture a correction on a perfectly flat surface.
  for (const float depth : {3.12f, -3.12f}) {
    std::fill(raw.begin(), raw.end(), depth);
    ASSERT_TRUE(run(1u, enhanced, nullptr, 2.f, 351u)) << error;
    const float reference = depth * v2::requested_gain_for_config(3.5f);
    ASSERT_GT(std::abs(reference), v2::direct_container_limit);
    EXPECT_NEAR(enhanced.output[40 * field_width + cx], reference, 1e-7f);
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, VolumeFiltersAcrossGroupSeamsAndMatchesOffsetCompactDispatch) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  // Offset the 97 x 81 content from both the dispatch origin and the sampling grid.
  constexpr models::depth_tensor_content_rect_t rect {5u, 3u, 102u, 84u};
  std::vector<float> raw(field_texels, -100.f);
  for (UINT y = rect.top; y < rect.bottom; ++y) {
    for (UINT x = rect.left; x < rect.right; ++x) {
      const float dx = static_cast<float>(x) - 33.f;
      raw[y * field_width + x] = 0.5f - dx * dx / 2048.f;
    }
  }
  const float person = 1.f;
  const auto run = [&](std::uint32_t mode, bool compact, fused_map_result_t &out) {
    return fixture.run_fused_map(
      raw, uniform_model_input(), std::vector<std::uint32_t>(field_texels), health_state(),
      valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id, owner_observation_timestamp_us,
      out, error, rect, tile_group_width, tile_group_height, false, 0u, 0u, compact, &mode, &person, compact
    );
  };
  fused_map_result_t linear, enhanced, compact;
  ASSERT_TRUE(run(0u, false, linear)) << error;
  ASSERT_TRUE(run(1u, false, enhanced)) << error;
  ASSERT_TRUE(run(1u, true, compact)) << error;
  for (UINT y = rect.top; y < rect.bottom; ++y) {
    for (UINT x = rect.left; x < rect.right; ++x) {
      const auto i = y * field_width + x;
      ASSERT_NEAR(compact.output[i], enhanced.output[i], 1e-8f) << x << "," << y;
    }
  }

  // The 4-cell border radius now gives a single 3/6-cell chord pair.
  // Opposite samples two cells either side of x differ by 8*dx/2048.
  namespace v2 = models::depth_coordinate_v2;
  const float gain = v2::requested_gain_for_config(v2::reference_pop_strength);
  for (UINT y = 30u; y <= 34u; ++y) {
    for (UINT x = 30u; x <= 34u; ++x) {
      const auto i = y * field_width + x;
      const float t = 0.5f * 8.f * std::abs(static_cast<float>(x) - 33.f) / (2048.f * 0.126f);
      const float headroom = 1.f - t * t * (3.f - 2.f * t);
      const float expected = gain * (2.47f * 18.f * headroom - 0.65f * 0.5f) / 2048.f;
      ASSERT_NEAR(enhanced.output[i] - linear.output[i], expected, 1e-8f) << x << "," << y;
    }
  }

  // Keep the same crest but tilt the surface in the other direction.
  // The new slope guard must suppress the boost even on a fully opaque matte.
  for (UINT y = rect.top; y < rect.bottom; ++y) {
    for (UINT x = rect.left; x < rect.right; ++x) {
      raw[y * field_width + x] += (static_cast<float>(y) - 32.f) / 15.f;
    }
  }
  ASSERT_TRUE(run(0u, false, linear)) << error;
  ASSERT_TRUE(run(1u, false, enhanced)) << error;
  constexpr UINT tilted_crest = 32u * field_width + 33u;
  EXPECT_LE(enhanced.output[tilted_crest], linear.output[tilted_crest] + 1e-8f);
  EXPECT_NEAR(enhanced.output[tilted_crest], linear.output[tilted_crest], gain / 2048.f);

  // Both chord lengths see the same flat shoulders at a narrow peak or valley.
  // Subtracting the inner bend without checking its sign would flatten these.
  for (UINT y = 0; y < field_height; ++y) {
    for (UINT x = 0; x < field_width; ++x) {
      raw[y * field_width + x] = x == 21u ? 0.55f : x == 45u ? 0.45f : 0.5f;
    }
  }
  ASSERT_TRUE(run(0u, false, linear)) << error;
  ASSERT_TRUE(run(1u, false, enhanced)) << error;
  EXPECT_EQ(linear.output, enhanced.output);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, LongReuseChainComparesAgainstUnchangedRealInferenceOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  constexpr std::array<std::uint32_t, 4u> source_region {
    0u, 0u, field_width, field_height,
  };
  std::vector<std::array<float, 4>> source(field_texels, {0.5f, 0.5f, 0.5f, 1.0f});
  near_identical_gpu_fixture_t::preprocess_result_t owner_input;
  ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
    true, source, field_width, field_height, source_region, content,
    uniform_model_input(), owner_input, error, false
  )) << error;
  const std::vector<float> raw(field_texels, 0.5f);
  fused_map_result_t owner;
  ASSERT_TRUE(fixture.run_fused_map(
    raw, owner_input.tensor, owner_input.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(),
    baseline_frame_id, owner_observation_timestamp_us, owner, error
  )) << error;
  decision_words_t decision {};
  near_identical_gpu_fixture_t::preprocess_result_t candidate;
  const auto observe = [&](const float level, const std::uint64_t step,
                           const std::vector<float> &previous) {
    std::fill(source.begin(), source.end(), std::array<float, 4> {level, level, level, 1.0f});
    return fixture.run_preprocess_and_tile_evidence(
             true, source, field_width, field_height, source_region, content,
             previous, candidate, error
           ) && fixture.resolve_seeded_tiles(
             candidate.tiles, decision, error, reduction_group_count,
             tile_group_width, tile_group_height, tile_group_count,
             baseline_frame_id + step, owner_observation_timestamp_us + step * 60'000u,
             models::near_identical_work_optional_text_mask
           );
  };
  // Both stages consume real shader output. The first candidate crosses 33 ms; many later
  // candidates cross the former hold budgets without relabeling the committed analysis owner.
  for (std::uint64_t step = 1u; step <= 64u; ++step) {
    SCOPED_TRACE(step);
    ASSERT_TRUE(observe(0.505f, step, owner.previous_model_input)) << error;
    ASSERT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
              static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse));
  }
  std::array<std::uint32_t, models::near_identical_history_owner_word_count> held_owner {};
  ASSERT_TRUE(fixture.read_history_owner(held_owner, error)) << error;
  EXPECT_EQ(held_owner, owner.owner);

  // Each incremental change is quiet relative to its predecessor. Comparison against the
  // original inferred pixels must still notice accumulated drift and enable both analyses.
  auto previous_candidate = candidate.tensor;
  bool inferred = false;
  for (std::uint64_t step = 1u; step <= 24u; ++step) {
    SCOPED_TRACE(step);
    const float level = 0.505f + static_cast<float>(step) * 0.001f;
    ASSERT_TRUE(observe(level, 64u + step, owner.previous_model_input)) << error;
    if (decision[word(models::near_identical_gpu_decision_word_e::decision)] ==
        static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)) {
      ASSERT_TRUE(observe(level, 64u + step, previous_candidate)) << error;
      EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
                static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse))
        << "Sliding the analysis baseline to each reused candidate would hide this change";
      inferred = true;
      break;
    }
    previous_candidate = candidate.tensor;
  }
  EXPECT_TRUE(inferred);
  ASSERT_TRUE(fixture.read_history_owner(held_owner, error)) << error;
  EXPECT_EQ(held_owner, owner.owner) << "A proposal cannot advance analysis history";
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedMapAdvancesCompleteTupleAndOwnerForValidDepth) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto inputs = patterned_fused_map_inputs();
  {
    fused_map_result_t result;
    ASSERT_TRUE(fixture.run_fused_map(
      inputs.raw,
      inputs.model_input,
      inputs.exclusion,
      health_state(),
      valid_minmax_ema,
      authenticated_mapping_state(),
      baseline_frame_id,
      owner_observation_timestamp_us,
      result,
      error,
      content,
      tile_group_width,
      tile_group_height,
      false,
      0u,
      models::near_identical_work_optional_text_mask
    )) << error;
    EXPECT_EQ(result.previous_model_input, inputs.model_input);
    ASSERT_EQ(result.owner.size(), models::near_identical_history_owner_word_count);
    EXPECT_EQ(result.owner[0], models::near_identical_history_owner_contract_tag);
    EXPECT_EQ(result.owner[1], models::near_identical_history_owner_contract_schema);
    EXPECT_EQ(result.owner[2], static_cast<std::uint32_t>(baseline_frame_id));
    EXPECT_EQ(result.owner[3], static_cast<std::uint32_t>(baseline_frame_id >> 32u));
    EXPECT_EQ(result.owner[4], static_cast<std::uint32_t>(domain_tag));
    EXPECT_EQ(result.owner[5], static_cast<std::uint32_t>(domain_tag >> 32u));
    EXPECT_EQ(result.owner[6], field_width);
    EXPECT_EQ(result.owner[7], field_height);
    EXPECT_EQ(result.owner[8], static_cast<std::uint32_t>(owner_observation_timestamp_us));
    EXPECT_EQ(
      result.owner[9], static_cast<std::uint32_t>(owner_observation_timestamp_us >> 32u)
    );
    // The last texel lives in the final partial dispatch group and proves that completion, not
    // thread (0,0)'s tag store, is the observable tuple/owner publication boundary.
    EXPECT_EQ(result.previous_model_input.back(), inputs.model_input.back());

    fused_map_result_t suppressed;
    ASSERT_TRUE(fixture.run_fused_map(
      inputs.raw, inputs.model_input, inputs.exclusion,
      health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
      owner_observation_timestamp_us, suppressed, error, content, tile_group_width,
      tile_group_height, false, 0u, 0u, true
    )) << error;
    EXPECT_EQ(suppressed.output, result.output);
    EXPECT_EQ(suppressed.owner, result.owner);
    EXPECT_EQ(suppressed.previous_model_input, std::vector<float>(inputs.model_input.size(), -73.25f));
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedMapHoldsTupleAndClearsOwnerForInvalidDepth) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto inputs = patterned_fused_map_inputs();
  constexpr float held_float = -73.25f;

  const auto expect_held = [&](const std::array<float, 4> &minmax) {
    SCOPED_TRACE(::testing::Message() << "validity " << minmax[3]);
    fused_map_result_t result;
    ASSERT_TRUE(fixture.run_fused_map(
      inputs.raw, inputs.model_input, inputs.exclusion,
      health_state(), minmax, authenticated_mapping_state(), baseline_frame_id,
      owner_observation_timestamp_us, result, error
    )) << error;
    EXPECT_TRUE(std::all_of(
      result.previous_model_input.begin(), result.previous_model_input.end(),
      [held_float](const float value) { return value == held_float; }
    ));
    EXPECT_EQ(result.owner[0], 0u);
    EXPECT_EQ(result.owner[1], models::near_identical_history_owner_contract_schema);
    EXPECT_EQ(result.owner[2], static_cast<std::uint32_t>(baseline_frame_id));
  };
  expect_held(invalid_minmax_ema);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedMapHistoryPrecedesCandidateValidationAndPaddingClamp) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  auto inputs = patterned_fused_map_inputs();
  inputs.raw[0] = std::numeric_limits<float>::quiet_NaN();
  auto invalid_mapping = authenticated_mapping_state();
  invalid_mapping[models::depth_coordinate_v2::renderer_authorization_bits] = 0u;
  auto invalid_tag_state = health_state();
  invalid_tag_state[sbs_adaptive_state::index(
    sbs_adaptive_state::word_e::contract_tag_bits
  )] = std::bit_cast<float>(sbs_adaptive_state::contract_tag ^ 1u);

  fused_map_result_t invalid_result;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    invalid_tag_state, valid_minmax_ema, invalid_mapping, baseline_frame_id,
    owner_observation_timestamp_us, invalid_result, error
  )) << error;
  EXPECT_EQ(invalid_result.previous_model_input, inputs.model_input);
  EXPECT_EQ(invalid_result.owner[0], 0u);
  EXPECT_TRUE(std::all_of(
    invalid_result.output.begin(), invalid_result.output.end(),
    [](const float value) { return value == 0.0f; }
  ));

  constexpr models::depth_tensor_content_rect_t padded_content {8u, 4u, 97u, 81u};
  for (UINT y = 0u; y < field_height; ++y) {
    for (UINT x = 0u; x < field_width; ++x) {
      const bool outside = x < padded_content.left || x >= padded_content.right ||
                           y < padded_content.top || y >= padded_content.bottom;
      inputs.exclusion[static_cast<std::size_t>(y) * field_width + x] = outside ? 1u : 0u;
    }
  }
  inputs.raw[0] = -0.25f;
  const std::size_t clamped_index =
    static_cast<std::size_t>(padded_content.top) * field_width + padded_content.left;
  inputs.raw[clamped_index] = 0.375f;
  fused_map_result_t padded_result;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
    owner_observation_timestamp_us, padded_result, error, padded_content
  )) << error;
  EXPECT_FLOAT_EQ(padded_result.output[0], padded_result.output[clamped_index]);
  EXPECT_FLOAT_EQ(padded_result.previous_model_input[0], inputs.model_input[0]);
  EXPECT_NE(padded_result.previous_model_input[0], inputs.model_input[clamped_index]);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, CoordinateAndZeroGroupDispatchDoNotMutateHistoryOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto inputs = patterned_fused_map_inputs();
  constexpr float held_float = -73.25f;
  constexpr std::uint32_t held_uint = 0xa5a5c3c3u;

  const auto expect_untouched = [held_float, held_uint](const fused_map_result_t &result) {
    EXPECT_TRUE(std::all_of(
      result.previous_model_input.begin(), result.previous_model_input.end(),
      [held_float](const float value) { return value == held_float; }
    ));
    EXPECT_TRUE(std::all_of(
      result.owner.begin(), result.owner.end(),
      [held_uint](const std::uint32_t value) { return value == held_uint; }
    ));
  };

  fused_map_result_t coordinate;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
    owner_observation_timestamp_us, coordinate, error, content, tile_group_width,
    tile_group_height, true
  )) << error;
  expect_untouched(coordinate);

  fused_map_result_t zero_group;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
    owner_observation_timestamp_us, zero_group, error, content, 0u, 0u, false
  )) << error;
  expect_untouched(zero_group);
  EXPECT_TRUE(std::all_of(
    zero_group.output.begin(), zero_group.output.end(),
    [held_float](const float value) { return value == held_float; }
  ));
}

TEST(HostSbsNearIdenticalDetectorGpuTest, HistoryOwnerUsesExactValidHistoryPredicate) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto quiet = quiet_tile_records();
  decision_words_t decision {};
  const auto expect_owner = [&fixture, &quiet, &decision, &error](
    const std::array<float, 4> &minmax_ema,
    const models::near_identical_gpu_branch_e expected_branch
  ) {
    SCOPED_TRACE(::testing::Message()
                 << "minmax_validity=" << minmax_ema[3]);
    ASSERT_TRUE(fixture.publish_history_owner(
      baseline_frame_id,
      error,
      owner_observation_timestamp_us,
      minmax_ema
    )) << error;
    ASSERT_TRUE(fixture.resolve_seeded_tiles(quiet, decision, error)) << error;
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::decision)],
      static_cast<std::uint32_t>(expected_branch)
    );
  };

  expect_owner(valid_minmax_ema, models::near_identical_gpu_branch_e::reuse);
  expect_owner(invalid_minmax_ema, models::near_identical_gpu_branch_e::infer);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, InvalidSuccessorClearsPreviouslyValidOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  // A is a valid copied owner. B has invalid depth, holds the tuple and must invalidate that
  // owner instead of leaving A authenticated under the newer tuple metadata.
  ASSERT_TRUE(fixture.publish_history_owner(
    baseline_frame_id - 1u,
    error,
    owner_observation_timestamp_us,
    valid_minmax_ema
  )) << error;
  ASSERT_TRUE(fixture.publish_history_owner(
    baseline_frame_id,
    error,
    owner_observation_timestamp_us + 1u,
    invalid_minmax_ema
  )) << error;

  // C has pixels identical to A, but B invalidated the owner proof. Skip C owner publication to
  // model the detector consuming exactly the A/B history state left by those two publications.
  const auto input_a = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    input_a,
    input_a,
    health_state(),
    decision,
    error,
    reduction_group_count,
    0u,
    baseline_frame_id,
    owner_observation_timestamp_us,
    current_observation_timestamp_us,
    valid_minmax_ema,
    false
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, SubtitleObservationRunsOnEveryAuthenticatedBranch) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  decision_words_t decision {};
  ASSERT_TRUE(fixture.initialize_and_read_transaction(
    models::near_identical_work_optional_text_mask, decision, error
  )) << error;

  // The three proof records, and the reserved words every finalizer run publishes as zero.
  const auto expect_gates = [&decision](
    const std::uint32_t optional_one_x,
    const std::uint32_t record_x,
    const std::uint32_t observation_x
  ) {
    expect_reserved_words_zero(decision);
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::optional_one_x)],
      optional_one_x
    );
    EXPECT_EQ(
      decision[word(
        models::near_identical_gpu_decision_word_e::infer_without_optional_one_x
      )],
      record_x
    );
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::observation_one_x)],
      observation_x
    );
  };

  // An inferred root: the finalizer overwrites whatever the reserved words held.
  ASSERT_TRUE(fixture.poison_reserved_words(error)) << error;
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    true,
    false,
    decision,
    error
  )) << error;
  expect_gates(1u, 0u, 1u);

  // A reused root whose mask network child ran: the text of the frame is observed against the
  // depth that is kept.
  ASSERT_TRUE(fixture.poison_reserved_words(error)) << error;
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    true,
    false,
    decision,
    error
  )) << error;
  expect_gates(1u, 0u, 1u);

  // A reused root whose mask network child did not run still records its observation.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    false,
    false,
    decision,
    error
  )) << error;
  expect_gates(0u, 1u, 1u);
  const auto valid_reuse = decision;

  // A malformed reuse receipt of the same request observes nothing. It holds the previous depth
  // through the same depth records as the valid reuse: the two differ in the proof records only.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    false,
    true,
    false,
    decision,
    error
  )) << error;
  expect_gates(0u, 0u, 0u);
  for (std::size_t index =
         word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index <= word(models::near_identical_gpu_decision_word_e::reuse_grid16_padding);
       ++index) {
    EXPECT_EQ(decision[index], valid_reuse[index]) << "depth arg word " << index;
  }

  // This is a correctly cookied forged OOCR marker on a request that did not ask for the mask
  // network, not merely a missing optional receipt.
  for (const auto branch : {models::near_identical_gpu_branch_e::reuse, models::near_identical_gpu_branch_e::infer}) {
    ASSERT_TRUE(fixture.finalize_subtitle_receipt(
      branch, true, true, false, decision, error,
      request_token, request_token, models::near_identical_work_subtitle_observation
    )) << error;
    expect_gates(0u, 0u, 0u);
  }

  for (const auto retired_work : {8u, 16u}) {
    for (const auto branch : {models::near_identical_gpu_branch_e::reuse, models::near_identical_gpu_branch_e::infer}) {
      ASSERT_TRUE(fixture.finalize_subtitle_receipt(
        branch, true, false, false, decision, error,
        request_token, request_token, retired_work
      )) << error;
      expect_gates(0u, 0u, 0u);
    }
  }

  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    false,
    true,
    false,
    decision,
    error
  )) << error;
  expect_gates(0u, 0u, 0u);

  // A forced root has them zeroed as well.
  ASSERT_TRUE(fixture.poison_reserved_words(error)) << error;
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    false,
    true,
    true,
    decision,
    error
  )) << error;
  expect_gates(0u, 1u, 1u);

  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    false,
    false,
    true,
    decision,
    error,
    request_token,
    request_token,
    models::near_identical_work_subtitle_observation
  )) << error;
  expect_gates(0u, 1u, 1u);

  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    true,
    false,
    decision,
    error,
    request_token,
    request_token,
    true,
    false
  )) << error;
  expect_gates(0u, 0u, 0u);

  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    true,
    false,
    decision,
    error,
    0u,
    0u
  )) << error;
  expect_gates(0u, 0u, 0u);

  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    true,
    false,
    decision,
    error,
    request_token,
    request_token,
    0u
  )) << error;
  expect_gates(0u, 0u, 0u);

  // The retired flag-4 mode is correctly cookied but outside the exact work allowlist.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token,
    1u << 2u
  )) << error;
  expect_gates(0u, 0u, 0u);

  // A reused root that asked for an observation without the mask network records one.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token,
    models::near_identical_work_subtitle_observation
  )) << error;
  expect_gates(0u, 1u, 1u);

  // A reused root that asked for no text work observes nothing.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token,
    0u
  )) << error;
  expect_gates(0u, 0u, 0u);
}

TEST(HostSbsNearIdenticalDetectorGpuTest,
     FinalizerKeepsDepthSubtitleAndForceAuthorityIndependent) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  decision_words_t decision {};
  // The finalizer says three things about the text observation, each as one argument record:
  // the observation runs, the mask network's steps run, or the observation abstains from them.
  const auto expect_observation = [&](
                                    const std::uint32_t observation,
                                    const std::uint32_t optional,
                                    const std::uint32_t abstention
                                  ) {
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::observation_one_x)], observation);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::optional_one_x)], optional);
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::infer_without_optional_one_x)],
      abstention
    );
  };

  ASSERT_TRUE(fixture.initialize_and_read_transaction(
    models::near_identical_work_subtitle_observation, decision, error
  )) << error;
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token,
    models::near_identical_work_subtitle_observation
  )) << error;
  expect_observation(1u, 0u, 1u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 1u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 0u);
  const auto host_depth_args = decision;

  // A CPU-known force with malformed receipt proof still publishes its abstention but must not
  // overwrite any depth dispatch record: force depth stages remain host-authored direct work.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    false,
    false,
    true,
    decision,
    error,
    request_token,
    request_token,
    models::near_identical_work_subtitle_observation
  )) << error;
  expect_observation(1u, 0u, 1u);
  for (std::size_t index =
         word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index <= word(models::near_identical_gpu_decision_word_e::reuse_grid16_padding);
       ++index) {
    EXPECT_EQ(decision[index], host_depth_args[index]) << "depth arg word " << index;
  }

  // An authenticated optional receipt runs the mask network's steps and no abstention.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    true,
    false,
    decision,
    error
  )) << error;
  expect_observation(1u, 1u, 0u);

  // A kept depth does not hold back the text. An authenticated reuse copies the previous depth
  // and still runs the observation: with the mask network's steps when its child ran, as an
  // abstention when the request asked for none.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    true,
    false,
    decision,
    error
  )) << error;
  expect_observation(1u, 1u, 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::reuse,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token,
    models::near_identical_work_subtitle_observation
  )) << error;
  expect_observation(1u, 0u, 1u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );

  // A stale token rejects both domains: no observation, no abstention, and the depth is held.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token + 1u,
    models::near_identical_work_subtitle_observation
  )) << error;
  expect_observation(0u, 0u, 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );

  // Malformed depth authority cannot advance either half of the joint cached result.
  // The retained-field copy and frozen subtitle tuple remain coherent.
  ASSERT_TRUE(fixture.finalize_subtitle_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    false,
    false,
    decision,
    error,
    request_token,
    request_token,
    models::near_identical_work_subtitle_observation,
    true,
    models::near_identical_work_subtitle_observation,
    reduction_group_count + 1u
  )) << error;
  expect_observation(0u, 0u, 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, OnlyIssuedPostprocessRequestsAuthorizeAJointRefresh) {
  // The host issues request flag 1 (GPU-undecided) or 2 (force inference). A current post-child
  // receipt cannot make any other value, including the retired queued-force flag 4, advance
  // depth or subtitle state.
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  for (const std::uint32_t mode : {3u, 4u}) {
    SCOPED_TRACE(mode);
    decision_words_t decision {};
    ASSERT_TRUE(fixture.initialize_and_read_transaction(
      models::near_identical_work_subtitle_observation, decision, error)) << error;
    ASSERT_TRUE(fixture.finalize_subtitle_receipt(
      models::near_identical_gpu_branch_e::infer,
      true,
      false,
      false,
      decision,
      error,
      request_token,
      request_token,
      models::near_identical_work_subtitle_observation,
      true,
      models::near_identical_work_subtitle_observation,
      subtitle_reduction_group_count,
      true,
      mode,
      models::near_identical_receipt_magic
    )) << error;
    for (const auto field : {
           models::near_identical_gpu_decision_word_e::infer_one_x,
           models::near_identical_gpu_decision_word_e::infer_reduce_x,
           models::near_identical_gpu_decision_word_e::infer_grid16_x,
           models::near_identical_gpu_decision_word_e::infer_grid16_y,
           models::near_identical_gpu_decision_word_e::observation_one_x,
           models::near_identical_gpu_decision_word_e::optional_one_x,
           models::near_identical_gpu_decision_word_e::infer_without_optional_one_x,
         }) {
      EXPECT_EQ(decision[word(field)], 0u) << static_cast<std::uint32_t>(field);
    }
    expect_reserved_words_zero(decision);
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, JointRefreshRejectsBadTextMaskShapeButSuppressionDoesNotRequireTextMask) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  decision_words_t decision {};
  ASSERT_TRUE(fixture.initialize_and_read_transaction(0u, decision, error)) << error;
  // The finalizer's field shape disagrees with the depth grid's. Requested text work then
  // refreshes nothing, and a request without text work does not look at that shape.
  for (const auto work : {models::near_identical_work_optional_text_mask,
                         models::near_identical_work_subtitle_observation, 0u}) {
    SCOPED_TRACE(work);
    ASSERT_TRUE(fixture.finalize_subtitle_receipt(
      models::near_identical_gpu_branch_e::infer, true, false, false,
      decision, error, request_token, request_token, work, true, work,
      subtitle_reduction_group_count, false
    )) << error;
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], work == 0u ? 1u : 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::observation_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_without_optional_one_x)], 0u);
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, MalformedUnsupportedTileInfers) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;

  auto tiles = quiet_tile_records();
  const UINT unsupported_edge_tile = tile_group_width - 1u;
  ASSERT_EQ(tiles[unsupported_edge_tile][0], 16u);
  tiles[unsupported_edge_tile][2] = 17u;
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, SupportedTileThresholdIsInclusive) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;

  auto tiles = quiet_tile_records();
  constexpr UINT supported_tile = 0u;
  // Keep the frame-wide contrast test quiet on both sides of the 75% tile limit.
  tiles[1] = {256u, 256u, 0u, 0u};
  tiles[2] = {256u, 256u, 0u, 0u};
  tiles[supported_tile] = {256u, 192u, 192u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  tiles[supported_tile] = {256u, 193u, 193u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, GlobalThresholdsAreInclusiveAndVetoAboveBoundary) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto previous = uniform_model_input();
  decision_words_t decision {};

  auto current = previous;
  add_first_content_pixel_deltas(current, 785u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  current = previous;
  add_first_content_pixel_deltas(current, 786u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );

  current = previous;
  // Include medium-only changes so the independent contrast limit is not the deciding one.
  add_first_content_pixel_deltas(current, 785u, 0.02f);
  add_first_content_pixel_deltas(current, 196u, 0.21f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  current = previous;
  add_first_content_pixel_deltas(current, 785u, 0.02f);
  add_first_content_pixel_deltas(current, 197u, 0.21f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ConcentratedContrastRefreshesThinFeaturesInBothDirections) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto background = uniform_model_input();
  decision_words_t decision {};
  using branch = models::near_identical_gpu_branch_e;
  const auto decision_index = word(models::near_identical_gpu_decision_word_e::decision);
  for (const bool horizontal : {false, true}) {
    SCOPED_TRACE(horizontal);
    auto line = background;
    for (UINT i = 8u; i < 72u; ++i) {
      add_red_pixel_delta(line, horizontal ? i : 16u, horizontal ? 16u : i, 0.3f);
    }
    ASSERT_TRUE(fixture.run_detector(line, background, health_state(), decision, error)) << error;
    EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::infer));
    ASSERT_TRUE(fixture.run_detector(line, line, health_state(), decision, error)) << error;
    EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::reuse));
    ASSERT_TRUE(fixture.run_detector(background, line, health_state(), decision, error)) << error;
    EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::infer));
  }

  // Same 64 strong changes, distributed as four isolated points in each of 16 tiles.
  auto noise = background;
  for (UINT y = 0u; y < 64u; y += 8u) {
    for (UINT x = 0u; x < 64u; x += 8u) {
      add_red_pixel_delta(noise, x, y, 0.3f);
    }
  }
  ASSERT_TRUE(fixture.run_detector(noise, background, health_state(), decision, error)) << error;
  EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::reuse));
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ContrastLimitIncludesEqualityAndExcludesUnsupportedSlivers) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  const auto decision_index = word(models::near_identical_gpu_decision_word_e::decision);
  using branch = models::near_identical_gpu_branch_e;

  auto tiles = quiet_tile_records();
  // Two tiles contribute 12 + 12 supported strong samples, exactly 16 + 32/4.
  tiles[0] = tiles[1] = {256u, 16u, 16u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::reuse));
  tiles[tile_group_width - 1u] = {16u, 16u, 16u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::reuse));
  tiles[tile_group_width - 1u] = {16u, 0u, 0u, 0u};
  tiles[1] = {256u, 17u, 17u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::infer));

  // Concentrating 27 strong changes in one tile exceeds the limit by one quarter.
  // One more medium-only change anywhere in the frame restores equality.
  tiles = quiet_tile_records();
  tiles[0] = {256u, 27u, 27u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::infer));
  tiles[1] = {256u, 1u, 0u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(decision[decision_index], static_cast<std::uint32_t>(branch::reuse));
}

TEST(HostSbsNearIdenticalDetectorGpuTest, MalformedTileShapeFailsClosed) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    input, input, health_state(), decision, error
  )) << error;
  const auto quiet = quiet_tile_records();
  const auto expect_infer = [&](const UINT groups_x, const UINT groups_y,
                                const UINT group_count) {
    ASSERT_TRUE(fixture.resolve_seeded_tiles(
      quiet,
      decision,
      error,
      reduction_group_count,
      groups_x,
      groups_y,
      group_count
    )) << error;
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::decision)],
      static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
    );
  };
  expect_infer(21u, 2u, tile_group_count);
  expect_infer(tile_group_width, tile_group_height, tile_group_count - 1u);
  expect_infer(tile_group_width, tile_group_height, tile_group_count + 1u);
  expect_infer(6u, 7u, tile_group_count);

  ASSERT_TRUE(fixture.resolve_seeded_tiles(quiet, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  ) << "Malformed constants must not remove WARP or poison the next valid resolve";
}

TEST(HostSbsNearIdenticalDetectorGpuTest, TileSrvCapacityAndStrideFailClosed) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    input, input, health_state(), decision, error
  )) << error;

  const auto expect_infer = [&](const UINT elements, const UINT stride) {
    ASSERT_TRUE(fixture.resolve_with_tile_buffer_layout(
      elements, stride, decision, error
    )) << error;
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::decision)],
      static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
    );
  };
  expect_infer(tile_group_count - 1u, 4u * sizeof(std::uint32_t));
  expect_infer(tile_group_count + 1u, 4u * sizeof(std::uint32_t));
  expect_infer(tile_group_count, 2u * sizeof(std::uint32_t));

  const auto quiet = quiet_tile_records();
  ASSERT_TRUE(fixture.resolve_seeded_tiles(quiet, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  ) << "Malformed SRV metadata must not poison the next valid resolve";
}

TEST(HostSbsNearIdenticalDetectorGpuTest, UnsupportedEdgeTileCannotMaskSupportedHotTile) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto previous = uniform_model_input();
  auto current = previous;
  for (UINT index = 0u; index < 192u; ++index) {
    add_red_pixel_delta(current, index % 16u, index / 16u, 0.21f);
  }
  // Keep both global limits and the contrast limit quiet to isolate the supported tile veto.
  for (UINT y = 0u; y < 16u; ++y) {
    for (UINT x = 16u; x < 48u; ++x) {
      add_red_pixel_delta(current, x, y, 0.02f);
    }
  }
  // The final content tile contains exactly one admitted texel. Its 1/1 ratio outranks 193/256,
  // but it has no local-veto authority and must not hide the supported tile.
  add_red_pixel_delta(current, 96u, 80u, 0.21f);
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );
  add_red_pixel_delta(current, 0u, 12u, 0.21f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ReceiptWritesExactIndirectShapes) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto expect_pad_dispatch = [&](bool enabled) {
    decision_words_t pad {};
    ASSERT_TRUE(fixture.read_pad_dispatch(pad, error)) << error;
    using arg = models::near_identical_gpu_decision_word_e;
    EXPECT_EQ(pad[word(arg::infer_one_x)], enabled ? 1u : 0u);
    EXPECT_EQ(pad[word(arg::infer_grid16_x)], enabled ? 7u : 0u);
    EXPECT_EQ(pad[word(arg::infer_grid16_y)], enabled ? 6u : 1u);
    EXPECT_EQ(pad[word(arg::infer_columns_x)], enabled ? 14u : 0u);
    EXPECT_EQ(pad[word(arg::infer_rows_x)], enabled ? 12u : 0u);
  };
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto input = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer, true, decision, error
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_reduce_x)], 42u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 1u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_y)], 6u);
  // Each limiter group owns eight adjacent columns (112) or rows (96).
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_columns_x)], 14u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_rows_x)], 12u);
  expect_pad_dispatch(false);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 0u);

  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::reuse, true, decision, error
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
  // This request asked for no text work, so a valid reuse and a malformed root agree in every
  // record: the observation records of a reuse are written only for a request that asks.
  const auto expect_no_observation = [&decision]() {
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_without_optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::observation_one_x)], 0u);
  };
  expect_no_observation();
  const auto valid_reuse = decision;
  expect_pad_dispatch(true);

  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer, false, decision, error
  )) << error;
  // The prior valid dispatch must be overwritten even when the receipt is malformed.
  expect_pad_dispatch(false);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
  expect_no_observation();
  for (std::size_t index =
         word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index <= word(models::near_identical_gpu_decision_word_e::reuse_grid16_padding);
       ++index) {
    EXPECT_EQ(decision[index], valid_reuse[index]) << "depth arg word " << index;
  }

  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    decision,
    error,
    request_token + 1u
  )) << error;
  expect_pad_dispatch(false);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedModeSwitchesCompareForceCompareWithoutStaleEvidence) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  std::vector<std::array<float, 4>> source(field_texels);
  for (UINT y = 0u; y < field_height; ++y) {
    for (UINT x = 0u; x < field_width; ++x) {
      source[static_cast<std::size_t>(y) * field_width + x] = {
        static_cast<float>((13u * x + 7u * y) % 251u) / 250.0f,
        static_cast<float>((5u * x + 17u * y) % 241u) / 240.0f,
        static_cast<float>((19u * x + 3u * y) % 239u) / 238.0f,
        1.0f,
      };
    }
  }
  const auto previous = uniform_model_input(0.5f);
  std::vector<float> poisoned_previous(
    3u * field_texels, std::numeric_limits<float>::quiet_NaN()
  );
  constexpr std::array<std::uint32_t, 4u> source_region {
    0u, 0u, field_width, field_height,
  };
  constexpr models::depth_tensor_content_rect_t full_content {
    0u, 0u, field_width, field_height,
  };

  near_identical_gpu_fixture_t::preprocess_result_t compare_before;
  near_identical_gpu_fixture_t::preprocess_result_t canonical;
  near_identical_gpu_fixture_t::preprocess_result_t force;
  near_identical_gpu_fixture_t::preprocess_result_t compare_after;
  ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
    true, source, field_width, field_height, source_region, full_content,
    previous, compare_before, error
  )) << error;
  ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
    false, source, field_width, field_height, source_region, full_content,
    poisoned_previous, canonical, error
  )) << error;
  ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
    true, source, field_width, field_height, source_region, full_content,
    poisoned_previous, force, error, false
  )) << error;
  ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
    true, source, field_width, field_height, source_region, full_content,
    previous, compare_after, error
  )) << error;

  const auto expect_same_outputs = [&] (
                                     const auto &left,
                                     const auto &right
                                   ) {
    ASSERT_EQ(left.tensor.size(), right.tensor.size());
    EXPECT_EQ(
      std::memcmp(
        left.tensor.data(), right.tensor.data(),
        left.tensor.size() * sizeof(float)
      ),
      0
    );
    EXPECT_EQ(left.exclusion, right.exclusion);
  };
  expect_same_outputs(canonical, force);
  expect_same_outputs(compare_before, force);
  expect_same_outputs(compare_before, compare_after);
  for (const auto &tile : force.tiles) {
    EXPECT_EQ(tile, (tile_evidence_t {0u, 0u, 0u, 0u}));
  }
  EXPECT_EQ(compare_before.tiles, compare_after.tiles);
  EXPECT_TRUE(std::ranges::any_of(
    compare_before.tiles,
    [](const tile_evidence_t &tile) { return tile[0] != 0u; }
  ));
}

TEST(HostSbsNearIdenticalDetectorGpuTest, TiledPreprocessMatchesDirectAtExactTwoToOneLetterbox) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = fixture.initialize(error, true);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  constexpr UINT source_width = 260u;
  constexpr UINT source_height = 220u;
  constexpr std::array<std::uint32_t, 4> source_region {17u, 11u, 161u, 177u};
  constexpr models::depth_tensor_content_rect_t tensor_content {20u, 6u, 92u, 89u};
  constexpr std::array<std::uint32_t, 8> expected_domain {
    1u, field_width, field_height, 0u,
    tensor_content.left, tensor_content.top, tensor_content.right, tensor_content.bottom,
  };
  std::vector<std::array<float, 4>> source(source_width * source_height);
  for (UINT y = 0u; y < source_height; ++y) {
    for (UINT x = 0u; x < source_width; ++x) {
      source[y * source_width + x] = {
        static_cast<float>((13u * x + 7u * y) % 251u) / 250.0f,
        static_cast<float>((5u * x + 17u * y) % 241u) / 240.0f,
        static_cast<float>((19u * x + 3u * y) % 239u) / 238.0f,
        1.0f,
      };
    }
  }
  const auto previous = uniform_model_input();

  // Exact 2:1 letterboxing can put a source tap on a shared-tile boundary after rounding.
  for (const bool evidence_enabled : {false, true}) {
    SCOPED_TRACE(evidence_enabled ? "compare" : "force");
    near_identical_gpu_fixture_t::preprocess_result_t direct;
    near_identical_gpu_fixture_t::preprocess_result_t tiled;
    ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
      true, source, source_width, source_height, source_region, tensor_content,
      previous, direct, error, evidence_enabled, false, true
    )) << error;
    ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
      true, source, source_width, source_height, source_region, tensor_content,
      previous, tiled, error, evidence_enabled, true, true
    )) << error;
    ASSERT_EQ(direct.tensor.size(), tiled.tensor.size());
    EXPECT_EQ(std::memcmp(direct.tensor.data(), tiled.tensor.data(), direct.tensor.size() * sizeof(float)), 0)
      << "exact 2:1 letterboxed NCHW differs at the tiled producer";
    EXPECT_EQ(direct.domain, expected_domain);
    EXPECT_EQ(tiled.domain, expected_domain);
    EXPECT_EQ(tiled.tiles, direct.tiles);
    if (evidence_enabled) {
      EXPECT_TRUE(std::ranges::any_of(direct.tiles, [](const auto &tile) { return tile[0] != 0u; }));
    } else {
      EXPECT_EQ(direct.tiles, (tile_records_t {}));
    }
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedPreprocessMatchesCanonicalAndSpecializedOracle) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  constexpr UINT source_width = 144u;
  constexpr UINT source_height = 112u;
  std::vector<std::array<float, 4>> source(source_width * source_height);
  for (UINT y = 0u; y < source_height; ++y) {
    for (UINT x = 0u; x < source_width; ++x) {
      const auto index = y * source_width + x;
      source[index] = {
        static_cast<float>((x * 17u + y * 3u) % 251u) / 250.0f,
        static_cast<float>((x * 5u + y * 19u) % 241u) / 240.0f,
        static_cast<float>((x * 11u + y * 7u) % 239u) / 238.0f,
        1.0f,
      };
    }
  }
  auto previous = uniform_model_input(0.5f);
  add_red_pixel_delta(previous, 3u, 5u, 0.20f);
  add_red_pixel_delta(previous, 48u, 31u, 1.0f / 64.0f);
  previous[2u * field_texels + 73u * field_width + 91u] =
    std::numeric_limits<float>::quiet_NaN();

  struct parity_case_t {
    const char *label;
    std::array<std::uint32_t, 4> source_region;
    models::depth_tensor_content_rect_t tensor_content;
  };
  constexpr std::array cases {
    parity_case_t {
      "full texture",
      {0u, 0u, source_width, source_height},
      {0u, 0u, field_width, field_height},
    },
    parity_case_t {
      "translated source ROI",
      {16u, 8u, 16u + field_width, 8u + field_height},
      {0u, 0u, field_width, field_height},
    },
    parity_case_t {
      "translated ROI with small one-pass tensor padding",
      {16u, 8u, 16u + field_width, 8u + field_height},
      {2u, 1u, field_width - 2u, field_height - 1u},
    },
    parity_case_t {
      "translated ROI with specialized tensor padding",
      {16u, 8u, 16u + field_width, 8u + field_height},
      {7u, 5u, 104u, 86u},
    },
    parity_case_t {
      "invalid reset domain",
      {16u, 8u, 16u + field_width, 8u + field_height},
      {0u, 0u, 0u, 0u},
    },
    parity_case_t {
      "malformed retained source",
      {source_width - 1u, 0u, source_width + 1u, source_height},
      {0u, 0u, field_width, field_height},
    },
    parity_case_t {
      "zero-area retained source",
      {0u, 0u, 0u, source_height},
      {0u, 0u, field_width, field_height},
    },
  };

  ASSERT_TRUE(fixture.publish_history_owner(
    baseline_frame_id, error, owner_observation_timestamp_us
  )) << error;
  for (const auto &test_case : cases) {
    SCOPED_TRACE(test_case.label);
    for (const bool tiled : {false, true}) {
      SCOPED_TRACE(tiled ? "tiled fused producer" : "direct fused producer");
      near_identical_gpu_fixture_t::preprocess_result_t reference;
      near_identical_gpu_fixture_t::preprocess_result_t fused;
      ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
        false,
        source,
        source_width,
        source_height,
        test_case.source_region,
        test_case.tensor_content,
        previous,
        reference,
        error
      )) << error;
      ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
        true,
        source,
        source_width,
        source_height,
        test_case.source_region,
        test_case.tensor_content,
        previous,
        fused,
        error,
        true,
        tiled
      )) << error;
      ASSERT_EQ(reference.tensor.size(), fused.tensor.size());
      EXPECT_EQ(
        std::memcmp(
          reference.tensor.data(), fused.tensor.data(),
          reference.tensor.size() * sizeof(float)
        ),
        0
      ) << "calibrated NCHW words changed";
      EXPECT_EQ(reference.exclusion, fused.exclusion)
        << "tensor exclusion words changed";
      EXPECT_EQ(reference.tiles, fused.tiles) << "tile evidence changed";

      near_identical_gpu_fixture_t::preprocess_result_t compact;
      ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
        true, source, source_width, source_height, test_case.source_region,
        test_case.tensor_content, previous, compact, error, true, tiled, true
      )) << error;
      ASSERT_EQ(reference.tensor.size(), compact.tensor.size());
      EXPECT_EQ(std::memcmp(reference.tensor.data(), compact.tensor.data(), reference.tensor.size() * sizeof(float)), 0)
        << "compact-domain NCHW words changed";
      EXPECT_EQ(reference.exclusion, compact.exclusion) << "expanded compact domain changed canonical exclusion";
      EXPECT_EQ(reference.tiles, compact.tiles) << "same-dispatch compact evidence changed";
      const auto &region = test_case.source_region;
      constexpr models::depth_tensor_shape_t shape {field_width, field_height};
      const bool domain_valid = region[0u] < region[2u] && region[1u] < region[3u] &&
        region[2u] <= source_width && region[3u] <= source_height && test_case.tensor_content.valid(shape);
      const std::array<std::uint32_t, 8u> expected_domain {
        domain_valid ? 1u : 0u, field_width, field_height, 0u,
        domain_valid ? test_case.tensor_content.left : 0u, domain_valid ? test_case.tensor_content.top : 0u,
        domain_valid ? test_case.tensor_content.right : 0u, domain_valid ? test_case.tensor_content.bottom : 0u,
      };
      EXPECT_EQ(compact.domain, expected_domain) << "producer must overwrite every descriptor word, including invalid domains";

      decision_words_t reference_proposal {};
      decision_words_t fused_proposal {};
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        reference.tiles, reference_proposal, error
      )) << error;
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        fused.tiles, fused_proposal, error
      )) << error;
      EXPECT_EQ(reference_proposal, fused_proposal) << "proposal changed";

      const auto branch = static_cast<models::near_identical_gpu_branch_e>(
        reference_proposal[word(models::near_identical_gpu_decision_word_e::decision)]
      );
      decision_words_t reference_receipt {};
      decision_words_t fused_receipt {};
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        reference.tiles, reference_receipt, error
      )) << error;
      ASSERT_TRUE(fixture.finalize_depth_receipt(
        branch, true, reference_receipt, error
      )) << error;
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        fused.tiles, fused_receipt, error
      )) << error;
      ASSERT_TRUE(fixture.finalize_depth_receipt(
        branch, true, fused_receipt, error
      )) << error;
      EXPECT_EQ(reference_receipt, fused_receipt) << "receipt/indirect args changed";

      decision_words_t reference_malformed {};
      decision_words_t fused_malformed {};
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        reference.tiles,
        reference_malformed,
        error,
        reduction_group_count,
        tile_group_width,
        tile_group_height,
        tile_group_count - 1u
      )) << error;
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        fused.tiles,
        fused_malformed,
        error,
        reduction_group_count,
        tile_group_width,
        tile_group_height,
        tile_group_count - 1u
      )) << error;
      EXPECT_EQ(reference_malformed, fused_malformed)
        << "malformed-shape fail-open transaction changed";
      EXPECT_EQ(
        reference_malformed[word(models::near_identical_gpu_decision_word_e::decision)],
        static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
      );
    }
  }

  // A malformed retained-source rectangle is outside normal host admission. Canonical
  // preprocessing marks every tensor texel excluded; the fused detector must consume that
  // committed exclusion and fail open to inference rather than comparing its zero fill.
  near_identical_gpu_fixture_t::preprocess_result_t malformed_source;
  ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
    true,
    source,
    source_width,
    source_height,
    {source_width - 1u, 0u, source_width + 1u, source_height},
    {0u, 0u, field_width, field_height},
    previous,
    malformed_source,
    error
  )) << error;
  EXPECT_TRUE(std::ranges::all_of(
    malformed_source.exclusion, [](const std::uint32_t value) { return value == 1u; }
  ));
  for (const auto &tile : malformed_source.tiles) {
    EXPECT_EQ(tile, (tile_evidence_t {0u, 0u, 0u, 0u}));
  }
  decision_words_t malformed_source_proposal {};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(
    malformed_source.tiles, malformed_source_proposal, error
  )) << error;
  EXPECT_EQ(
    malformed_source_proposal[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, CompactPreprocessDomainPreservesForceReservedFaultAndZeroDispatch) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  constexpr UINT source_width = 144u, source_height = 112u;
  const std::vector<std::array<float, 4>> source(source_width * source_height, {.25f, .5f, .75f, 1.f});
  const auto previous = uniform_model_input(.25f);
  const std::array<std::uint32_t, 4u> region {16u, 8u, 16u + field_width, 8u + field_height};
  const models::depth_tensor_content_rect_t padded {7u, 5u, 104u, 86u};
  // This padded source spans many groups. Poison the output descriptor before every
  // dispatch; comparison must use each producer lane's result, not another group's store.
  for (const bool tiled : {false, true}) {
    for (const bool evidence : {false, true}) {
      for (const bool reserved_fault : {false, true}) {
        SCOPED_TRACE(tiled);
        SCOPED_TRACE(evidence);
        SCOPED_TRACE(reserved_fault);
        near_identical_gpu_fixture_t::preprocess_result_t legacy, compact;
        ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
          true, source, source_width, source_height, region, padded, previous,
          legacy, error, evidence, tiled, false, false, reserved_fault
        )) << error;
        ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
          true, source, source_width, source_height, region, padded, previous,
          compact, error, evidence, tiled, true, false, reserved_fault
        )) << error;
        ASSERT_EQ(legacy.tensor.size(), compact.tensor.size());
        EXPECT_EQ(std::memcmp(legacy.tensor.data(), compact.tensor.data(), legacy.tensor.size() * sizeof(float)), 0);
        EXPECT_EQ(legacy.exclusion, compact.exclusion);
        EXPECT_EQ(legacy.tiles, compact.tiles);
        const std::array<std::uint32_t, 8u> expected_domain {
          reserved_fault ? 0u : 1u, field_width, field_height, 0u,
          reserved_fault ? 0u : padded.left, reserved_fault ? 0u : padded.top,
          reserved_fault ? 0u : padded.right, reserved_fault ? 0u : padded.bottom,
        };
        EXPECT_EQ(compact.domain, expected_domain);
      }
    }
    near_identical_gpu_fixture_t::preprocess_result_t held;
    ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
      true, source, source_width, source_height, region, padded, previous,
      held, error, true, tiled, true, true
    )) << error;
    std::array<std::uint32_t, 8u> poison;
    poison.fill(0xa5a5a5a5u);
    EXPECT_EQ(held.domain, poison) << "Zero groups cannot manufacture a fresh domain publication";
    EXPECT_TRUE(std::ranges::all_of(held.tensor, [](float value) { return std::bit_cast<std::uint32_t>(value) == 0u; }));
    for (const auto &tile : held.tiles)
      EXPECT_EQ(tile, (tile_evidence_t {0xa5a5a5a5u, 0x5a5a5a5au, 0xdeadbeefu, 0xffffffffu}));
  }
}
