#include <gtest/gtest.h>

#include <tests/fixtures/host_sbs_gpu_completion_receipt.h>

#include <limits>
#include <string>

namespace {
  namespace fixture = host_sbs_gpu_completion_receipt_fixture;
  namespace receipt = models::host_sbs_gpu_completion_receipt;
  namespace graph = cuda_conditional_graph;
  namespace v2 = models::depth_coordinate_v2;

  struct history_grid_t {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t columns;
    std::uint32_t rows;
  };
  // The groups of 16 x 16 cells in which the comparison picture and its owner are kept.
  constexpr std::array history_grids {
    history_grid_t {770u, 434u, 49u, 28u},
    history_grid_t {1540u, 868u, 97u, 55u},
  };

  // Gives the receipt's geometry another picture's clock.
  void publish_geometry_clock(receipt::snapshot_words_t &words, const std::uint64_t timestamp_us) {
    fixture::put_u64(words, receipt::parallax_state_begin + v2::state_clock_low, timestamp_us);
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionalInferAuthenticatesTheHistoryGrid) {
    for (const auto &shape : history_grids) {
      SCOPED_TRACE(std::to_string(shape.width) + 'x' + std::to_string(shape.height));
      auto expected = fixture::expected();
      expected.width = shape.width;
      expected.height = shape.height;
      const auto words = fixture::snapshot(expected, graph::branch_e::infer);
      EXPECT_EQ(words[24u], shape.columns);
      EXPECT_EQ(words[25u], shape.rows);
      const auto decoded = receipt::decode(words, expected);
      ASSERT_TRUE(decoded);
      EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::infer);
      EXPECT_TRUE(decoded->depth_cache_authorized());
      EXPECT_TRUE(decoded->subtitle_is_current());
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionalInferRejectsAnotherHistoryGrid) {
    for (const auto &shape : history_grids) {
      SCOPED_TRACE(std::to_string(shape.width) + 'x' + std::to_string(shape.height));
      auto expected = fixture::expected();
      expected.width = shape.width;
      expected.height = shape.height;
      const auto good = fixture::snapshot(expected, graph::branch_e::infer);
      ASSERT_TRUE(receipt::decode(good, expected));
      for (const auto bad_columns : {shape.width, shape.columns - 1u, shape.columns + 1u, 0u}) {
        auto words = good;
        words[24u] = bad_columns;
        EXPECT_FALSE(receipt::decode(words, expected)) << "columns=" << bad_columns;
      }
      for (const auto bad_rows : {shape.height, shape.rows - 1u, shape.rows + 1u, 0u}) {
        auto words = good;
        words[25u] = bad_rows;
        EXPECT_FALSE(receipt::decode(words, expected)) << "rows=" << bad_rows;
      }
    }
  }

  TEST(HostSbsGpuCompletionReceipt, ConditionalReuseRequiresAnEmptyHistoryGrid) {
    for (const auto &shape : history_grids) {
      SCOPED_TRACE(std::to_string(shape.width) + 'x' + std::to_string(shape.height));
      auto expected = fixture::expected();
      expected.width = shape.width;
      expected.height = shape.height;
      const auto good = fixture::snapshot(expected, graph::branch_e::reuse);
      EXPECT_EQ(good[24u], 0u);
      EXPECT_EQ(good[25u], 1u);
      const auto decoded = receipt::decode(good, expected);
      ASSERT_TRUE(decoded);
      EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::reuse);
      for (const auto bad_columns : {1u, shape.columns, shape.width}) {
        auto words = good;
        words[24u] = bad_columns;
        EXPECT_FALSE(receipt::decode(words, expected)) << "columns=" << bad_columns;
      }
      for (const auto bad_rows : {0u, shape.rows, shape.height}) {
        auto words = good;
        words[25u] = bad_rows;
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
        words[receipt::identity_begin + 24u],
        words[receipt::identity_begin + 24u + 1u]),
      expected.observation_timestamp_us);
    EXPECT_EQ(
      models::host_sbs_gpu_trace::join_u64(
        words[receipt::parallax_state_begin + v2::state_clock_low],
        words[receipt::parallax_state_begin + v2::state_clock_high]),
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
        fixture::put_u64(words, receipt::identity_begin + 20u, owner_timestamp_us);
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
        fixture::put_u64(words, receipt::identity_begin + 24u, owner_timestamp_us);
        EXPECT_FALSE(receipt::decode(words, expected));
      }
    }
  }

  TEST(HostSbsGpuCompletionReceipt, InferWithoutHistoryAdvanceCannotCreateAnOwner) {
    const auto expected = fixture::expected(graph::work_flag_e::optional_text_mask);
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    words[receipt::history_owner_begin] = 0u;
    const auto decoded = receipt::decode(words, expected);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->depth, receipt::depth_disposition_e::infer);
    EXPECT_FALSE(decoded->depth_owner_valid);
    EXPECT_FALSE(decoded->depth_cache_authorized());
    EXPECT_EQ(decoded->depth_owner_frame_id, 0u);
    EXPECT_TRUE(decoded->subtitle_is_current());
  }

  TEST(HostSbsGpuCompletionReceipt, IdentityRequiresItsOwnFrameDomainAndOwnerClock) {
    const auto expected = fixture::expected();
    for (auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      auto good = fixture::snapshot(expected, branch);
      ASSERT_TRUE(receipt::decode(good, expected));
      for (auto index : {0u, 1u, 2u, 3u, 4u, 6u, 14u, 15u, 20u, 22u, 23u, 24u, 26u, 27u, 28u, 31u}) {
        auto words = good;
        words[receipt::identity_begin + index] ^= 4u;
        EXPECT_FALSE(receipt::decode(words, expected)) << index;
      }
    }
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
      fixture::put_u64(words, receipt::identity_begin + 4u, subtitle_frame);
      EXPECT_FALSE(receipt::decode(words, expected)) << "subtitle frame " << subtitle_frame;
    }
    // The shape a reuse had while it held the text with the depth: the plane names the depth
    // owner's frame and clock.
    auto held = good;
    fixture::put_u64(held, receipt::identity_begin + 4u, decoded->depth_owner_frame_id);
    fixture::put_u64(held, receipt::identity_begin + 24u,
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
    // Words 28..51 are reserved: a record with any of them set is refused.
    for (std::size_t reserved_word = 28u; reserved_word < 52u; ++reserved_word) {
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
    words[receipt::parallax_state_begin + v2::state_authorised] = 0u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, MalformedDepthStateNeverAuthorizesCache) {
    const auto expected = fixture::expected();
    const auto good = fixture::snapshot(expected);
    const auto refuses = [&](const std::size_t offset, const std::uint32_t value) {
      auto words = good;
      words[receipt::parallax_state_begin + offset] = value;
      return !receipt::decode(words, expected);
    };
    for (const auto offset : {v2::state_tag, v2::state_authorised}) {
      EXPECT_TRUE(refuses(offset, v2::contract_tag ^ 1u)) << offset;
    }
    for (auto offset = v2::state_far_end; offset < v2::state_word_count; ++offset) {
      EXPECT_TRUE(refuses(offset, std::bit_cast<std::uint32_t>(std::numeric_limits<float>::quiet_NaN()))) << offset;
      EXPECT_TRUE(refuses(offset, std::bit_cast<std::uint32_t>(std::numeric_limits<float>::infinity()))) << offset;
    }
    EXPECT_TRUE(refuses(v2::state_scale, 0u));
    auto words = good;
    publish_geometry_clock(words, 0u);
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, DepthOfAnotherSettingOrWindowIsRefused) {
    const auto expected = fixture::expected();
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      const auto words = fixture::snapshot(expected, branch);
      ASSERT_TRUE(receipt::decode(words, expected));
      auto other = expected;
      other.depth_setting.front += 0.5f;
      EXPECT_FALSE(receipt::decode(words, other));
      other = expected;
      other.depth_setting.behind = 0.0f;
      EXPECT_FALSE(receipt::decode(words, other));
      other = expected;
      other.window_multiplier = 1.0f;
      EXPECT_FALSE(receipt::decode(words, other));
    }
    auto invalid = expected;
    invalid.depth_setting = {8.0f, 3.0f};
    EXPECT_FALSE(receipt::valid_expected(invalid));
    invalid = expected;
    invalid.window_multiplier = v2::window_multiplier_maximum + 0.1f;
    EXPECT_FALSE(receipt::valid_expected(invalid));
  }

  TEST(HostSbsGpuCompletionReceipt, SubtitleUsesAnalysisGenerationAndRejectsStaleObservation) {
    auto expected = fixture::expected();
    expected.analysis_generation = 0u;  // Full-source domains legitimately use generation zero.
    auto words = fixture::snapshot(expected, graph::branch_e::infer);
    ASSERT_TRUE(receipt::decode(words, expected));
    fixture::put_u64(words, receipt::identity_begin + 6u, expected.domain_tag);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = fixture::snapshot(expected, graph::branch_e::infer);
    fixture::put_u64(words, receipt::identity_begin + 4u, expected.frame_id - 1u);
    EXPECT_FALSE(receipt::decode(words, expected));
    words = fixture::snapshot(expected, graph::branch_e::infer);
    words[receipt::identity_begin + 2u] |= 1u << 31u;
    EXPECT_FALSE(receipt::decode(words, expected));
  }

  TEST(HostSbsGpuCompletionReceipt, AbstentionCannotClaimAnExecutedValidEmptyTextMaskRecord) {
    const auto expected = fixture::expected(graph::work_flag_e::subtitle_observation);
    auto words = fixture::snapshot(expected, graph::branch_e::infer, false);
    ASSERT_TRUE(receipt::decode(words, expected));
    words[receipt::identity_begin + 2] = words[receipt::identity_begin + 23] = 1u;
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
      words[receipt::identity_begin + 2] = words[receipt::identity_begin + 23] = words[receipt::identity_begin + 27] = 1u;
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
        fixture::put_u64(words, receipt::identity_begin + 4u, held->depth_owner_frame_id);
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

  TEST(HostSbsGpuCompletionReceipt, CurrentIdentityRequiresExactSourceClockAndCompleteDomain) {
    const auto expected = fixture::expected();
    for (const auto branch : {graph::branch_e::infer, graph::branch_e::reuse}) {
      const auto good = fixture::snapshot(expected, branch);
      ASSERT_TRUE(receipt::decode(good, expected));
      for (std::size_t index = 0u; index < expected.subtitle_domain.size(); ++index) {
        auto bad = good;
        bad[receipt::identity_begin + std::array {8u,9u,12u,13u,16u,17u,18u,19u}[index]] ^= 1u;
        EXPECT_FALSE(receipt::decode(bad, expected));
      }
      auto bad = good;
      ++bad[receipt::identity_begin + 24u];
      EXPECT_FALSE(receipt::decode(bad, expected));
    }
  }

  TEST(HostSbsGpuCompletionReceipt, UnprojectableAbstentionRetainsExactInactiveSourceIdentity) {
    auto expected = fixture::expected(graph::work_flag_e::subtitle_observation,
      receipt::submission_class_e::force_infer);
    expected.subtitle_domain = {1u,1080u,770u,434u,384u,0u,386u,434u};
    const auto words = fixture::snapshot(expected,graph::branch_e::infer);
    const auto decoded = receipt::decode(words,expected);
    ASSERT_TRUE(decoded);
    EXPECT_TRUE(decoded->subtitle_is_current());
    EXPECT_FALSE(decoded->text_protected);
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

  TEST(HostSbsGpuCompletionReceipt, DelayedDiagnosticsRetainTheSampledDepthSetting) {
    auto current = fixture::expected();
    current.depth_setting = {1.5f, 0.0f};
    receipt::slot_state_t slot;
    ASSERT_TRUE(slot.reserve(current));
    const auto words = fixture::snapshot(current);
    current.depth_setting = {2.5f, 0.0f};
    const auto diagnostics = receipt::decode_diagnostics(words, *slot.expected(), true, true, {});
    EXPECT_FLOAT_EQ(diagnostics.expected.depth_setting.front, 1.5f);
    EXPECT_NE(diagnostics.expected, current);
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
