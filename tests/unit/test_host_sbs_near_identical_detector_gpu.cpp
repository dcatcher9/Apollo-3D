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
  for (std::size_t index = word(models::near_identical_gpu_decision_word_e::infer_one_x);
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
      retired_work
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
    true
  )) << error;
  ASSERT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
  // A proposal writes no dispatch record, whichever branch it names.
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    models::near_identical_proposal_magic
  );
  expect_reserved_words_zero(decision);

  ASSERT_TRUE(fixture.resolve_seeded_tiles(
    quiet_tile_records(), decision, error, tile_group_width, tile_group_height,
    tile_group_count, current_frame_id, current_observation_timestamp_us,
    models::near_identical_work_optional_text_mask, 1u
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
    input, input, health_state(), decision, error, 0u,
    1u, owner_observation_timestamp_us,
    owner_observation_timestamp_us + (std::uint64_t {1} << 32u) + 17u
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
            static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse));

  // An owner at/after the current frame is never a valid comparison baseline.
  for (const auto invalid_owner : {std::uint64_t {0u}, current_frame_id, current_frame_id + 1u}) {
    ASSERT_TRUE(fixture.run_detector(
      input, input, health_state(), decision, error, 0u,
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
  history_result_t owner;
  ASSERT_TRUE(fixture.run_history(
    owner_input.tensor, host_sbs_test::depth_state(), owner, error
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
             candidate.tiles, decision, error,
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

TEST(HostSbsNearIdenticalDetectorGpuTest, ANewDepthKeepsItsPictureAndNamesItAsTheOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto picture = patterned_model_input();
  const auto state = host_sbs_test::depth_state();
  history_result_t result;
  ASSERT_TRUE(fixture.run_history(picture, state, result, error, {
    .expected_work = models::near_identical_work_optional_text_mask,
  })) << error;
  // The last texel lies in a partial dispatch group, and part of the grid is padding.
  EXPECT_EQ(result.previous_model_input, picture);
  const decltype(result.owner) owner {
    models::near_identical_history_owner_contract_tag,
    models::near_identical_history_owner_contract_schema,
    static_cast<std::uint32_t>(baseline_frame_id),
    static_cast<std::uint32_t>(baseline_frame_id >> 32u),
    static_cast<std::uint32_t>(domain_tag),
    static_cast<std::uint32_t>(domain_tag >> 32u),
    field_width,
    field_height,
    static_cast<std::uint32_t>(owner_observation_timestamp_us),
    static_cast<std::uint32_t>(owner_observation_timestamp_us >> 32u),
  };
  EXPECT_EQ(result.owner, owner);
  using health = sbs_adaptive_state::word_e;
  EXPECT_FLOAT_EQ(result.health[sbs_adaptive_state::index(health::depth_ready)], 1.0f);
  EXPECT_FLOAT_EQ(result.health[sbs_adaptive_state::index(health::valid_depth_fraction)], 1.0f);
  // The scale is the root of four times the range: 6 stands for a range of 9.
  EXPECT_FLOAT_EQ(result.health[sbs_adaptive_state::index(health::effective_raw_range_width)], 9.0f);
  EXPECT_FLOAT_EQ(result.health[sbs_adaptive_state::index(health::range_collapsed)], 0.0f);

  // A picture that no later one is compared with writes everything but its copy.
  history_result_t skipped;
  ASSERT_TRUE(fixture.run_history(picture, state, skipped, error, {.skip_input = true})) << error;
  EXPECT_EQ(skipped.previous_model_input, std::vector<float>(picture.size(), held_float));
  EXPECT_EQ(skipped.owner, owner);
  EXPECT_EQ(skipped.health, result.health);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, AKeptPictureWritesNoHistory) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto still = uniform_model_input();
  const auto picture = patterned_model_input();
  decision_words_t decision {};
  const auto run = [&](const models::near_identical_gpu_branch_e branch, const bool valid_receipt,
                       history_result_t &result) {
    return fixture.run_detector(still, still, health_state(), decision, error) &&
           fixture.finalize_depth_receipt(branch, valid_receipt, decision, error) &&
           fixture.run_history(
             picture, host_sbs_test::depth_state(), result, error, {.from_decision = true}
           );
  };
  history_result_t inferred;
  ASSERT_TRUE(run(models::near_identical_gpu_branch_e::infer, true, inferred)) << error;
  EXPECT_EQ(inferred.previous_model_input, picture);
  EXPECT_EQ(inferred.owner[0], models::near_identical_history_owner_contract_tag);

  decltype(inferred.owner) held_owner {};
  held_owner.fill(held_uint);
  for (const bool valid_receipt : {true, false}) {
    SCOPED_TRACE(valid_receipt);
    history_result_t kept;
    ASSERT_TRUE(run(models::near_identical_gpu_branch_e::reuse, valid_receipt, kept)) << error;
    EXPECT_EQ(kept.previous_model_input, std::vector<float>(picture.size(), held_float));
    EXPECT_EQ(kept.owner, held_owner);
    EXPECT_EQ(std::memcmp(kept.health.data(), sbs_adaptive_state::initial_values.data(), sizeof(kept.health)), 0);
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, OnlyAnAuthorisedDepthLeavesAnOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  namespace v2 = models::depth_coordinate_v2;
  const auto picture = patterned_model_input();
  for (const auto word_index : {v2::state_tag, v2::state_authorised}) {
    SCOPED_TRACE(word_index);
    auto state = host_sbs_test::depth_state();
    state[word_index] = 0u;
    history_result_t result;
    ASSERT_TRUE(fixture.run_history(picture, state, result, error)) << error;
    EXPECT_EQ(result.previous_model_input, std::vector<float>(picture.size(), held_float));
    EXPECT_EQ(result.owner[0], 0u);
    EXPECT_EQ(result.owner[1], models::near_identical_history_owner_contract_schema);
    EXPECT_EQ(result.owner[2], static_cast<std::uint32_t>(baseline_frame_id));
    using health = sbs_adaptive_state::word_e;
    EXPECT_EQ(std::bit_cast<std::uint32_t>(
                result.health[sbs_adaptive_state::index(health::empty_raw_count)]), 1u);
    EXPECT_FLOAT_EQ(result.health[sbs_adaptive_state::index(health::depth_ready)], 0.0f);
  }

  // A valid depth whose request is not in order keeps its picture but names no owner.
  auto wrong_health = health_state();
  wrong_health[sbs_adaptive_state::index(sbs_adaptive_state::word_e::contract_tag_bits)] =
    std::bit_cast<float>(sbs_adaptive_state::contract_tag ^ 1u);
  const std::array malformed {
    history_request_t {.frame_id = 0u},
    history_request_t {.observation_timestamp_us = 0u},
    history_request_t {.tensor_content = {0u, 0u, 0u, 0u}},
    history_request_t {.health = wrong_health},
    history_request_t {.stream_frame_delta = 1u},
    history_request_t {.expected_work = 1u << 2u},
  };
  for (std::size_t index = 0u; index < malformed.size(); ++index) {
    SCOPED_TRACE(index);
    history_result_t result;
    ASSERT_TRUE(fixture.run_history(
      picture, host_sbs_test::depth_state(), result, error, malformed[index]
    )) << error;
    EXPECT_EQ(result.previous_model_input, picture);
    EXPECT_EQ(result.owner[0], 0u);
  }

  // The detector takes the word of that record: after an unauthorised depth the same still
  // picture is inferred.
  auto unauthorised = host_sbs_test::depth_state();
  unauthorised[v2::state_authorised] = 0u;
  decision_words_t decision {};
  ASSERT_TRUE(fixture.publish_history_owner(error)) << error;
  ASSERT_TRUE(fixture.resolve_seeded_tiles(quiet_tile_records(), decision, error)) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
            static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse));
  ASSERT_TRUE(fixture.publish_history_owner(error, unauthorised)) << error;
  ASSERT_TRUE(fixture.resolve_seeded_tiles(quiet_tile_records(), decision, error)) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
            static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer));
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

  // The three proof records. The reserved words stay zero through every finalizer run.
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

  // An inferred root.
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

  // A malformed reuse receipt of the same request observes nothing. Its depth
  // records are those of the valid reuse: neither runs a pass of a new depth.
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
         word(models::near_identical_gpu_decision_word_e::infer_one_x);
       index <= word(models::near_identical_gpu_decision_word_e::infer_grid16_padding);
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

  // A forced root whose mask network child is not proved observes the frame without it.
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
  const auto expect_kept = [&](const std::uint32_t kept) {
    decision_words_t dispatch {};
    ASSERT_TRUE(fixture.read_kept_dispatch(dispatch, error)) << error;
    EXPECT_EQ(dispatch[word(models::near_identical_gpu_decision_word_e::infer_one_x)], kept);
  };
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
  expect_kept(0u);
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
         word(models::near_identical_gpu_decision_word_e::infer_one_x);
       index <= word(models::near_identical_gpu_decision_word_e::infer_grid16_padding);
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

  // A kept depth does not hold back the text. An authenticated reuse keeps the previous depth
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
  expect_kept(1u);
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
  expect_kept(1u);

  // A stale token rejects both domains: no observation, no abstention, and no pass of the depth.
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
  expect_kept(0u);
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
      true,
      mode,
      models::near_identical_receipt_magic
    )) << error;
    for (const auto field : {
           models::near_identical_gpu_decision_word_e::infer_one_x,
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
      false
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
  // Four columns in the right edge tile give exactly 64 admitted samples. This
  // isolates the strong veto without exhausting the local medium allowance.
  constexpr models::depth_tensor_content_rect_t region {0u, 0u, 100u, 80u};
  history_result_t owner;
  ASSERT_TRUE(fixture.run_history(
    input, host_sbs_test::depth_state(), owner, error, {.tensor_content = region}
  )) << error;
  auto tiles = classify_model_inputs(input, input, region);
  constexpr UINT supported_tile = tile_group_width - 1u;
  ASSERT_EQ(tiles[supported_tile][0], 64u);
  for (UINT i = 0u; i < 4u; ++i) {
    tiles[i][1] = 32u;  // Keep the independent contrast test quiet.
  }
  tiles[supported_tile] = {64u, 48u, 48u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  tiles[supported_tile] = {64u, 49u, 49u, 0u};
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

  // Distribute changes across all full tiles to isolate the global limits.
  auto current = previous;
  const auto distribute = [&](const UINT count, const float delta) {
    constexpr UINT columns = content.width() / 16u;
    constexpr UINT groups = columns * (content.height() / 16u);
    for (UINT i = 0; i < count; ++i) {
      const UINT tile = i % groups;
      const UINT offset = i / groups;
      add_red_pixel_delta(current, 16u * (tile % columns) + offset % 16u,
                          16u * (tile / columns) + offset / 16u, delta);
    }
  };
  distribute(785u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  current = previous;
  distribute(786u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );

  current = previous;
  // Include medium-only changes so the independent contrast limit is not the deciding one.
  distribute(785u, 0.02f);
  distribute(196u, 0.21f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  current = previous;
  distribute(785u, 0.02f);
  distribute(197u, 0.21f);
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
  // Each tile contributes 96 - 256/4 = 32 medium changes. The sum is
  // exactly the 64-texel allowance. The 1/1 corner contributes nothing.
  for (UINT y = 0u; y < 6u; ++y) {
    for (UINT x = 0u; x < 32u; ++x) {
      add_red_pixel_delta(current, x, y, 0.02f);
    }
  }
  add_red_pixel_delta(current, 96u, 80u, 0.21f);
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );
  add_red_pixel_delta(current, 0u, 6u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, MovingLowContrastSurfaceRefreshesThenReuses) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  auto before = uniform_model_input();
  auto after = before;
  for (UINT y = 16u; y < 32u; ++y) {
    for (UINT x = 16u; x < 32u; ++x) {
      add_red_pixel_delta(before, x, y, 0.08f);
      add_red_pixel_delta(after, x + 16u, y, 0.08f);
    }
  }
  using branch = models::near_identical_gpu_branch_e;
  const auto check = [&](const auto &now, const auto &owner, const branch expected) {
    decision_words_t decision {};
    ASSERT_TRUE(fixture.run_detector(now, owner, health_state(), decision, error)) << error;
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
              static_cast<std::uint32_t>(expected));
  };
  // Only 512/7857 samples change, all below the strong threshold.
  check(after, before, branch::infer);
  check(before, after, branch::infer);
  check(after, after, branch::reuse);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ReceiptWritesExactIndirectShapes) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto expect_kept = [&](const std::uint32_t kept) {
    decision_words_t dispatch {};
    ASSERT_TRUE(fixture.read_kept_dispatch(dispatch, error)) << error;
    using arg = models::near_identical_gpu_decision_word_e;
    EXPECT_EQ(dispatch[word(arg::infer_one_x)], kept);
    EXPECT_EQ(dispatch[word(arg::infer_one_y)], 1u);
    EXPECT_EQ(dispatch[word(arg::infer_one_z)], 1u);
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
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 1u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_y)], 6u);
  expect_kept(0u);

  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::reuse, true, decision, error
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_y)], 1u);
  // This request asked for no text work, so a valid reuse and a malformed root agree in every
  // record: the observation records of a reuse are written only for a request that asks.
  const auto expect_no_observation = [&decision]() {
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_without_optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::observation_one_x)], 0u);
  };
  expect_no_observation();
  const auto valid_reuse = decision;
  expect_kept(1u);

  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer, false, decision, error
  )) << error;
  // The prior valid dispatch must be overwritten even when the receipt is malformed.
  expect_kept(0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_y)], 1u);
  expect_no_observation();
  for (std::size_t index =
         word(models::near_identical_gpu_decision_word_e::infer_one_x);
       index <= word(models::near_identical_gpu_decision_word_e::infer_grid16_padding);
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
  expect_kept(0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_y)], 1u);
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

  ASSERT_TRUE(fixture.publish_history_owner(error)) << error;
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
        << "compact NCHW words changed";
      EXPECT_EQ(reference.tiles, compact.tiles) << "same-dispatch compact evidence changed";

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
        tile_group_width,
        tile_group_height,
        tile_group_count - 1u
      )) << error;
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        fused.tiles,
        fused_malformed,
        error,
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

TEST(HostSbsNearIdenticalDetectorGpuTest, CompactPreprocessMatchesUnderForceAndReservedFault) {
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
  // This padded source spans many groups; the comparison must use each lane's own admission.
  for (const bool tiled : {false, true}) {
    for (const bool evidence : {false, true}) {
      for (const bool reserved_fault : {false, true}) {
        SCOPED_TRACE(tiled);
        SCOPED_TRACE(evidence);
        SCOPED_TRACE(reserved_fault);
        near_identical_gpu_fixture_t::preprocess_result_t legacy, compact;
        ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
          true, source, source_width, source_height, region, padded, previous,
          legacy, error, evidence, tiled, false, reserved_fault
        )) << error;
        ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
          true, source, source_width, source_height, region, padded, previous,
          compact, error, evidence, tiled, true, reserved_fault
        )) << error;
        ASSERT_EQ(legacy.tensor.size(), compact.tensor.size());
        EXPECT_EQ(std::memcmp(legacy.tensor.data(), compact.tensor.data(), legacy.tensor.size() * sizeof(float)), 0);
        EXPECT_EQ(legacy.tiles, compact.tiles);
      }
    }
  }
}
