#include <gtest/gtest.h>

#include <tests/fixtures/host_sbs_gpu_completion_receipt.h>

#include <limits>
#include <string>

namespace {
  namespace fixture = host_sbs_gpu_completion_receipt_fixture;
  namespace receipt = models::host_sbs_gpu_completion_receipt;
  namespace graph = cuda_conditional_graph;
  namespace v2 = models::depth_coordinate_v2;

  struct grouped_limiter_shape_t {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t columns;
    std::uint32_t rows;
  };
  constexpr std::array grouped_limiter_shapes {
    grouped_limiter_shape_t {770u, 434u, 97u, 55u},
    grouped_limiter_shape_t {1540u, 868u, 193u, 109u},
  };

  // Makes the receipt's plane state one whose mask and depth are usable, with protected text
  // held at a plane; the condition and the geometry are left as they are.
  void publish_retained_coverage(receipt::snapshot_words_t &words) {
    std::array<std::uint32_t, receipt::parallax_state_word_count> geometry_before;
    std::array<std::uint32_t, receipt::subtitle_condition_word_count> condition_before;
    std::copy_n(words.begin() + receipt::parallax_state_begin, geometry_before.size(), geometry_before.begin());
    std::copy_n(words.begin() + receipt::subtitle_condition_begin, condition_before.size(), condition_before.begin());
    const auto plane_state = receipt::subtitle_plane_begin;
    // The complete 40-word plane state is inside the receipt, before condition and geometry.
    static_assert(receipt::subtitle_plane_word_count == 40u);
    words[plane_state + v2::subtitle_plane_flags_word] = v2::subtitle_plane_current_valid_flag;
    words[plane_state + v2::subtitle_plane_current_slot_mask_word] = 1u;
    words[plane_state + v2::subtitle_plane_adaptive_offset] = 1u;
    words[plane_state + v2::subtitle_plane_adaptive_offset + 3u] = std::bit_cast<std::uint32_t>(0.01f);
    words[plane_state + v2::subtitle_plane_adaptive_offset + 12u] = std::bit_cast<std::uint32_t>(v2::display_budget());
    EXPECT_TRUE(std::equal(geometry_before.begin(), geometry_before.end(), words.begin() + receipt::parallax_state_begin));
    EXPECT_TRUE(std::equal(condition_before.begin(), condition_before.end(), words.begin() + receipt::subtitle_condition_begin));
  }

  void publish_active_condition(receipt::snapshot_words_t &words) {
    const auto plane_state = receipt::subtitle_plane_begin;
    const auto condition = receipt::subtitle_condition_begin;
    words[condition] = v2::subtitle_condition_param_schema;
    words[condition + 1u] = v2::subtitle_condition_param_tag;
    words[plane_state + v2::subtitle_plane_flags_word] = v2::subtitle_plane_current_valid_flag;
    words[plane_state + v2::subtitle_plane_current_slot_mask_word] = 1u;
    words[condition + 2u] = 1u;
    words[condition + 4u] = 2u;
    words[condition + 5u] = words[plane_state + v2::subtitle_plane_adaptive_offset + 3u];
  }

  void publish_zero_condition(receipt::snapshot_words_t &words) {
    std::fill_n(words.begin() + receipt::subtitle_condition_begin,
      receipt::subtitle_condition_word_count, 0u);
    words[receipt::subtitle_condition_begin] = v2::subtitle_condition_param_schema;
    words[receipt::subtitle_condition_begin + 1u] = v2::subtitle_condition_param_tag;
    words[receipt::subtitle_plane_begin + v2::subtitle_plane_flags_word] = 0u;
    words[receipt::subtitle_plane_begin + v2::subtitle_plane_current_slot_mask_word] = 0u;
  }

  // Gives the receipt's geometry a clock, sealed as the fixture seals its own.
  void publish_geometry_clock(receipt::snapshot_words_t &words, const std::uint64_t timestamp_us) {
    v2::state_words_t state {};
    std::copy_n(words.begin() + receipt::parallax_state_begin, state.size(), state.begin());
    state[v2::gain_last_observation_low] = static_cast<std::uint32_t>(timestamp_us);
    state[v2::gain_last_observation_high] = static_cast<std::uint32_t>(timestamp_us >> 32u);
    state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
    std::copy(state.begin(), state.end(), words.begin() + receipt::parallax_state_begin);
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionalInferAuthenticatesNativeGroupedLimiterCounts) {
    for (const auto &shape : grouped_limiter_shapes) {
      SCOPED_TRACE(std::to_string(shape.width) + 'x' + std::to_string(shape.height));
      auto expected = fixture::expected();
      expected.width = shape.width;
      expected.height = shape.height;
      const auto words = fixture::snapshot(expected, graph::branch_e::infer);
      EXPECT_EQ(words[32u], shape.columns);
      EXPECT_EQ(words[36u], shape.rows);
      const auto decoded = receipt::decode(words, expected);
      ASSERT_TRUE(decoded);
      EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::infer);
      EXPECT_TRUE(decoded->depth_cache_authorized());
      EXPECT_TRUE(decoded->subtitle_is_current());
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionalInferRejectsLegacyAndOffByOneLimiterCounts) {
    for (const auto &shape : grouped_limiter_shapes) {
      SCOPED_TRACE(std::to_string(shape.width) + 'x' + std::to_string(shape.height));
      auto expected = fixture::expected();
      expected.width = shape.width;
      expected.height = shape.height;
      const auto good = fixture::snapshot(expected, graph::branch_e::infer);
      ASSERT_TRUE(receipt::decode(good, expected));
      for (const auto bad_columns : {shape.width, shape.columns - 1u, shape.columns + 1u, 0u}) {
        auto words = good;
        words[32u] = bad_columns;
        EXPECT_FALSE(receipt::decode(words, expected)) << "columns=" << bad_columns;
      }
      for (const auto bad_rows : {shape.height, shape.rows - 1u, shape.rows + 1u, 0u}) {
        auto words = good;
        words[36u] = bad_rows;
        EXPECT_FALSE(receipt::decode(words, expected)) << "rows=" << bad_rows;
      }
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionalReuseStillRequiresZeroLimiterCounts) {
    for (const auto &shape : grouped_limiter_shapes) {
      SCOPED_TRACE(std::to_string(shape.width) + 'x' + std::to_string(shape.height));
      auto expected = fixture::expected();
      expected.width = shape.width;
      expected.height = shape.height;
      const auto good = fixture::snapshot(expected, graph::branch_e::reuse);
      EXPECT_EQ(good[32u], 0u);
      EXPECT_EQ(good[36u], 0u);
      const auto decoded = receipt::decode(good, expected);
      ASSERT_TRUE(decoded);
      EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::reuse);
      for (const auto bad_columns : {1u, shape.columns, shape.width}) {
        auto words = good;
        words[32u] = bad_columns;
        EXPECT_FALSE(receipt::decode(words, expected)) << "columns=" << bad_columns;
      }
      for (const auto bad_rows : {1u, shape.rows, shape.height}) {
        auto words = good;
        words[36u] = bad_rows;
        EXPECT_FALSE(receipt::decode(words, expected)) << "rows=" << bad_rows;
      }
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ReuseKeepsItsDepthOwnerAndObservesItsOwnSubtitle) {
    const auto expected = fixture::expected();
    const auto words = fixture::snapshot(expected);
    const auto decoded = receipt::decode(words, expected);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::reuse);
    EXPECT_TRUE(decoded->depth_cache_authorized());
    EXPECT_EQ(decoded->depth_owner_frame_id, expected.baseline_frame_id);
    EXPECT_NE(decoded->depth_owner_frame_id, expected.frame_id);
    // The depth is the kept one; the text is this frame's, observed by the mask network.
    EXPECT_EQ(decoded->subtitle, receipt::subtitle_disposition_e::optional_text_mask);
    EXPECT_TRUE(decoded->subtitle_is_current());
    EXPECT_EQ(decoded->subtitle_frame_id, expected.frame_id);
    EXPECT_NE(decoded->subtitle_frame_id, decoded->depth_owner_frame_id);
    EXPECT_TRUE(receipt::matches_publication(*decoded, expected));
    // Its three proof records: the mask network's child ran (208) and an observation completed
    // (240), not one without the network (224).
    EXPECT_EQ(words[52u], 1u);
    EXPECT_EQ(words[56u], 0u);
    EXPECT_EQ(words[60u], 1u);
    // The plane carries this frame's clock and the geometry the kept depth's.
    EXPECT_EQ(
      models::host_sbs_gpu_trace::join_u64(
        words[receipt::subtitle_plane_begin + v2::subtitle_plane_observation_timestamp_offset],
        words[receipt::subtitle_plane_begin + v2::subtitle_plane_observation_timestamp_offset + 1u]),
      expected.observation_timestamp_us);
    EXPECT_EQ(
      models::host_sbs_gpu_trace::join_u64(
        words[receipt::parallax_state_begin + v2::gain_last_observation_low],
        words[receipt::parallax_state_begin + v2::gain_last_observation_high]),
      decoded->depth_owner_timestamp_us);
    EXPECT_LT(decoded->depth_owner_timestamp_us, expected.observation_timestamp_us);
  }

  TEST(HostSbsGpuCompletionReceipt, ReuseDoesNotExpireItsAuthenticatedDepthOwner) {
    constexpr std::uint64_t owner_timestamp_us = 1'000'000u;
    for (const auto work : {graph::work_flag_e::optional_text_mask, graph::work_flag_e::subtitle_observation}) {
      for (const auto gap : std::array<std::uint64_t, 3u> {3u, 65'536u, std::uint64_t {1u} << 40u}) {
        SCOPED_TRACE(gap);
        auto expected = fixture::expected(work);
        expected.frame_id = expected.baseline_frame_id + gap;
        expected.publication_sequence = gap;
        expected.observation_timestamp_us = owner_timestamp_us + gap * 60'000u;
        auto words = fixture::snapshot(expected);
        // The depth owner and its geometry keep their old clock; the plane keeps this frame's.
        fixture::put_u64(words, receipt::history_owner_begin + 8u, owner_timestamp_us);
        publish_geometry_clock(words, owner_timestamp_us);
        const auto kept = receipt::decode(words, expected);
        ASSERT_TRUE(kept);
        EXPECT_TRUE(kept->depth_cache_authorized());
        EXPECT_EQ(kept->depth, receipt::depth_disposition_e::reuse);
        EXPECT_EQ(kept->depth_owner_frame_id, expected.baseline_frame_id);
        EXPECT_EQ(kept->depth_owner_timestamp_us, owner_timestamp_us);
        EXPECT_EQ(kept->subtitle, work == graph::work_flag_e::optional_text_mask ?
          receipt::subtitle_disposition_e::optional_text_mask : receipt::subtitle_disposition_e::abstention);
        EXPECT_EQ(kept->subtitle_frame_id, expected.frame_id);
        EXPECT_TRUE(kept->subtitle_is_current());
        // A plane that names the depth owner's clock is not this frame's observation.
        fixture::put_u64(words, receipt::subtitle_plane_begin + v2::subtitle_plane_observation_timestamp_offset, owner_timestamp_us);
        EXPECT_FALSE(receipt::decode(words, expected));
      }
    }
  }

  TEST(HostSbsGpuCompletionReceipt, InferWithoutHistoryAdvanceCannotCreateAnOwner) {
    const auto expected = fixture::expected(graph::work_flag_e::optional_text_mask);
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    words[receipt::history_owner_begin] = 0u;
    words[receipt::depth_frame_state_begin + 3u] = std::bit_cast<std::uint32_t>(0.0f);
    const auto decoded = receipt::decode(words, expected);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::infer);
    EXPECT_FALSE(decoded->depth_owner_valid);
    EXPECT_FALSE(decoded->depth_cache_authorized());
    EXPECT_EQ(decoded->depth_owner_frame_id, 0u);
    EXPECT_TRUE(decoded->subtitle_is_current());
  }

  TEST(HostSbsGpuCompletionReceipt, CollapsedGeometryClearsCurrentSlotsWithZeroConditioning) {
    const auto expected = fixture::expected(graph::work_flag_e::optional_text_mask);
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    auto state = v2::state_initial_words;
    std::copy_n(words.begin() + receipt::parallax_state_begin, state.size(), state.begin());
    // Match an established camera after a collapsed current depth observation: its plane holds,
    // frame authorization and timing are disarmed, and no comparison-history owner is published.
    state[v2::frame_valid] = std::bit_cast<std::uint32_t>(0.0f);
    state[v2::renderer_authorization_bits] = 0u;
    state[v2::gain_last_observation_low] = static_cast<std::uint32_t>(expected.observation_timestamp_us);
    state[v2::gain_last_observation_high] = static_cast<std::uint32_t>(expected.observation_timestamp_us >> 32u);
    state[v2::gain_clock_armed] = 0u;
    state[v2::gain_target_zero] = 0u;
    state[v2::gain_target_inverse_scale] = 0u;
    state[v2::gain_target_nearest] = 0u;
    state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
    ASSERT_TRUE(v2::parallax_state_words_are_authenticated(state, expected.raw_coordinate_scale, expected.joint_plane_mode));
    std::copy(state.begin(), state.end(), words.begin() + receipt::parallax_state_begin);
    words[receipt::history_owner_begin] = 0u;
    words[receipt::depth_frame_state_begin + 3u] = std::bit_cast<std::uint32_t>(0.0f);
    publish_zero_condition(words);
    ASSERT_TRUE(receipt::decode(words, expected));  // Invalid geometry itself is a valid receipt.

    publish_retained_coverage(words);
    EXPECT_FALSE(receipt::decode(words, expected));  // Protected text cannot survive invalid geometry.
    publish_zero_condition(words);
    const auto decoded = receipt::decode(words, expected);
    EXPECT_TRUE(decoded);  // The shader copies exact Base and publishes SCP4 with zero payload.
    if (decoded) {
      EXPECT_FALSE(decoded->geometry_valid);
      EXPECT_FALSE(decoded->depth_cache_authorized());
      EXPECT_TRUE(decoded->subtitle_is_current());
    }

    // An unavailable geometry publication must never authenticate a forged active conditioner.
    publish_active_condition(words);
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, CurrentCoverageRequiresTheGeometryOwnerClockOnBothBranches) {
    const auto expected = fixture::expected();
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      SCOPED_TRACE(branch == graph::branch_e::infer ? "inferred depth" : "kept depth");
      auto words = fixture::snapshot(expected, branch);
      publish_retained_coverage(words);
      publish_active_condition(words);
      const auto active = receipt::decode(words, expected);
      ASSERT_TRUE(active);
      EXPECT_TRUE(active->depth_cache_authorized());
      EXPECT_TRUE(active->subtitle_is_current());
      const auto geometry_time = models::host_sbs_gpu_trace::join_u64(
        words[receipt::parallax_state_begin + v2::gain_last_observation_low],
        words[receipt::parallax_state_begin + v2::gain_last_observation_high]);
      EXPECT_EQ(geometry_time, active->depth_owner_timestamp_us);
      if (branch == graph::branch_e::reuse) {
        // The text is this frame's, but the scene it is held against is the kept one: a geometry
        // clock that names this frame is not the depth owner's.
        ASSERT_NE(geometry_time, expected.observation_timestamp_us);
        auto current_clock = words;
        publish_geometry_clock(current_clock, expected.observation_timestamp_us);
        EXPECT_FALSE(receipt::decode(current_clock, expected));
      }

      // A complete valid seal for an older observation still lacks current conditioning authority.
      auto state = v2::state_initial_words;
      std::copy_n(words.begin() + receipt::parallax_state_begin, state.size(), state.begin());
      state[v2::gain_last_observation_low] = static_cast<std::uint32_t>(geometry_time - 1u);
      state[v2::gain_last_observation_high] = static_cast<std::uint32_t>((geometry_time - 1u) >> 32u);
      state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
      ASSERT_TRUE(v2::parallax_state_words_are_authenticated(state, expected.raw_coordinate_scale, expected.joint_plane_mode));
      std::copy(state.begin(), state.end(), words.begin() + receipt::parallax_state_begin);
      EXPECT_FALSE(receipt::decode(words, expected));
      publish_zero_condition(words);
      EXPECT_TRUE(receipt::decode(words, expected));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, CurrentCoverageRequiresZeroReservedIdentityWordsOnBothBranches) {
    const auto expected = fixture::expected();
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      SCOPED_TRACE(branch == graph::branch_e::infer ? "inferred depth" : "kept depth");
      auto words = fixture::snapshot(expected, branch);
      publish_retained_coverage(words);
      publish_active_condition(words);
      ASSERT_TRUE(receipt::decode(words, expected));
      // Mandatory geometry and plane_state words own this relation. Diagnostic depth-health bytes
      // deliberately remain unchanged, so they cannot supply or revoke functional authority.
      words[receipt::parallax_state_begin + v2::control_reserved_0] = 1u;
      EXPECT_FALSE(receipt::decode(words, expected));
      publish_zero_condition(words);
      EXPECT_TRUE(receipt::decode(words, expected));
      words[receipt::parallax_state_begin + v2::control_reserved_0] = 0u;
      words[receipt::subtitle_plane_begin + v2::subtitle_plane_identity_reserved_word] = 1u;
      publish_active_condition(words);
      EXPECT_FALSE(receipt::decode(words, expected));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, CurrentActiveCoverageUsesV2ValidityWithoutNormalizationAuthority) {
    const auto expected = fixture::expected(graph::work_flag_e::optional_text_mask);
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    // Signed finite raw depth can initialize V2 while the independent nonnegative normalization
    // population is unavailable. That bars comparison reuse, but does not bar the UI conditioner.
    words[receipt::history_owner_begin] = 0u;
    words[receipt::depth_frame_state_begin + 3u] = std::bit_cast<std::uint32_t>(0.0f);
    ASSERT_EQ(words[receipt::parallax_state_begin + v2::frame_valid], std::bit_cast<std::uint32_t>(1.0f));
    publish_retained_coverage(words);
    publish_active_condition(words);
    const auto decoded = receipt::decode(words, expected);
    ASSERT_TRUE(decoded);
    EXPECT_FALSE(decoded->geometry_valid);
    EXPECT_FALSE(decoded->depth_owner_valid);
    EXPECT_FALSE(decoded->depth_cache_authorized());
    EXPECT_TRUE(decoded->subtitle_is_current());
    publish_zero_condition(words);
    publish_retained_coverage(words);  // Keep the claim of protected text while forging an inactive condition.
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, BothBranchesObserveTheCurrentSubtitleBesideTheirDepthOwner) {
    for (const auto work : {graph::work_flag_e::optional_text_mask, graph::work_flag_e::subtitle_observation}) {
      const auto expected = fixture::expected(work);
      for (const bool optional_child : {true, false}) {
        const auto kept = receipt::decode(fixture::snapshot(expected, graph::branch_e::reuse, optional_child), expected);
        ASSERT_TRUE(kept);
        EXPECT_EQ(kept->subtitle, work == graph::work_flag_e::optional_text_mask && optional_child ?
          receipt::subtitle_disposition_e::optional_text_mask : receipt::subtitle_disposition_e::abstention);
        EXPECT_TRUE(kept->subtitle_is_current());
        EXPECT_EQ(kept->subtitle_frame_id, expected.frame_id);
        EXPECT_EQ(kept->depth_owner_frame_id, expected.baseline_frame_id);
      }
      const auto refreshed = receipt::decode(fixture::snapshot(expected, graph::branch_e::infer, false), expected);
      ASSERT_TRUE(refreshed);
      EXPECT_EQ(refreshed->subtitle, receipt::subtitle_disposition_e::abstention);
      EXPECT_TRUE(refreshed->subtitle_is_current());
      EXPECT_EQ(refreshed->subtitle_frame_id, refreshed->depth_owner_frame_id);
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ReuseRejectsAHistoricalSubtitleOwnerAndTheRetiredHeldShape) {
    auto expected = fixture::expected();
    expected.baseline_frame_id = 7u;
    const auto good = fixture::snapshot(expected);
    const auto decoded = receipt::decode(good, expected);
    ASSERT_TRUE(decoded);
    ASSERT_EQ(decoded->depth_owner_frame_id, 7u);
    ASSERT_EQ(decoded->subtitle_frame_id, expected.frame_id);
    // The plane names this frame: neither the depth owner (7) nor any other frame.
    for (const auto subtitle_frame : {6u, 7u, 8u, 11u, 13u}) {
      auto words = good;
      fixture::put_u64(words, receipt::subtitle_plane_begin + v2::subtitle_plane_frame_offset, subtitle_frame);
      EXPECT_FALSE(receipt::decode(words, expected)) << "subtitle frame " << subtitle_frame;
    }
    // The shape a reuse had while it held the text with the depth: the plane names the depth
    // owner's frame and clock.
    auto held = good;
    fixture::put_u64(held, receipt::subtitle_plane_begin + v2::subtitle_plane_frame_offset, decoded->depth_owner_frame_id);
    fixture::put_u64(held, receipt::subtitle_plane_begin + v2::subtitle_plane_observation_timestamp_offset,
      decoded->depth_owner_timestamp_us);
    EXPECT_FALSE(receipt::decode(held, expected));
    // The same with no observation record at all, as that reuse published it.
    held[52u] = 0u;
    held[56u] = 0u;
    held[60u] = 0u;
    EXPECT_FALSE(receipt::decode(held, expected));
    // A reuse must have completed its observation (240), with the record that fits its receipt.
    for (const auto record : {52u, 60u}) {
      auto words = good;
      words[record] = 0u;
      EXPECT_FALSE(receipt::decode(words, expected)) << "record word " << record;
    }
    auto abstained = good;
    abstained[52u] = 0u;
    abstained[56u] = 1u;
    EXPECT_FALSE(receipt::decode(abstained, expected))
      << "A receipt whose mask network child ran cannot publish the record without the network";
    for (const auto retired_work : {8u, 16u}) {
      const auto invalid = fixture::expected(static_cast<graph::work_flag_e>(retired_work));
      EXPECT_FALSE(receipt::valid_expected(invalid));
      EXPECT_FALSE(receipt::decode(fixture::snapshot(invalid), invalid));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ForcePublicationWithoutSourceTimeDoesNotInventHistoryAuthority) {
    auto expected = fixture::expected(graph::work_flag_e::none, receipt::submission_class_e::force_infer);
    expected.observation_timestamp_us = 0u;
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    words[receipt::history_owner_begin] = 0u;
    const auto decoded = receipt::decode(words, expected);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::infer);
    EXPECT_TRUE(decoded->geometry_valid);
    EXPECT_FALSE(decoded->depth_owner_valid);
    EXPECT_FALSE(decoded->depth_cache_authorized());
    EXPECT_EQ(decoded->depth_owner_timestamp_us, 0u);

    expected.submission_class = receipt::submission_class_e::gpu_undecided;
    expected.baseline_frame_id = expected.frame_id - 1u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, SuppressionDoesNotInventASubtitleObservation) {
    const auto expected = fixture::expected(graph::work_flag_e::none);
    const auto decoded = receipt::decode(fixture::snapshot(expected), expected);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->subtitle, receipt::subtitle_disposition_e::suppressed);
    EXPECT_FALSE(decoded->subtitle_is_current());
    EXPECT_EQ(decoded->subtitle_frame_id, 0u);
    EXPECT_TRUE(decoded->depth_cache_authorized());
  }

  TEST(HostSbsGpuCompletionReceipt, TokenAndFinalizerVerdictsMustMatchTheCompletedUnit) {
    const auto expected = fixture::expected();
    const auto good = fixture::snapshot(expected);
    for (const auto corrupt_word : {2u, 6u, 8u, 12u, 20u, 40u, 52u, 60u}) {
      auto words = good;
      words[corrupt_word] ^= 1u;
      EXPECT_FALSE(receipt::decode(words, expected)) << corrupt_word;
    }
    // Words 44..51 are reserved: a record with any of them set is refused.
    for (std::size_t reserved_word = 44u; reserved_word < 52u; ++reserved_word) {
      EXPECT_EQ(good[reserved_word], 0u) << reserved_word;
      auto words = good;
      words[reserved_word] = 1u;
      EXPECT_FALSE(receipt::decode(words, expected)) << reserved_word;
    }
    auto other = expected;
    ++other.transaction_token;
    EXPECT_FALSE(receipt::decode(good, other));
  }

  TEST(HostSbsGpuCompletionReceipt, HistoryIdentityAndValidityAreRequiredIndependentlyOfBranch) {
    const auto expected = fixture::expected();
    const auto good = fixture::snapshot(expected);
    for (const auto offset : {0u, 1u, 4u, 6u, 7u}) {
      auto words = good;
      words[receipt::history_owner_begin + offset] ^= 1u;
      EXPECT_FALSE(receipt::decode(words, expected)) << offset;
    }
    auto words = good;
    fixture::put_u64(words, receipt::history_owner_begin + 2u, expected.frame_id);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = good;
    fixture::put_u64(words, receipt::history_owner_begin + 8u, expected.observation_timestamp_us + 1u);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = good;
    words[receipt::depth_frame_state_begin + 3u] = 0u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, MalformedParallaxOrMinmaxStateNeverAuthorizesCache) {
    const auto expected = fixture::expected();
    const auto good = fixture::snapshot(expected);
    for (const auto offset : {v2::contract_tag_bits, v2::camera_center_integrity_bits, v2::renderer_authorization_bits}) {
      auto words = good;
      words[receipt::parallax_state_begin + offset] ^= 1u;
      EXPECT_FALSE(receipt::decode(words, expected));
    }
    for (std::size_t offset = 0u; offset < receipt::depth_frame_state_word_count; ++offset) {
      auto words = good;
      words[receipt::depth_frame_state_begin + offset] = std::bit_cast<std::uint32_t>(std::numeric_limits<float>::quiet_NaN());
      EXPECT_FALSE(receipt::decode(words, expected));
    }
    auto words = good;
    words[receipt::depth_frame_state_begin + 3u] = std::bit_cast<std::uint32_t>(3.0f);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = good;
    words[receipt::depth_frame_state_begin + 2u] = 0u;
    EXPECT_FALSE(receipt::decode(words, expected));
    words = good;
    words[receipt::depth_frame_state_begin] = std::bit_cast<std::uint32_t>(2.0f);
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, SubtitleUsesAnalysisGenerationAndRejectsStaleObservation) {
    auto expected = fixture::expected();
    expected.analysis_generation = 0u;  // Full-source domains legitimately use generation zero.
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    ASSERT_TRUE(receipt::decode(words, expected));
    fixture::put_u64(words, receipt::subtitle_plane_begin + v2::subtitle_plane_analysis_generation_offset, expected.domain_tag);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = fixture::snapshot(expected, graph::branch_e::infer);
    fixture::put_u64(words, receipt::subtitle_plane_begin + v2::subtitle_plane_frame_offset, expected.frame_id - 1u);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = fixture::snapshot(expected, graph::branch_e::infer);
    words[receipt::subtitle_plane_begin + 2u] |= 1u << 31u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionPublicationMustMatchFullCurrentController) {
    const auto expected = fixture::expected();
    const auto plane_state = receipt::subtitle_plane_begin;
    const auto condition = receipt::subtitle_condition_begin;
    auto words = fixture::snapshot(expected);
    ASSERT_TRUE(receipt::decode(words, expected));  // Legal empty has schema/tag and zero payload.
    words[condition + 5u] = 1u;
    EXPECT_FALSE(receipt::decode(words, expected));
    words = fixture::snapshot(expected);
    publish_retained_coverage(words);
    publish_active_condition(words);
    ASSERT_TRUE(receipt::decode(words, expected));
    words[condition + 4u] = 1u;
    EXPECT_FALSE(receipt::decode(words, expected));  // No birth or per-pixel fade.
    words[condition + 4u] = 2u;
    words[condition + 5u] ^= 1u;
    EXPECT_FALSE(receipt::decode(words, expected));

    publish_active_condition(words);
    for (const auto offset : {v2::subtitle_plane_reserved_offset,
           v2::subtitle_plane_adaptive_offset + 2u,
           v2::subtitle_plane_adaptive_offset + 12u,
           v2::subtitle_plane_adaptive_offset + 14u}) {
      auto corrupt = words;
      corrupt[plane_state + offset] = 0xffffffffu;
      EXPECT_FALSE(receipt::decode(corrupt, expected));
    }
    // Word 3 says whether a pixel is protected, 0 or 1; 5 is not a value it takes.
    words[plane_state + v2::subtitle_plane_current_slot_mask_word] = 5u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  // The plane state's counts (tail words 13, 14 and 15) are protected pixels of the source
  // picture, so the area they are a share of is the source's width by its height.
  TEST(HostSbsGpuCompletionReceipt, PlaneCountsAreSharesOfTheSourcePicture) {
    const auto expected = fixture::expected();
    constexpr auto tail = receipt::subtitle_plane_begin + v2::subtitle_plane_adaptive_offset;
    const auto source_area = expected.subtitle_domain[0u] * expected.subtitle_domain[1u];
    const auto field_area = expected.subtitle_domain[2u] * expected.subtitle_domain[3u];
    ASSERT_GT(source_area, field_area);
    ASSERT_EQ(source_area % 50u, 0u);
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    publish_retained_coverage(words);
    publish_active_condition(words);
    ASSERT_TRUE(receipt::decode(words, expected));

    // More pixels can be protected than the field has cells, up to every pixel of the picture.
    words[tail + 13u] = field_area + 1u;
    EXPECT_TRUE(receipt::decode(words, expected));
    words[tail + 13u] = source_area;
    EXPECT_TRUE(receipt::decode(words, expected));
    words[tail + 13u] = source_area + 1u;
    EXPECT_FALSE(receipt::decode(words, expected));

    // The pixels no level clears reach the bound's flag (4) only above a fiftieth of the
    // picture's pixels, while they stay under a fifth of the protected ones.
    words[tail + 13u] = source_area;
    words[tail + 14u] = source_area / 50u;
    EXPECT_TRUE(receipt::decode(words, expected));
    words[tail + 14u] = source_area / 50u + 1u;
    EXPECT_FALSE(receipt::decode(words, expected));
    words[tail + 1u] = 4u;
    EXPECT_TRUE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, AbstentionCannotClaimAnExecutedValidEmptyTextMaskRecord) {
    const auto expected = fixture::expected(graph::work_flag_e::subtitle_observation);
    auto words = fixture::snapshot(expected, graph::branch_e::infer, false);
    ASSERT_TRUE(receipt::decode(words, expected));
    words[receipt::subtitle_plane_begin + v2::subtitle_plane_flags_word] = v2::subtitle_plane_current_valid_flag;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, AnObservationOfGivenTextCanProtectItWithoutTheMaskNetwork) {
    auto expected = fixture::expected(graph::work_flag_e::subtitle_observation);
    expected.text_given = true;
    ASSERT_TRUE(receipt::valid_expected(expected));
    // The same root as the mask network's own abstention would have: only the host knows that
    // the text was given.
    auto found = expected;
    found.text_given = false;
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      SCOPED_TRACE(branch == graph::branch_e::infer ? "inferred depth" : "kept depth");
      auto words = fixture::snapshot(expected, branch);
      // The picture shows none of the given text: nothing is protected.
      const auto empty = receipt::decode(words, expected);
      ASSERT_TRUE(empty);
      EXPECT_EQ(empty->subtitle, receipt::subtitle_disposition_e::abstention);
      EXPECT_TRUE(empty->subtitle_is_current());
      EXPECT_FALSE(empty->text_protected);

      // The picture shows it: the observation that ran without the mask network holds text.
      publish_retained_coverage(words);
      publish_active_condition(words);
      EXPECT_EQ(words[56u], 1u);
      EXPECT_EQ(words[52u], 0u);
      const auto held = receipt::decode(words, expected);
      ASSERT_TRUE(held);
      EXPECT_EQ(held->subtitle, receipt::subtitle_disposition_e::abstention);
      EXPECT_EQ(held->subtitle_frame_id, expected.frame_id);
      EXPECT_TRUE(held->subtitle_is_current());
      EXPECT_TRUE(held->text_protected);
      EXPECT_TRUE(receipt::matches_publication(*held, expected));
      // Whether the text was given is part of the publication it answers for.
      EXPECT_FALSE(receipt::matches_publication(*held, found));
      // The same words for a frame whose text was not given: an abstention of the mask network
      // protects nothing.
      EXPECT_FALSE(receipt::decode(words, found));
      if (branch == graph::branch_e::reuse) {
        // Given text is this frame's too: a plane that names the kept depth's frame is refused.
        fixture::put_u64(words, receipt::subtitle_plane_begin + v2::subtitle_plane_frame_offset, held->depth_owner_frame_id);
        EXPECT_FALSE(receipt::decode(words, expected));
      }
    }
  }

  TEST(HostSbsGpuCompletionReceipt, GivenTextAsksOnlyForAnObservationWithoutTheMaskNetwork) {
    for (const auto work : {graph::work_flag_e::optional_text_mask, graph::work_flag_e::none}) {
      SCOPED_TRACE(graph::work_flags_value(work));
      auto expected = fixture::expected(work);
      const auto words = fixture::snapshot(expected);
      ASSERT_TRUE(receipt::decode(words, expected));
      // A root that runs the mask network, or observes nothing, is not one for given text.
      expected.text_given = true;
      EXPECT_FALSE(receipt::valid_expected(expected));
      EXPECT_FALSE(receipt::decode(words, expected));
      receipt::slot_state_t slot;
      EXPECT_FALSE(slot.reserve(expected));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, CurrentHistoryResetMaskIsAnEightBitSubsetOfCurrentSlots) {
    const auto expected = fixture::expected();
    const auto plane_state = receipt::subtitle_plane_begin;
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    publish_retained_coverage(words);
    publish_active_condition(words);
    words[plane_state + v2::subtitle_plane_history_reset_mask_word] = 1u;
    const auto valid = receipt::decode(words, expected);
    ASSERT_TRUE(valid);
    EXPECT_TRUE(valid->subtitle_is_current());
    // This proves header integrity, not the reduction or prior-P witness that produced the bit.
    for (const auto forged : {2u, 256u, 0xffffffffu}) {
      auto corrupt = words;
      corrupt[plane_state + v2::subtitle_plane_history_reset_mask_word] = forged;
      EXPECT_FALSE(receipt::decode(corrupt, expected)) << "mask=" << forged;
    }
    for (auto reserved = v2::subtitle_plane_reserved_offset;
         reserved < v2::subtitle_plane_reserved_offset + v2::subtitle_plane_reserved_word_count; ++reserved) {
      auto corrupt = words;
      corrupt[plane_state + reserved] = 1u;
      EXPECT_FALSE(receipt::decode(corrupt, expected));
    }
    for (const auto malformed : {5u, 6u, 7u, 13u, 14u, 15u, 16u}) {
      auto malformed_warmup = words;
      malformed_warmup[plane_state + v2::subtitle_plane_warmup_word] = malformed;
      EXPECT_FALSE(receipt::decode(malformed_warmup, expected)) << "warmup=" << malformed;
    }
    for (const auto legal : {0u, 1u, 2u, 3u, 4u, 8u, 9u, 10u, 11u, 12u}) {
      auto retired_warmup = words;
      retired_warmup[plane_state + v2::subtitle_plane_warmup_word] = legal;
      EXPECT_EQ(bool(receipt::decode(retired_warmup, expected)), legal == 0u)
        << "only canonical zero remains legal, warmup=" << legal;
    }
    publish_zero_condition(words);
    EXPECT_FALSE(receipt::decode(words, expected)); // A state without protected text cannot carry a reset bit.
    words[plane_state + v2::subtitle_plane_history_reset_mask_word] = 0u;
    EXPECT_TRUE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, ReuseObservationMayCarryAResetMaskForItsOwnFrame) {
    const auto expected = fixture::expected();
    const auto plane_state = receipt::subtitle_plane_begin;
    auto words = fixture::snapshot(expected, graph::branch_e::reuse);
    publish_retained_coverage(words);
    publish_active_condition(words);
    words[plane_state + v2::subtitle_plane_history_reset_mask_word] = 1u;
    const auto kept = receipt::decode(words, expected);
    ASSERT_TRUE(kept);
    EXPECT_EQ(kept->depth, receipt::depth_disposition_e::reuse);
    EXPECT_EQ(kept->subtitle, receipt::subtitle_disposition_e::optional_text_mask);
    EXPECT_EQ(kept->subtitle_frame_id, expected.frame_id);
    EXPECT_TRUE(kept->subtitle_is_current());
    // The same header rule as for an inferred depth: the bit names a protected slot.
    words[plane_state + v2::subtitle_plane_history_reset_mask_word] = 2u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, EqualSourceClockReuseKeepsOriginalDepthOwnerAndObservesItsFrame) {
    const auto expected = fixture::expected();
    auto words = fixture::snapshot(expected);
    // The kept depth's owner carries the same source clock as this frame; the plane already does.
    fixture::put_u64(words, receipt::history_owner_begin + 8u, expected.observation_timestamp_us);
    publish_geometry_clock(words, expected.observation_timestamp_us);
    const auto kept = receipt::decode(words, expected);
    ASSERT_TRUE(kept);
    EXPECT_EQ(kept->depth, receipt::depth_disposition_e::reuse);
    EXPECT_EQ(kept->depth_owner_frame_id, expected.baseline_frame_id);
    EXPECT_EQ(kept->depth_owner_timestamp_us, expected.observation_timestamp_us);
    EXPECT_EQ(kept->subtitle, receipt::subtitle_disposition_e::optional_text_mask);
    EXPECT_EQ(kept->subtitle_frame_id, expected.frame_id);
    EXPECT_TRUE(kept->subtitle_is_current());
    fixture::put_u64(words, receipt::history_owner_begin + 8u, expected.observation_timestamp_us + 1u);
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, RetiredApproachStateCannotAuthorizeProtectionOnEitherBranch) {
    const auto expected = fixture::expected();
    constexpr auto tail = receipt::subtitle_plane_begin + v2::subtitle_plane_adaptive_offset;
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      auto good = fixture::snapshot(expected, branch);
      publish_retained_coverage(good);
      publish_active_condition(good);
      ASSERT_TRUE(receipt::decode(good, expected));
      for (const auto offset : {6u, 7u, 10u}) {
        auto retired = good;
        retired[tail + offset] = 1u;
        EXPECT_FALSE(receipt::decode(retired, expected)) << "retired approach word " << offset;
      }
      auto retired = good;
      retired[tail + 1u] = 9u;  // Former approach flag plus a valid accepted clock.
      fixture::put_u64(retired, tail + 4u, expected.observation_timestamp_us);
      fixture::put_u64(retired, tail + 6u, expected.observation_timestamp_us);
      retired[tail + 10u] = 1u;
      EXPECT_FALSE(receipt::decode(retired, expected));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, CurrentPlaneRequiresExactSourceClockAndCompleteDomain) {
    const auto expected = fixture::expected();
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      const auto good = fixture::snapshot(expected, branch);
      ASSERT_TRUE(receipt::decode(good, expected));
      for (std::size_t index = 0u; index < expected.subtitle_domain.size(); ++index) {
        auto bad = good;
        bad[receipt::subtitle_plane_begin + v2::subtitle_plane_source_extent_offset + index] ^= 1u;
        EXPECT_FALSE(receipt::decode(bad, expected));
      }
      auto bad = good;
      ++bad[receipt::subtitle_plane_begin + v2::subtitle_plane_observation_timestamp_offset];
      EXPECT_FALSE(receipt::decode(bad, expected));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, UnprojectableAbstentionRetainsExactInactiveSourceIdentity) {
    auto expected = fixture::expected(graph::work_flag_e::subtitle_observation,
      receipt::submission_class_e::force_infer);
    expected.subtitle_domain = {1u,1080u,770u,434u,0u,0u,384u,0u,386u,434u};
    const auto words = fixture::snapshot(expected,graph::branch_e::infer);
    const auto decoded = receipt::decode(words,expected);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->subtitle,receipt::subtitle_disposition_e::abstention);
    EXPECT_TRUE(decoded->subtitle_is_current());
    EXPECT_TRUE(decoded->depth_cache_authorized());
    for (const auto offset : {
           v2::subtitle_plane_frame_offset,
           v2::subtitle_plane_analysis_generation_offset,
           v2::subtitle_plane_observation_timestamp_offset,
           v2::subtitle_plane_source_extent_offset,
           v2::subtitle_plane_field_extent_offset,
           // The two reserved words after the field extent.
           v2::subtitle_plane_field_extent_offset + 2u,
           v2::subtitle_plane_field_extent_offset + 3u,
           v2::subtitle_plane_content_offset,
         }) {
      auto stale = words;
      stale[receipt::subtitle_plane_begin + offset] ^= 1u;
      EXPECT_FALSE(receipt::decode(stale,expected)) << offset;
    }
    for (const auto offset : {
           v2::subtitle_plane_flags_word,
           v2::subtitle_plane_current_slot_mask_word,
           v2::subtitle_plane_history_reset_mask_word,
           v2::subtitle_plane_warmup_word,
           v2::subtitle_plane_adaptive_offset,
         }) {
      auto active = words;
      active[receipt::subtitle_plane_begin + offset] = 1u;
      EXPECT_FALSE(receipt::decode(active,expected)) << offset;
    }
    auto active_condition = words;
    active_condition[receipt::subtitle_condition_begin + v2::subtitle_condition_param_active_word] =
      v2::subtitle_condition_param_fully_active_value;
    EXPECT_FALSE(receipt::decode(active_condition,expected));
  }

  TEST(HostSbsGpuCompletionReceipt, InvalidProbeRetainsCurrentUnionWithoutConditioningAuthority) {
    const auto expected = fixture::expected();
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    publish_retained_coverage(words);
    publish_active_condition(words);
    const auto tail = receipt::subtitle_plane_begin + v2::subtitle_plane_adaptive_offset;
    words[tail + 13u] = 1000u;
    words[tail + 15u] = 1u;
    EXPECT_FALSE(receipt::decode(words, expected));  // Invalid Base samples cannot condition.
    std::fill_n(words.begin() + receipt::subtitle_condition_begin + 2u, 4u, 0u);
    ASSERT_TRUE(receipt::decode(words, expected));
    EXPECT_EQ(words[receipt::subtitle_plane_begin + v2::subtitle_plane_current_slot_mask_word], 1u);
    words[receipt::subtitle_condition_begin + 5u] = words[tail + 3u];
    EXPECT_FALSE(receipt::decode(words, expected));  // Inactive target must be positive zero.
  }

  TEST(HostSbsGpuCompletionReceipt, PublicationSequenceRejectsStaleBorrowedResourcesWithRepeatedFrameId) {
    const auto expected = fixture::expected();
    const auto decoded = receipt::decode(fixture::snapshot(expected), expected);
    ASSERT_TRUE(decoded);
    auto current = expected;
    ++current.publication_sequence;
    EXPECT_FALSE(receipt::matches_publication(*decoded, current));
    current = expected;
    ++current.estimator_generation;
    EXPECT_FALSE(receipt::matches_publication(*decoded, current));
    current = expected;
    ++current.analysis_generation;
    EXPECT_FALSE(receipt::matches_publication(*decoded, current));
  }

  TEST(HostSbsGpuCompletionReceipt, BoundedSlotsKeepPendingProofAcrossLateAndStaleCompletions) {
    std::array<receipt::slot_state_t, receipt::slot_count> slots;
    auto expected = fixture::expected();
    for (auto &slot : slots) {
      ASSERT_TRUE(slot.reserve(expected));
      ++expected.publication_sequence;
    }
    for (auto &slot : slots) {
      EXPECT_TRUE(slot.pending());
      EXPECT_FALSE(slot.reserve(expected));
    }
    // A late valid completion retires only its own slot and cannot match the new publication.
    const auto oldest = *slots[0u].expected();
    const auto decoded = slots[0u].retire(fixture::snapshot(oldest), oldest.estimator_generation);
    ASSERT_TRUE(decoded);
    EXPECT_FALSE(receipt::matches_publication(*decoded, expected));
    EXPECT_FALSE(slots[0u].pending());
    ASSERT_TRUE(slots[0u].reserve(expected));
    EXPECT_TRUE(slots[1u].pending());
    EXPECT_TRUE(slots[2u].pending());

    // Resetting an estimator cannot make an unsignalled old slot reusable. Once its event is
    // actually ready, the old generation is discarded instead of publishing stale authority.
    const auto old_generation = *slots[1u].expected();
    auto fresh = expected;
    ++fresh.estimator_generation;
    EXPECT_FALSE(slots[1u].reserve(fresh));
    EXPECT_FALSE(slots[1u].retire(fixture::snapshot(old_generation), fresh.estimator_generation));
    EXPECT_TRUE(slots[1u].reserve(fresh));
  }

  TEST(HostSbsGpuCompletionReceipt, InvalidReadyReceiptFreesItsSlotWithoutPublishingAuthority) {
    receipt::slot_state_t slot;
    const auto expected = fixture::expected();
    ASSERT_TRUE(slot.reserve(expected));
    auto words = fixture::snapshot(expected);
    words[6u] = 0u;
    EXPECT_FALSE(slot.retire(words, expected.estimator_generation));
    EXPECT_FALSE(slot.pending());
    EXPECT_FALSE(slot.retire(words, expected.estimator_generation));
    EXPECT_TRUE(slot.reserve(expected));
  }

  TEST(HostSbsGpuCompletionReceipt, DiagnosticsPreserveCaptureIdentityAndCumulativeCounts) {
    const auto expected = fixture::expected();
    const auto sampled_at = std::chrono::steady_clock::time_point {std::chrono::milliseconds {1234}};
    const auto diagnostics = receipt::decode_diagnostics(fixture::snapshot(expected), expected, true, true, sampled_at);
    EXPECT_FALSE(diagnostics.failed);
    EXPECT_EQ(diagnostics.expected, expected);
    EXPECT_EQ(diagnostics.sampled_at, sampled_at);
    ASSERT_TRUE(diagnostics.depth_health_state);
    ASSERT_TRUE(diagnostics.outcome_counts);
    EXPECT_EQ(*diagnostics.depth_health_state, sbs_adaptive_state::initial_words);
    EXPECT_EQ(diagnostics.outcome_counts->infer, 10u);
    EXPECT_EQ(diagnostics.outcome_counts->reuse, 7u);
    EXPECT_EQ(diagnostics.outcome_counts->invalid, 2u);
  }

  TEST(HostSbsGpuCompletionReceipt, MissingDiagnosticCopiesCannotExposePreviousSlotContents) {
    const auto expected = fixture::expected();
    auto words = fixture::snapshot(expected);
    auto diagnostic = receipt::decode_diagnostics(words, expected, false, false, {});
    EXPECT_FALSE(diagnostic.failed);
    EXPECT_FALSE(diagnostic.depth_health_state);
    EXPECT_FALSE(diagnostic.outcome_counts);
    words[receipt::depth_health_state_begin] ^= 1u;
    words[receipt::outcome_counts_begin] ^= 1u;
    diagnostic = receipt::decode_diagnostics(words, expected, false, false, {});
    EXPECT_FALSE(diagnostic.failed);
    EXPECT_FALSE(diagnostic.depth_health_state);
    EXPECT_FALSE(diagnostic.outcome_counts);
    EXPECT_TRUE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, DiagnosticAndFunctionalFailuresRemainIndependent) {
    const auto expected = fixture::expected();
    const auto good = fixture::snapshot(expected);
    auto words = good;
    words[6u] = 0u;
    EXPECT_FALSE(receipt::decode(words, expected));
    auto diagnostic = receipt::decode_diagnostics(words, expected, true, true, {});
    EXPECT_FALSE(diagnostic.failed);
    EXPECT_TRUE(diagnostic.depth_health_state);
    ASSERT_TRUE(diagnostic.outcome_counts);
    EXPECT_EQ(diagnostic.outcome_counts->invalid, 2u);

    words = good;
    words[receipt::depth_health_state_begin] ^= 1u;
    EXPECT_TRUE(receipt::decode(words, expected));
    diagnostic = receipt::decode_diagnostics(words, expected, true, true, {});
    EXPECT_TRUE(diagnostic.failed);
    EXPECT_FALSE(diagnostic.depth_health_state);
    EXPECT_TRUE(diagnostic.outcome_counts);

    words = good;
    words[receipt::outcome_counts_begin + 1u] ^= 1u;
    EXPECT_TRUE(receipt::decode(words, expected));
    diagnostic = receipt::decode_diagnostics(words, expected, true, true, {});
    EXPECT_TRUE(diagnostic.failed);
    EXPECT_TRUE(diagnostic.depth_health_state);
    EXPECT_FALSE(diagnostic.outcome_counts);
  }

  TEST(HostSbsGpuCompletionReceipt, DepthHealthDiagnosticsUseTheFiniteReservedAndCounterContract) {
    const auto expected = fixture::expected();
    const auto good = fixture::snapshot(expected);
    using sbs_adaptive_state::word_e;
    for (const auto field : {word_e::reserved_3}) {
      auto words = good;
      words[receipt::depth_health_state_begin + sbs_adaptive_state::index(field)] = std::bit_cast<std::uint32_t>(-1.0f);
      const auto diagnostic = receipt::decode_diagnostics(words, expected, true, true, {});
      EXPECT_TRUE(diagnostic.failed);
      EXPECT_FALSE(diagnostic.depth_health_state);
      EXPECT_TRUE(diagnostic.outcome_counts);
      EXPECT_TRUE(receipt::decode(words, expected));
    }
    auto words = good;
    words[receipt::depth_health_state_begin + sbs_adaptive_state::index(word_e::valid_depth_fraction)] =
      std::bit_cast<std::uint32_t>(std::numeric_limits<float>::quiet_NaN());
    EXPECT_FALSE(receipt::decode_diagnostics(words, expected, true, false, {}).depth_health_state);
    words = good;
    words[receipt::depth_health_state_begin + sbs_adaptive_state::index(word_e::empty_raw_count)] =
      std::numeric_limits<std::uint32_t>::max();
    EXPECT_FALSE(receipt::decode_diagnostics(words, expected, true, false, {}).depth_health_state);
  }

  TEST(HostSbsGpuCompletionReceipt, CumulativeDiagnosticsRetainEventsAcrossSkippedReceipts) {
    const auto expected = fixture::expected();
    auto words = fixture::snapshot(expected);
    models::host_sbs_gpu_outcomes::delta_tracker_t tracker;
    auto first = receipt::decode_diagnostics(words, expected, false, true, {});
    ASSERT_TRUE(first.outcome_counts);
    EXPECT_FALSE(tracker.observe(*first.outcome_counts));
    const auto initial = tracker.take_delta();
    EXPECT_EQ(initial.infer, 10u);
    EXPECT_EQ(initial.reuse, 7u);
    EXPECT_EQ(initial.invalid, 2u);
    // The slot ring can skip intermediate snapshots without dropping their GPU-counted events.
    fixture::put_u64(words, receipt::outcome_counts_begin + 2u, 18u);
    fixture::put_u64(words, receipt::outcome_counts_begin + 4u, 23u);
    fixture::put_u64(words, receipt::outcome_counts_begin + 6u, 4u);
    const auto later = receipt::decode_diagnostics(words, expected, false, true, {});
    ASSERT_TRUE(later.outcome_counts);
    EXPECT_FALSE(tracker.observe(*later.outcome_counts));
    const auto delta = tracker.take_delta();
    EXPECT_EQ(delta.infer, 8u);
    EXPECT_EQ(delta.reuse, 16u);
    EXPECT_EQ(delta.invalid, 2u);
  }
}  // namespace
