/**
 * @file tests/unit/test_stream.cpp
 * @brief Test src/stream.*
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <limits>
#include <optional>
#include <src/process.h>
#include <src/session_join_watchdog.h>
#include <src/stream.h>
#include <src/utility.h>
#include <string>
#include <string_view>
#include <vector>

#include "../tests_common.h"

using namespace std::chrono_literals;

static_assert(stream::CONTROL_OUTGOING_MAX_WAIT <= 10ms);

TEST(SourceFrameIdTest, CapabilityValuesAndLegacyZeroAreStable) {
  EXPECT_EQ(platf::platform_caps::source_frame_id_v1, 0x10000000u);
  EXPECT_EQ(stream::CLIENT_FEATURE_SOURCE_FRAME_ID_V1, 0x10u);
  stream::source_frame_id_t source;
  for (std::uint32_t frame = 0; frame < 20; ++frame) {
    EXPECT_EQ(source.next_frame(false, frame, true, false, false), 0u);
  }
  EXPECT_EQ(source.next_frame(true, 20, true, false, false), 1u);
}

TEST(SourceFrameIdTest, OnlyContinuousRetainedInputsKeepTheirToken) {
  stream::source_frame_id_t source;
  const auto first = source.next_frame(true, 1, false, false, false);
  ASSERT_NE(first, 0u);
  for (std::uint32_t frame = 2; frame <= 1000; ++frame) {
    EXPECT_EQ(source.next_frame(true, frame, true, false, false), first);
  }
  // A conversion is fresh even when the capture content clock is unchanged (e.g. cursor motion).
  EXPECT_EQ(source.next_frame(true, 1001, false, false, false), first + 1u);
  EXPECT_EQ(source.next_frame(true, 1002, true, false, false), first + 1u);
}

TEST(SourceFrameIdTest, IdrAndReferenceRecoveryInvalidateRetainedProofOnce) {
  stream::source_frame_id_t source;
  EXPECT_EQ(source.next_frame(true, 1, false, true, true), 1u);
  EXPECT_EQ(source.next_frame(true, 2, true, true, false), 2u);
  EXPECT_EQ(source.next_frame(true, 3, true, false, true), 3u);
  // Multiple reasons to reject reuse still advance only once for this encoded frame.
  EXPECT_EQ(source.next_frame(true, 4, false, true, true), 4u);
  EXPECT_EQ(source.next_frame(true, 5, true, false, false), 4u);
}

TEST(SourceFrameIdTest, MissingRegressedAndDuplicateOutgoingFramesStartNewIdentity) {
  stream::source_frame_id_t source;
  EXPECT_EQ(source.next_frame(true, 10, false, false, false), 1u);
  EXPECT_EQ(source.next_frame(true, 12, true, false, false), 2u);
  EXPECT_EQ(source.next_frame(true, 12, true, false, false), 3u);
  EXPECT_EQ(source.next_frame(true, 11, true, false, false), 4u);
  EXPECT_EQ(source.next_frame(true, 12, true, false, false), 4u);
}

TEST(SourceFrameIdTest, EncoderReplacementCannotReuseTheOldInputWithoutConversion) {
  stream::source_frame_id_t source;
  EXPECT_EQ(source.next_frame(true, 1, video::detail::encoder_input_was_retained(true, false), false, false), 1u);
  EXPECT_EQ(source.next_frame(true, 2, video::detail::encoder_input_was_retained(false, false), false, false), 1u);
  // The replacement encoder's first output can be its dummy prime and must be distinct.
  EXPECT_EQ(source.next_frame(true, 3, video::detail::encoder_input_was_retained(true, false), false, false), 2u);
  EXPECT_EQ(source.next_frame(true, 4, video::detail::encoder_input_was_retained(false, false), false, false), 2u);
  EXPECT_EQ(source.next_frame(true, 5, video::detail::encoder_input_was_retained(false, true), false, false), 3u);
}

TEST(SourceFrameIdTest, TokenWrapSkipsUnknownAndWireFrameWrapRemainsContinuous) {
  stream::source_frame_id_t source;
  for (std::uint32_t frame = 1; frame <= 65535; ++frame) {
    ASSERT_EQ(source.next_frame(true, frame, false, false, false), frame);
  }
  EXPECT_EQ(source.next_frame(true, 65536, false, false, false), 1u);
  EXPECT_EQ(source.next_frame(true, 65537, true, false, false), 1u);

  stream::source_frame_id_t wrapping_frames;
  const auto token = wrapping_frames.next_frame(
    true,
    std::numeric_limits<std::uint32_t>::max(),
    false,
    false,
    false
  );
  EXPECT_EQ(wrapping_frames.next_frame(true, 0, true, false, false), token);
}

TEST(SbsDebugDumpRequestTest, RequiresRuntimeAiOrGameOwnershipAndSessionLatch) {
  EXPECT_TRUE(stream::sbs_debug_dump_request_allowed(video::SBS_AI, true));
  EXPECT_TRUE(stream::sbs_debug_dump_request_allowed(video::SBS_GAME_MONO, true));
  EXPECT_TRUE(stream::sbs_debug_dump_request_allowed(video::SBS_GAME_SBS, true));
  EXPECT_FALSE(stream::sbs_debug_dump_request_allowed(video::SBS_GAME_MONO, false));
  EXPECT_FALSE(stream::sbs_debug_dump_request_allowed(video::SBS_GAME_SBS, false));
  EXPECT_FALSE(stream::sbs_debug_dump_request_allowed(video::SBS_OFF, true));
  EXPECT_FALSE(stream::sbs_debug_dump_request_allowed(video::SBS_AI, false));
  EXPECT_FALSE(stream::sbs_debug_dump_request_allowed(-1, true));
}

TEST(PlatformLaunchGuardTest, SerializesConcurrentLaunchPreparation) {
  std::future<bool> second;
  {
    auto first = stream::session::guard_platform_launch();
    EXPECT_TRUE(first.idle());

    second = std::async(std::launch::async, []() {
      auto guard = stream::session::guard_platform_launch();
      return guard.idle();
    });

    EXPECT_EQ(second.wait_for(20ms), std::future_status::timeout);
  }
  EXPECT_EQ(second.wait_for(1s), std::future_status::ready);
  EXPECT_TRUE(second.get());
}

TEST(PlatformLaunchGuardTest, CommitReleasesLaunchPreparationLock) {
  auto first = stream::session::guard_platform_launch();
  EXPECT_TRUE(first.idle());
  first.commit();

  auto second = std::async(std::launch::async, []() {
    auto guard = stream::session::guard_platform_launch();
    return guard.idle();
  });

  EXPECT_EQ(second.wait_for(1s), std::future_status::ready);
  EXPECT_TRUE(second.get());

  // Accepted HTTP paths may defensively commit during cleanup; this must remain harmless.
  first.commit();
}

TEST(PlatformLaunchGuardTest, ActiveSlotRejectsSecondSessionAndMakesHostNonIdle) {
  ASSERT_TRUE(stream::session::claim_active_slot_for_test());
  auto cleanup = util::fail_guard([]() {
    stream::session::release_active_slot_for_test();
  });

  EXPECT_FALSE(stream::session::claim_active_slot_for_test());

  auto guard = stream::session::guard_platform_launch();
  EXPECT_FALSE(guard.idle());
  EXPECT_FALSE(guard.prepare_new_session());
}

TEST(PlatformLaunchGuardTest, LocalAdmissionDoesNotWaitBehindRemoteLaunchPreparation) {
  using admission_e = stream::session::local_session_admission_e;
  std::future<admission_e> local;
  {
    auto remote = stream::session::guard_platform_launch();
    local = std::async(std::launch::async, []() {
      return stream::session::prepare_local_ar_session(true);
    });
    // Release the remote guard before future destruction even if a regression blocks admission.
    EXPECT_EQ(local.wait_for(1s), std::future_status::ready);
  }
  ASSERT_EQ(local.wait_for(1s), std::future_status::ready);
  EXPECT_EQ(local.get(), admission_e::retry);
}

TEST(PlatformLaunchGuardTest, ActiveRemoteSessionRejectsFreshLocalAdmission) {
  using admission_e = stream::session::local_session_admission_e;
  ASSERT_TRUE(stream::session::claim_active_slot_for_test());
  auto cleanup = util::fail_guard([]() {
    stream::session::release_active_slot_for_test();
  });
  EXPECT_EQ(stream::session::prepare_local_ar_session(true), admission_e::remote_busy);
}

TEST(SessionWorkerStartTest, RollsBackWhenSecondThreadCannotStart) {
  EXPECT_TRUE(stream::session::worker_start_rollback_for_test());
}

TEST(SessionWorkerStartTest, RollsBackEveryPreparedWorkerAtEachConstructionFailure) {
  for (const auto index : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(index);
    EXPECT_TRUE(stream::session::worker_start_rollback_for_test(index));
  }
}

TEST(SessionWorkerStartTest, ControlConnectionGetsFullWindowAfterSlowPlatformPreparation) {
  for (const auto preparation : {0ms, 11500ms, 120000ms}) {
    SCOPED_TRACE(preparation.count());
    const auto result = stream::session::control_registration_after_preparation_for_test(preparation, 10s);
    ASSERT_TRUE(result.workers_prepared);
    EXPECT_EQ(result.expired_before_publication, preparation > 10s);
    EXPECT_EQ(result.clock_samples, 1);
    EXPECT_EQ(result.remaining_ping_budget, 10s);
    EXPECT_EQ(result.ready_workers, 4) << "All four workers must observe registration and its fresh deadline";
  }
}

TEST(SessionWorkerJoinTest, WatchdogStillCoversWorkerShutdown) {
  std::function<void()> expire;
  int expirations = 0;
  bool cancelled = false;
  bool cleaned_up = false;
  stream::detail::join_workers_before_session_cleanup(
    [&]() {
      return stream::detail::session_join_watchdog_t {
        [&](auto callback) {
          expire = std::move(callback);
          return 0;
        },
        [&](auto) {
          cancelled = true;
        },
        [&]() {
          ++expirations;
        },
      };
    },
    [&]() {
      EXPECT_FALSE(cancelled);
      expire();
      EXPECT_EQ(expirations, 1);
    },
    [&]() {
      EXPECT_TRUE(cancelled);
      cleaned_up = true;
    }
  );
  EXPECT_TRUE(cleaned_up);
}

TEST(SessionWorkerJoinTest, DequeuedWatchdogCannotExpireDuringSessionCleanup) {
  std::function<void()> dequeued_expiry;
  int expirations = 0;
  bool cancelled = false;
  bool workers_joined = false;
  stream::detail::join_workers_before_session_cleanup(
    [&]() {
      return stream::detail::session_join_watchdog_t {
        [&](auto callback) {
          // Model a timer already popped by the worker: cancellation cannot recall it.
          dequeued_expiry = std::move(callback);
          return 0;
        },
        [&](auto) {
          cancelled = true;
        },
        [&]() {
          ++expirations;
        },
      };
    },
    [&]() {
      EXPECT_FALSE(cancelled);
      workers_joined = true;
    },
    [&]() {
      EXPECT_TRUE(workers_joined);
      EXPECT_TRUE(cancelled);
      // Display restore or an app's configured undo budget may outlast the former deadline.
      dequeued_expiry();
      EXPECT_EQ(expirations, 0);
    }
  );
  // Its shared state also survives destruction of the join's lexical watchdog owner.
  dequeued_expiry();
  EXPECT_EQ(expirations, 0);
}

TEST(SessionWorkerJoinTest, FinishedModeWorkerCannotExpireWhileMediaWorkersStillJoin) {
  std::function<void()> mode_expiry;
  std::function<void()> media_expiry;
  int mode_expirations = 0;
  int media_expirations = 0;
  {
    const stream::detail::session_join_watchdog_t mode_watchdog {
      [&](auto callback) {
        mode_expiry = std::move(callback);
        return 0;
      },
      [](auto) {},  // An already-dequeued timer cannot be recalled by cancellation.
      [&]() { ++mode_expirations; },
    };
  }
  {
    const stream::detail::session_join_watchdog_t media_watchdog {
      [&](auto callback) {
        media_expiry = std::move(callback);
        return 0;
      },
      [](auto) {},
      [&]() { ++media_expirations; },
    };
    // Each phase has its own budget: a late callback for the completed mode worker
    // cannot kill the host while the independently bounded media join is in progress.
    mode_expiry();
    EXPECT_EQ(mode_expirations, 0);
    media_expiry();
    EXPECT_EQ(media_expirations, 1);
  }
  mode_expiry();
  media_expiry();
  EXPECT_EQ(mode_expirations, 0);
  EXPECT_EQ(media_expirations, 1);
}

TEST(PrimaryDisplayRestoreRetryTest, OnlyRetriesTheSameDisconnectedRetainedProcess) {
  const stream::detail::primary_display_restore_retry_t retry {3, 17};
  using action = stream::detail::primary_display_restore_retry_t::action_e;
  EXPECT_EQ(retry.next_action(3, 17, 17, false, false, true), action::restore);
  // A replacement is protected even before its HTTP launch reservation is published.
  EXPECT_EQ(retry.next_action(3, 29, 17, false, false, true), action::stop);
  EXPECT_EQ(retry.next_action(3, 17, 29, false, false, true), action::stop);
  EXPECT_EQ(retry.next_action(3, 0, 17, false, false, true), action::stop);
  EXPECT_EQ(retry.next_action(3, 17, std::nullopt, false, false, true), action::stop);
}

TEST(PrimaryDisplayRestoreRetryTest, ReconnectAndExpiryCancelAnAlreadyDispatchedRetry) {
  const stream::detail::primary_display_restore_retry_t retry {3, 17};
  using action = stream::detail::primary_display_restore_retry_t::action_e;
  // Even reconnecting to the same retained process invalidates the old generation.
  EXPECT_EQ(retry.next_action(4, 17, 17, false, false, true), action::stop);
  EXPECT_EQ(retry.next_action(3, 17, 17, true, false, true), action::stop);
  EXPECT_EQ(retry.next_action(3, 17, 17, false, false, false), action::stop);
  const stream::detail::primary_display_restore_retry_t unidentified {3, 0};
  EXPECT_EQ(unidentified.next_action(3, 0, 0, false, false, true), action::stop);
}

TEST(PrimaryDisplayRestoreRetryTest, FailedWorkerClaimDelaysRestorationWithoutLosingRetryOwnership) {
  const stream::detail::primary_display_restore_retry_t retry {3, 17};
  using action = stream::detail::primary_display_restore_retry_t::action_e;
  EXPECT_EQ(retry.next_action(3, 17, 17, false, true, true), action::wait);
  EXPECT_EQ(retry.next_action(3, 17, 17, false, false, true), action::restore);
  // A new launch commit or expiry still cancels the waiting callback immediately.
  EXPECT_EQ(retry.next_action(4, 17, 17, false, true, true), action::stop);
  EXPECT_EQ(retry.next_action(3, 17, 17, false, true, false), action::stop);
}

TEST(VideoTransportConfigTests, EnforcesPacketAndFecWireBounds) {
  EXPECT_FALSE(stream::is_valid_video_packet_size(stream::VIDEO_PACKET_SIZE_MIN - 1));
  EXPECT_TRUE(stream::is_valid_video_packet_size(stream::VIDEO_PACKET_SIZE_MIN));
  EXPECT_TRUE(stream::is_valid_video_packet_size(1392));
  EXPECT_TRUE(stream::is_valid_video_packet_size(stream::VIDEO_PACKET_SIZE_MAX));
  EXPECT_FALSE(stream::is_valid_video_packet_size(stream::VIDEO_PACKET_SIZE_MAX + 1));

  EXPECT_FALSE(stream::is_valid_video_transport_config(stream::VIDEO_PACKET_SIZE_MIN - 1, 0));
  EXPECT_TRUE(stream::is_valid_video_transport_config(stream::VIDEO_PACKET_SIZE_MIN, 0));
  EXPECT_TRUE(stream::is_valid_video_transport_config(1392, stream::MIN_REQUIRED_FEC_PACKETS_MAX));
  EXPECT_TRUE(stream::is_valid_video_transport_config(stream::VIDEO_PACKET_SIZE_MAX, 1));
  EXPECT_FALSE(stream::is_valid_video_transport_config(stream::VIDEO_PACKET_SIZE_MAX + 1, 0));
  EXPECT_FALSE(stream::is_valid_video_transport_config(1392, -1));
  EXPECT_FALSE(stream::is_valid_video_transport_config(1392, stream::MIN_REQUIRED_FEC_PACKETS_MAX + 1));
}

TEST(ControlFeedbackPolicyTests, OutgoingQueuesArePolledWithinTenMilliseconds) {
  EXPECT_GT(stream::CONTROL_OUTGOING_MAX_WAIT, 0ms);
  EXPECT_LE(stream::CONTROL_OUTGOING_MAX_WAIT, 10ms);
}

TEST(VideoPacingTests, UsesBitrateFecCadenceAndBoundedBatches) {
  constexpr std::size_t payload_packet_bytes = 1376;
  constexpr std::size_t wire_packet_bytes = 1440;
  constexpr std::size_t estimated_data_packets = 104;
  constexpr std::size_t estimated_wire_packets = 125;

  const auto plan = stream::make_video_pacing_plan(
    104'108,
    90'000,
    estimated_data_packets,
    estimated_wire_packets,
    payload_packet_bytes,
    wire_packet_bytes
  );

  EXPECT_GT(plan.target_wire_bps, 104'108'000);
  EXPECT_LE(plan.target_wire_bps, stream::VIDEO_PACING_MAX_WIRE_BPS);
  EXPECT_GT(plan.packets_per_quantum, 1);
  EXPECT_LE(
    stream::video_pacing_offset(estimated_wire_packets, plan.packets_per_second).count(),
    plan.max_frame_span_ns
  );
  EXPECT_EQ(plan.max_frame_span_ns, plan.frame_interval_ns / 2);
  EXPECT_LE(plan.max_frame_span_ns, 5'555'556);
}

TEST(VideoPacingTests, NinetyFpsFrameSpanIsAtMostHalfAnInterval) {
  const auto plan = stream::make_video_pacing_plan(
    200'000,
    90'000,
    200,
    240,
    1376,
    1440
  );

  EXPECT_EQ(plan.frame_interval_ns, 11'111'111);
  EXPECT_EQ(plan.max_frame_span_ns, 5'555'555);
  EXPECT_LE(plan.max_frame_span_ns, 5'555'556);
}

TEST(VideoPacingTests, LowBitrateThirtyFpsStreamRemainsNegotiatedRateAware) {
  const auto low_rate = stream::make_video_pacing_plan(
    10'000,
    30'000,
    30,
    36,
    1376,
    1440
  );
  EXPECT_GT(low_rate.target_wire_bps, 10'000'000);
  EXPECT_LT(low_rate.target_wire_bps, 30'000'000);
  EXPECT_EQ(low_rate.target_wire_bps, 24'883'201);
  EXPECT_LE(
    stream::video_pacing_offset(36, low_rate.packets_per_second).count(),
    low_rate.max_frame_span_ns
  );
}

TEST(VideoPacingTests, UsesFallbackOnlyForInvalidBitrateAndCapsPathologicalFrames) {
  const auto invalid_bitrate = stream::make_video_pacing_plan(
    0,
    60'000,
    60,
    72,
    1376,
    1440
  );
  EXPECT_GT(invalid_bitrate.target_wire_bps, stream::VIDEO_PACING_FALLBACK_ENCODED_BPS);
  EXPECT_LT(invalid_bitrate.target_wire_bps, stream::VIDEO_PACING_MAX_WIRE_BPS);

  const auto oversized_frame = stream::make_video_pacing_plan(
    1'000'000,
    120'000,
    3410,
    4092,
    1376,
    1440
  );
  EXPECT_EQ(oversized_frame.target_wire_bps, stream::VIDEO_PACING_MAX_WIRE_BPS);
}

TEST(VideoPacingTests, BoundsLateScheduleCatchupToOneQuantum) {
  EXPECT_EQ(stream::video_pacing_rebase_ns(5'000'000, 5'500'000), 0);
  EXPECT_EQ(stream::video_pacing_rebase_ns(5'000'000, 6'000'000), 0);
  EXPECT_EQ(stream::video_pacing_rebase_ns(5'000'000, 25'000'000), 19'000'000);
  EXPECT_EQ(
    5'000'000 + stream::video_pacing_rebase_ns(5'000'000, 25'000'000),
    25'000'000 - stream::VIDEO_PACING_MAX_CATCHUP_NS
  );
}

TEST(VideoPacingTests, RetainsFractionalCadenceAndBoundsQueueAge) {
  EXPECT_EQ(stream::video_frame_interval_ns(60'000), 16'666'666);
  EXPECT_EQ(stream::video_frame_interval_ns(59'940), 16'683'350);
  EXPECT_GT(stream::video_frame_interval_ns(59'940), stream::video_frame_interval_ns(60'000));

  EXPECT_EQ(stream::video_packet_max_queue_age_ns(90'000), 50'000'000);
  EXPECT_EQ(stream::video_packet_max_queue_age_ns(30'000), 99'999'999);
}

TEST(CheckedIntegerParsingTests, RejectsPartialAndOverflowingValues) {
  EXPECT_EQ(util::from_view_checked<int>("1392"), 1392);
  EXPECT_EQ(util::from_view_checked<int>("-1"), -1);
  EXPECT_FALSE(util::from_view_checked<int>(""));
  EXPECT_FALSE(util::from_view_checked<int>("12x"));
  EXPECT_FALSE(util::from_view_checked<int>(" 12"));
  EXPECT_FALSE(util::from_view_checked<int>("+12"));
  EXPECT_FALSE(util::from_view_checked<int>("2147483648"));
  EXPECT_FALSE(util::from_view_checked<int>("999999999999999999999999999999999999"));
}

TEST(ControlPayloadValidationTests, EnforcesOuterPacketBounds) {
  EXPECT_FALSE(stream::is_valid_control_packet_size(sizeof(std::uint16_t) - 1));
  EXPECT_TRUE(stream::is_valid_control_packet_size(sizeof(std::uint16_t)));
  EXPECT_TRUE(stream::is_valid_control_packet_size(stream::CONTROL_PACKET_SIZE_MAX));
  EXPECT_FALSE(stream::is_valid_control_packet_size(stream::CONTROL_PACKET_SIZE_MAX + 1));
}

TEST(ControlPayloadValidationTests, EnforcesEncryptedEnvelopeLength) {
  constexpr auto minimum_length = stream::CONTROL_ENCRYPTED_MIN_LENGTH;

  EXPECT_FALSE(stream::is_valid_encrypted_control_payload(minimum_length + 1, minimum_length - 1));
  EXPECT_TRUE(stream::is_valid_encrypted_control_payload(stream::CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE + minimum_length, minimum_length));
  EXPECT_FALSE(stream::is_valid_encrypted_control_payload(stream::CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE + minimum_length - 1, minimum_length));
  EXPECT_FALSE(stream::is_valid_encrypted_control_payload(stream::CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE + minimum_length + 1, minimum_length));
  EXPECT_TRUE(stream::is_valid_encrypted_control_payload(stream::CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE + std::numeric_limits<std::uint16_t>::max(), std::numeric_limits<std::uint16_t>::max()));
}

TEST(ControlPayloadValidationTests, MinimumEnvelopeAlwaysContainsTheSplitHeader) {
  EXPECT_EQ(
    stream::CONTROL_ENCRYPTED_MIN_LENGTH - stream::CONTROL_ENCRYPTED_SEQUENCE_SIZE,
    stream::CONTROL_GCM_TAG_SIZE + stream::CONTROL_HEADER_V2_SIZE
  );
  EXPECT_FALSE(stream::is_valid_encrypted_control_payload(stream::CONTROL_ENCRYPTED_LENGTH_FIELD_SIZE + stream::CONTROL_ENCRYPTED_MIN_LENGTH - 1, stream::CONTROL_ENCRYPTED_MIN_LENGTH - 1));
}

TEST(ControlPayloadValidationTests, EnforcesDecryptedInnerLength) {
  EXPECT_TRUE(stream::is_valid_decrypted_control_payload(stream::CONTROL_HEADER_V2_SIZE, 0));
  EXPECT_TRUE(stream::is_valid_decrypted_control_payload(stream::CONTROL_HEADER_V2_SIZE + 17, 17));
  EXPECT_FALSE(stream::is_valid_decrypted_control_payload(stream::CONTROL_HEADER_V2_SIZE - 1, 0));
  EXPECT_FALSE(stream::is_valid_decrypted_control_payload(stream::CONTROL_HEADER_V2_SIZE + 17, 16));
  EXPECT_FALSE(stream::is_valid_decrypted_control_payload(stream::CONTROL_HEADER_V2_SIZE + 17, 18));
}

TEST(ControlPayloadValidationTests, RecognizesOnlyTheFixedFrameFecStatusBody) {
  EXPECT_EQ(stream::FRAME_FEC_STATUS_PAYLOAD_SIZE, 21U);
  EXPECT_TRUE(stream::is_valid_frame_fec_status_payload_size(21));
  // Five bytes is the opposite-direction RGB LED body that shares packet type 0x5502.
  EXPECT_FALSE(stream::is_valid_frame_fec_status_payload_size(5));
  EXPECT_FALSE(stream::is_valid_frame_fec_status_payload_size(20));
  EXPECT_FALSE(stream::is_valid_frame_fec_status_payload_size(22));
}

TEST(ControlPayloadValidationTests, EnforcesLiveVideoModeGeometryBounds) {
  EXPECT_TRUE(stream::is_valid_live_video_mode_dimension(1920));
  EXPECT_TRUE(stream::is_valid_live_video_mode_dimension(stream::LIVE_VIDEO_MODE_DIMENSION_MIN));
  EXPECT_TRUE(stream::is_valid_live_video_mode_dimension(stream::LIVE_VIDEO_MODE_DIMENSION_MAX));

  // 4:2:0 subsampling runs through the whole encode path, so odd dimensions are never encodable.
  EXPECT_FALSE(stream::is_valid_live_video_mode_dimension(1921));
  EXPECT_FALSE(stream::is_valid_live_video_mode_dimension(0));
  EXPECT_FALSE(stream::is_valid_live_video_mode_dimension(-1920));
  EXPECT_FALSE(stream::is_valid_live_video_mode_dimension(stream::LIVE_VIDEO_MODE_DIMENSION_MAX + 2));

  // Widths beyond any codec's capability stay valid on the wire: the encode loop caps them, and
  // capping cannot fail where rejecting a creatable mode would deny a deliverable one.
  EXPECT_TRUE(stream::is_valid_live_video_mode_dimension(10240));
}

TEST(ControlPayloadValidationTests, EnforcesLiveVideoModeFrameRateBounds) {
  EXPECT_TRUE(stream::is_valid_live_video_mode_framerate_x100(6000));
  EXPECT_TRUE(stream::is_valid_live_video_mode_framerate_x100(2397));
  EXPECT_TRUE(stream::is_valid_live_video_mode_framerate_x100(2997));
  EXPECT_TRUE(stream::is_valid_live_video_mode_framerate_x100(stream::LIVE_VIDEO_MODE_FRAMERATE_X100_MIN));
  EXPECT_TRUE(stream::is_valid_live_video_mode_framerate_x100(stream::LIVE_VIDEO_MODE_FRAMERATE_X100_MAX));

  EXPECT_FALSE(stream::is_valid_live_video_mode_framerate_x100(0));
  EXPECT_FALSE(stream::is_valid_live_video_mode_framerate_x100(99));
  EXPECT_FALSE(stream::is_valid_live_video_mode_framerate_x100(-6000));
  EXPECT_FALSE(stream::is_valid_live_video_mode_framerate_x100(stream::LIVE_VIDEO_MODE_FRAMERATE_X100_MAX + 1));
}

TEST(AtomicPresentationWireTests, DecodesExactV2GoldenVector) {
  EXPECT_EQ(stream::ATOMIC_PRESENTATION_V2_REQUEST_PAYLOAD_SIZE, 20U);
  EXPECT_EQ(stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE, 28U);
  EXPECT_EQ(stream::ATOMIC_PRESENTATION_VERSION, 2U);

  const std::array<std::uint8_t, 20> v2 {
    0x02,
    0x01,
    0x00,
    0x00,  // version, AI, flags=0
    0xEF,
    0xCD,
    0xAB,
    0x89,  // u32 request id
    0x00,
    0x14,  // source width 5120
    0x70,
    0x08,  // source height 2160
    0x6A,
    0x17,
    0x00,
    0x00,  // 59.94 Hz
    0x50,
    0xC3,
    0x00,
    0x00,  // 50000 kbps
  };
  stream::live_video_mode_wire_request_t request;
  const auto decoded = stream::decode_live_video_mode_request_payload(
    {reinterpret_cast<const char *>(v2.data()), v2.size()},
    request
  );
  ASSERT_EQ(decoded, stream::live_video_mode_request_decode_e::v2);
  EXPECT_EQ(request.protocol_version, stream::ATOMIC_PRESENTATION_VERSION);
  EXPECT_EQ(request.desired_sbs_mode, video::SBS_AI);
  EXPECT_EQ(request.flags, 0);
  EXPECT_EQ(request.request_id, 0x89ABCDEFu);
  EXPECT_EQ(request.source_width, 5120);
  EXPECT_EQ(request.source_height, 2160);
  EXPECT_EQ(request.framerate_x100, 5994u);
  EXPECT_EQ(request.bitrate_kbps, 50000u);
}

TEST(AtomicPresentationWireTests, RejectsEveryNonExactBodyAndUnsupportedVersion) {
  // The retired v1 body was 12 bytes; it is deliberately just another invalid size now.
  for (const std::size_t size : {0U, 12U, 19U, 21U}) {
    std::array<char, 21> bytes {};
    stream::live_video_mode_wire_request_t request;
    EXPECT_EQ(
      stream::decode_live_video_mode_request_payload({bytes.data(), size}, request),
      stream::live_video_mode_request_decode_e::invalid
    ) << "size="
      << size;
  }

  std::array<char, stream::ATOMIC_PRESENTATION_V2_REQUEST_PAYLOAD_SIZE> future {};
  future[0] = 3;
  stream::live_video_mode_wire_request_t request;
  EXPECT_EQ(
    stream::decode_live_video_mode_request_payload(
      {future.data(), future.size()},
      request
    ),
    stream::live_video_mode_request_decode_e::unsupported_version
  );
  EXPECT_EQ(request.protocol_version, 3);
}

TEST(AtomicPresentationNegotiationTests, PublishesMatchingHostAndClientFeatureBits) {
  EXPECT_EQ(stream::CLIENT_FEATURE_ATOMIC_PRESENTATION_V2, 0x08u);
  EXPECT_EQ(platf::platform_caps::atomic_presentation_v2, 0x20000000u);
  EXPECT_NE(
    platf::get_capabilities() & platf::platform_caps::atomic_presentation_v2,
    0u
  );
}

TEST(LiveVideoModeAckTests, MapsEveryDisplayOutcomeToItsWireStatus) {
  // A desktop that already presented the geometry still delivers the mode the client asked for,
  // so it must read as success and not as a reason to reconnect.
  EXPECT_EQ(
    stream::live_video_mode_ack_status(proc::live_video_mode_result_e::applied),
    stream::live_video_mode_ack_e::applied
  );
  EXPECT_EQ(
    stream::live_video_mode_ack_status(proc::live_video_mode_result_e::unchanged),
    stream::live_video_mode_ack_e::applied
  );
  EXPECT_EQ(
    stream::live_video_mode_ack_status(proc::live_video_mode_result_e::needs_reconnect),
    stream::live_video_mode_ack_e::rejected_needs_reconnect
  );
  EXPECT_EQ(
    stream::live_video_mode_ack_status(proc::live_video_mode_result_e::failed),
    stream::live_video_mode_ack_e::failed
  );

  // An outcome the mapping does not know must degrade to the retryable status, never to a
  // permanent refusal that would make a client give up on a deliverable mode.
  EXPECT_EQ(
    stream::live_video_mode_ack_status(static_cast<proc::live_video_mode_result_e>(99)),
    stream::live_video_mode_ack_e::failed
  );
}

TEST(LiveVideoModeAckTests, WireStatusValuesAreFrozen) {
  // These numbers are on the wire and are mirrored by the client's Limelight.h. Renumbering them
  // silently changes what an existing client believes happened.
  EXPECT_EQ(static_cast<std::uint16_t>(stream::live_video_mode_ack_e::applied), 0);
  EXPECT_EQ(static_cast<std::uint16_t>(stream::live_video_mode_ack_e::rejected_invalid), 1);
  EXPECT_EQ(static_cast<std::uint16_t>(stream::live_video_mode_ack_e::rejected_needs_reconnect), 2);
  EXPECT_EQ(static_cast<std::uint16_t>(stream::live_video_mode_ack_e::failed), 3);
}

TEST(AtomicPresentationAckTests, EncodesCompleteAppliedStateGoldenVector) {
  const video::effective_video_mode_t effective {
    4096,
    1728,
    5994,
    38000,
    5120,
    2160,
    8192,
    1728,
    video::SBS_AI,
    0x10203040u,
  };
  const auto ack = stream::make_live_video_mode_ack(
    0x89ABCDEFu,
    stream::live_video_mode_ack_e::applied,
    effective
  );
  std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_atomic_presentation_ack_payload(ack, payload));

  const std::uint8_t expected[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE] = {
    0x02,
    0x00,
    0x01,
    0x00,  // version, applied, AI, flags=0
    0xEF,
    0xCD,
    0xAB,
    0x89,  // request id
    0x40,
    0x30,
    0x20,
    0x10,  // applied generation
    0x00,
    0x14,
    0x70,
    0x08,  // source 5120x2160
    0x00,
    0x20,
    0xC0,
    0x06,  // exact encoded 8192x1728
    0x6A,
    0x17,
    0x00,
    0x00,  // 59.94 Hz
    0x70,
    0x94,
    0x00,
    0x00,  // encoder bitrate 38000 kbps
  };
  EXPECT_TRUE(std::equal(std::begin(payload), std::end(payload), std::begin(expected)));

  // The internal per-eye geometry remains available on the effective state, while the wire
  // publishes the unmodified source and exact packed encoder extents.
  EXPECT_EQ(effective.width, 4096);
  EXPECT_EQ(ack.applied_source_width, 5120);
  EXPECT_EQ(ack.applied_encoded_width, 8192);
}

TEST(AtomicPresentationAckTests, RequiresACompleteProvenGeneration) {
  const video::effective_video_mode_t unproven {
    1920,
    1080,
    6000,
    20000,
    1920,
    1080,
    1920,
    1080,
    video::SBS_OFF,
    0,
  };
  const auto ack = stream::make_live_video_mode_ack(
    std::numeric_limits<std::uint32_t>::max(),
    stream::live_video_mode_ack_e::failed,
    unproven
  );
  std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE] {};
  EXPECT_FALSE(stream::encode_atomic_presentation_ack_payload(ack, payload));

  auto proven = unproven;
  proven.generation = 7;
  const auto refusal = stream::make_live_video_mode_ack(
    std::numeric_limits<std::uint32_t>::max(),
    stream::live_video_mode_ack_e::rejected_invalid,
    proven
  );
  ASSERT_TRUE(stream::encode_atomic_presentation_ack_payload(refusal, payload));
  EXPECT_EQ(payload[4], 0xFF);
  EXPECT_EQ(payload[5], 0xFF);
  EXPECT_EQ(payload[6], 0xFF);
  EXPECT_EQ(payload[7], 0xFF);
  EXPECT_EQ(payload[8], 7);  // unchanged current generation on rejection
}

namespace {
  /**
   * Sample live video-mode (0x3008) acknowledgements. Every proof generation reports a distinct
   * geometry, so a test can tell which proof an acknowledgement carries.
   */
  struct live_video_mode_ack_samples_t {
    using kind_t = stream::live_video_mode_ack_kind_t;
    using ack_t = kind_t::ack_t;
    static constexpr const char *name = "LiveVideoMode";

    static video::effective_video_mode_t proof(std::uint32_t generation) {
      const int width = 1280 + 64 * static_cast<int>(generation);
      return {width, 720, 6000, 20000, width, 720, width, 720, video::SBS_OFF, generation};
    }

    static ack_t applied(std::uint32_t request_id, std::uint32_t generation) {
      return stream::make_live_video_mode_ack(request_id, stream::live_video_mode_ack_e::applied, proof(generation));
    }

    static ack_t refused(std::uint32_t request_id, std::uint32_t generation) {
      return stream::make_live_video_mode_ack(request_id, stream::live_video_mode_ack_e::rejected_invalid, proof(generation));
    }

    /** Proven, but its source width does not fit the 16-bit wire field. */
    static ack_t unencodable(std::uint32_t request_id, std::uint32_t generation) {
      auto ack = applied(request_id, generation);
      ack.applied_source_width = 65536;
      return ack;
    }

    static bool fits(const ack_t &ack) {
      std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE];
      return stream::encode_atomic_presentation_ack_payload(ack, payload);
    }

    static std::uint32_t request_id(const ack_t &ack) {
      return static_cast<std::uint32_t>(ack.request_id);
    }

    static bool same_outcome(const ack_t &sent, const ack_t &original) {
      return sent.request_id == original.request_id && sent.status == original.status;
    }

    static bool reports(const ack_t &ack, std::uint32_t generation) {
      const auto expected = proof(generation);
      return ack.applied_generation == generation && ack.applied_source_width == expected.source_width &&
             ack.applied_encoded_width == expected.encoded_width && ack.applied_framerate_x100 == expected.framerateX100 &&
             ack.applied_bitrate_kbps == expected.bitrate && ack.applied_sbs_mode == expected.sbs_mode;
    }
  };

  /** Sample stream gamma (0x300D) acknowledgements, with a distinct white level per proof. */
  struct stream_gamma_ack_samples_t {
    using kind_t = stream::stream_gamma_ack_kind_t;
    using ack_t = kind_t::ack_t;
    static constexpr const char *name = "StreamGamma";

    static video::stream_gamma_snapshot_t proof(std::uint32_t generation) {
      return {video::stream_gamma_mode_e::gamma_2_2, generation, 200.0f + static_cast<float>(generation)};
    }

    static ack_t applied(std::uint32_t request_id, std::uint32_t generation) {
      return {video::stream_gamma_status_e::applied, video::stream_gamma_mode_e::gamma_2_2, request_id, proof(generation)};
    }

    static ack_t refused(std::uint32_t request_id, std::uint32_t generation) {
      return {video::stream_gamma_status_e::rejected_unsupported, video::stream_gamma_mode_e::gamma_2_4, request_id, proof(generation)};
    }

    /** Proven, but its reference white is not a finite wire value. */
    static ack_t unencodable(std::uint32_t request_id, std::uint32_t generation) {
      auto ack = applied(request_id, generation);
      ack.applied.white_nits = std::numeric_limits<float>::quiet_NaN();
      return ack;
    }

    static bool fits(const ack_t &ack) {
      std::uint8_t payload[stream::STREAM_GAMMA_ACK_PAYLOAD_SIZE];
      return stream::encode_stream_gamma_ack_payload(ack, payload);
    }

    static std::uint32_t request_id(const ack_t &ack) {
      return ack.request_id;
    }

    static bool same_outcome(const ack_t &sent, const ack_t &original) {
      return sent.request_id == original.request_id && sent.status == original.status &&
             sent.requested_mode == original.requested_mode;
    }

    static bool reports(const ack_t &ack, std::uint32_t generation) {
      const auto expected = proof(generation);
      return ack.applied.generation == generation && ack.applied.mode == expected.mode &&
             ack.applied.white_nits == expected.white_nits;
    }
  };

  /** Drives proof_deferred_acks_t the way the control thread does, recording what it sends. */
  template<class Samples>
  struct proof_deferred_ack_drain_t {
    using kind_t = typename Samples::kind_t;
    using ack_t = typename kind_t::ack_t;

    stream::proof_deferred_acks_t<kind_t> acks;
    std::deque<ack_t> queued;
    std::uint32_t proven_generation = 0;
    std::vector<ack_t> sent;
    std::vector<std::string> closed;

    bool drain() {
      return acks.drain(
        [&]() -> std::optional<ack_t> {
          if (queued.empty()) {
            return std::nullopt;
          }
          auto ack = queued.front();
          queued.pop_front();
          return ack;
        },
        [&] {
          return Samples::proof(proven_generation);
        },
        [&](const ack_t &ack) {
          if (!Samples::fits(ack)) {
            return false;
          }
          sent.push_back(ack);
          return true;
        },
        [&](std::string_view reason) {
          closed.emplace_back(reason);
        }
      );
    }

    [[nodiscard]] std::vector<std::uint32_t> sent_ids() const {
      std::vector<std::uint32_t> ids;
      for (const auto &ack : sent) {
        ids.push_back(Samples::request_id(ack));
      }
      return ids;
    }
  };

  struct proof_deferred_ack_type_names_t {
    template<class Samples>
    static std::string GetName(int) {
      return Samples::name;
    }
  };
}  // namespace

// Live video mode (0x3008) and stream gamma (0x300D) share one delivery rule; every case runs for
// both types.
template<class Samples>
class ProofDeferredAckDeliveryTest: public ::testing::Test {};

using proof_deferred_ack_types_t = ::testing::Types<live_video_mode_ack_samples_t, stream_gamma_ack_samples_t>;
TYPED_TEST_SUITE(ProofDeferredAckDeliveryTest, proof_deferred_ack_types_t, proof_deferred_ack_type_names_t);

TYPED_TEST(ProofDeferredAckDeliveryTest, DefersOnlyPreProofRefusalsAndFailsClosedOnAnUnprovenApply) {
  using kind_t = typename TypeParam::kind_t;
  EXPECT_EQ(
    stream::classify_proof_deferred_ack<kind_t>(TypeParam::refused(7, 0)),
    stream::proof_deferred_ack_delivery_e::defer_until_initial_proof
  );
  EXPECT_EQ(
    stream::classify_proof_deferred_ack<kind_t>(TypeParam::applied(7, 0)),
    stream::proof_deferred_ack_delivery_e::fail_closed
  );
  EXPECT_EQ(
    stream::classify_proof_deferred_ack<kind_t>(TypeParam::applied(7, 1)),
    stream::proof_deferred_ack_delivery_e::send
  );
  EXPECT_EQ(
    stream::classify_proof_deferred_ack<kind_t>(TypeParam::refused(7, 1)),
    stream::proof_deferred_ack_delivery_e::send
  );
}

TYPED_TEST(ProofDeferredAckDeliveryTest, SendsProvenAcknowledgementsUnchangedInQueueOrder) {
  proof_deferred_ack_drain_t<TypeParam> drain;
  drain.proven_generation = 3;
  drain.queued = {TypeParam::applied(1, 1), TypeParam::refused(2, 2), TypeParam::applied(3, 3)};
  EXPECT_TRUE(drain.drain());
  EXPECT_EQ(drain.sent_ids(), (std::vector<std::uint32_t> {1, 2, 3}));
  ASSERT_EQ(drain.sent.size(), 3u);
  EXPECT_TRUE(TypeParam::reports(drain.sent[0], 1)) << "a proven acknowledgement keeps its own proof";
  EXPECT_TRUE(TypeParam::reports(drain.sent[1], 2));
  EXPECT_TRUE(TypeParam::reports(drain.sent[2], 3));
  EXPECT_TRUE(drain.closed.empty());

  EXPECT_TRUE(drain.drain());
  EXPECT_EQ(drain.sent.size(), 3u) << "an answered acknowledgement is never answered again";
}

TYPED_TEST(ProofDeferredAckDeliveryTest, ARefusalBeforeTheFirstProofWaitsForALateProofAndIsAnsweredOnce) {
  proof_deferred_ack_drain_t<TypeParam> drain;
  const auto first = TypeParam::refused(5, 0);
  const auto second = TypeParam::refused(6, 0);
  drain.queued = {first, second};
  EXPECT_TRUE(drain.drain());
  EXPECT_TRUE(drain.sent.empty());
  EXPECT_EQ(drain.acks.waiting(), 2u);

  EXPECT_TRUE(drain.drain()) << "a missing first proof is not a failure";
  EXPECT_TRUE(drain.sent.empty());
  EXPECT_TRUE(drain.closed.empty());

  drain.proven_generation = 4;
  EXPECT_TRUE(drain.drain());
  EXPECT_EQ(drain.sent_ids(), (std::vector<std::uint32_t> {5, 6}));
  ASSERT_EQ(drain.sent.size(), 2u);
  EXPECT_TRUE(TypeParam::same_outcome(drain.sent[0], first));
  EXPECT_TRUE(TypeParam::same_outcome(drain.sent[1], second));
  EXPECT_TRUE(TypeParam::reports(drain.sent[0], 4)) << "the late proof replaces the missing one";
  EXPECT_TRUE(TypeParam::reports(drain.sent[1], 4));
  EXPECT_EQ(drain.acks.waiting(), 0u);

  EXPECT_TRUE(drain.drain());
  EXPECT_EQ(drain.sent.size(), 2u);
}

TYPED_TEST(ProofDeferredAckDeliveryTest, OverlappingRequestsNeverReportAnOlderGenerationAfterANewerOne) {
  // Request 1 is refused before the first proof. Request 2 is applied by generation 1, and a
  // later rebuild has published generation 2 by the time the control thread drains, when
  // request 3 is refused with a snapshot taken before any proof.
  proof_deferred_ack_drain_t<TypeParam> drain;
  drain.queued = {TypeParam::refused(1, 0)};
  EXPECT_TRUE(drain.drain());
  drain.queued = {TypeParam::applied(2, 1), TypeParam::refused(3, 0)};
  drain.proven_generation = 2;
  EXPECT_TRUE(drain.drain());

  EXPECT_EQ(drain.sent_ids(), (std::vector<std::uint32_t> {2, 1, 3}));
  ASSERT_EQ(drain.sent.size(), 3u);
  EXPECT_TRUE(TypeParam::reports(drain.sent[0], 1));
  EXPECT_TRUE(TypeParam::reports(drain.sent[1], 2));
  EXPECT_TRUE(TypeParam::reports(drain.sent[2], 2));
  EXPECT_TRUE(drain.closed.empty());
}

TYPED_TEST(ProofDeferredAckDeliveryTest, AnAppliedAcknowledgementWithoutProofClosesTheSessionAndSendsNothingMore) {
  using kind_t = typename TypeParam::kind_t;
  proof_deferred_ack_drain_t<TypeParam> drain;
  drain.queued = {TypeParam::refused(1, 0)};
  EXPECT_TRUE(drain.drain());

  drain.proven_generation = 1;
  drain.queued = {TypeParam::applied(2, 1), TypeParam::applied(3, 0), TypeParam::applied(4, 1)};
  EXPECT_FALSE(drain.drain());
  EXPECT_EQ(drain.sent_ids(), (std::vector<std::uint32_t> {2}));
  EXPECT_EQ(drain.closed, (std::vector<std::string> {std::string {kind_t::applied_without_proof_log}}));
  EXPECT_EQ(drain.queued.size(), 1u) << "the closing session stops draining its queue";
  EXPECT_EQ(drain.acks.waiting(), 1u) << "the closing session does not answer what still waits";
}

TYPED_TEST(ProofDeferredAckDeliveryTest, PreProofRefusalsPastTheSessionBoundCloseTheSessionOnce) {
  using kind_t = typename TypeParam::kind_t;
  proof_deferred_ack_drain_t<TypeParam> drain;
  for (std::uint32_t id = 1; id <= kind_t::pre_proof_limit; ++id) {
    drain.queued.push_back(TypeParam::refused(id, 0));
  }
  drain.queued.push_back(TypeParam::refused(100, 0));
  drain.queued.push_back(TypeParam::refused(101, 0));
  EXPECT_FALSE(drain.drain());
  EXPECT_TRUE(drain.sent.empty());
  EXPECT_EQ(drain.closed, (std::vector<std::string> {std::string {kind_t::pre_proof_overflow_log}}));
  EXPECT_EQ(drain.queued.size(), 1u);
  EXPECT_EQ(drain.acks.waiting(), kind_t::pre_proof_limit);
}

TYPED_TEST(ProofDeferredAckDeliveryTest, AnAcknowledgementThatDoesNotFitItsWireFormatClosesTheSession) {
  using kind_t = typename TypeParam::kind_t;
  proof_deferred_ack_drain_t<TypeParam> drain;
  drain.proven_generation = 1;
  drain.queued = {TypeParam::applied(1, 1), TypeParam::unencodable(2, 1), TypeParam::applied(3, 1)};
  EXPECT_FALSE(drain.drain());
  EXPECT_EQ(drain.sent_ids(), (std::vector<std::uint32_t> {1}));
  EXPECT_EQ(drain.closed, (std::vector<std::string> {std::string {kind_t::unencodable_log}}));
  EXPECT_EQ(drain.queued.size(), 1u);
}

TYPED_TEST(ProofDeferredAckDeliveryTest, TeardownForgetsWaitingAcknowledgementsWithoutAnsweringThem) {
  using kind_t = typename TypeParam::kind_t;
  proof_deferred_ack_drain_t<TypeParam> drain;
  drain.queued = {TypeParam::refused(1, 0), TypeParam::refused(2, 0)};
  EXPECT_TRUE(drain.drain());
  drain.acks.clear();
  EXPECT_EQ(drain.acks.waiting(), 0u);

  drain.proven_generation = 1;
  EXPECT_TRUE(drain.drain());
  EXPECT_TRUE(drain.sent.empty());
  EXPECT_TRUE(drain.closed.empty());

  // Clearing frees the whole pre-proof bound.
  drain.proven_generation = 0;
  for (std::uint32_t id = 1; id <= kind_t::pre_proof_limit; ++id) {
    drain.queued.push_back(TypeParam::refused(id, 0));
  }
  EXPECT_TRUE(drain.drain());
  EXPECT_EQ(drain.acks.waiting(), kind_t::pre_proof_limit);
}

TEST(StreamGammaAckDeliveryTests, CountsEachUnansweredRequestUntilItIsAnswered) {
  // Live requests coalesce in the presentation worker and are not counted.
  static_assert(stream::live_video_mode_ack_kind_t::owed_request_limit == 0);
  static_assert(stream::stream_gamma_ack_kind_t::owed_request_limit == stream::STREAM_GAMMA_QUEUE_LIMIT);

  proof_deferred_ack_drain_t<stream_gamma_ack_samples_t> drain;
  for (std::uint32_t i = 0; i < stream::STREAM_GAMMA_QUEUE_LIMIT; ++i) {
    EXPECT_TRUE(drain.acks.admit_request());
  }
  EXPECT_FALSE(drain.acks.admit_request()) << "the 0x300C handler closes the session on this request";

  drain.queued = {stream_gamma_ack_samples_t::refused(11, 0)};
  EXPECT_TRUE(drain.drain());
  EXPECT_FALSE(drain.acks.admit_request()) << "a refusal waiting for proof is still owed";

  // The first proof is announced with request ID zero, which answers no request; the waiting
  // refusal is then answered and frees exactly one admission.
  drain.proven_generation = 1;
  drain.queued = {stream_gamma_ack_samples_t::applied(0, 1)};
  EXPECT_TRUE(drain.drain());
  EXPECT_EQ(drain.sent_ids(), (std::vector<std::uint32_t> {0, 11}));
  EXPECT_TRUE(drain.acks.admit_request());
  EXPECT_FALSE(drain.acks.admit_request());

  drain.acks.clear();
  for (std::uint32_t i = 0; i < stream::STREAM_GAMMA_QUEUE_LIMIT; ++i) {
    EXPECT_TRUE(drain.acks.admit_request()) << "teardown forgets admitted requests";
  }
  EXPECT_FALSE(drain.acks.admit_request());
}

TEST(AtomicPresentationAckTests, ReportsAClampedApplyWithExactSourceAndEncodedGeometry) {
  // The whole point of the applied_* fields: a per-eye 5120x2160 SBS request packs to 10240, which
  // exceeds the 8192 codec ceiling, so the host installs 4096 per eye with an aspect-scaled height.
  // That is a successful apply, not a failure, and the client must be told the clamped geometry so
  // its confirmation check does not mistake the clamp for a refusal and revert.
  const auto packed = video::host_sbs_output_dimensions(5120, 2160, 2, 8192, 8192);
  ASSERT_EQ(packed.width, 8192);
  ASSERT_EQ(packed.height, 1728);

  const video::effective_video_mode_t effective {
    packed.width / 2,
    packed.height,
    6000,
    38000,
    5120,
    2160,
    packed.width,
    packed.height,
    video::SBS_AI,
    5,
  };
  const auto ack = stream::make_live_video_mode_ack(
    7,
    stream::live_video_mode_ack_e::applied,
    effective
  );

  std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_atomic_presentation_ack_payload(ack, payload));
  EXPECT_EQ(payload[1], 0);  // applied
  EXPECT_EQ(payload[2], video::SBS_AI);
  EXPECT_EQ(static_cast<int>(payload[12]) | (static_cast<int>(payload[13]) << 8), 5120);
  EXPECT_EQ(static_cast<int>(payload[14]) | (static_cast<int>(payload[15]) << 8), 2160);
  EXPECT_EQ(static_cast<int>(payload[16]) | (static_cast<int>(payload[17]) << 8), 8192);
  EXPECT_EQ(static_cast<int>(payload[18]) | (static_cast<int>(payload[19]) << 8), 1728);
}

TEST(AtomicPresentationAckTests, RefusesValuesThatDoNotFitTheV2WireContract) {
  const video::effective_video_mode_t effective {
    1920,
    1080,
    6000,
    20000,
    1920,
    1080,
    1920,
    1080,
    video::SBS_OFF,
    1,
  };
  const auto valid = stream::make_live_video_mode_ack(
    1,
    stream::live_video_mode_ack_e::applied,
    effective
  );
  std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE];
  const auto reject = [&](auto mutate) {
    auto ack = valid;
    mutate(ack);
    std::fill(std::begin(payload), std::end(payload), 0xA5);
    EXPECT_FALSE(stream::encode_atomic_presentation_ack_payload(ack, payload));
    EXPECT_TRUE(std::all_of(std::begin(payload), std::end(payload), [](auto byte) {
      return byte == 0xA5;
    }));
  };

  reject([](auto &ack) {
    ack.request_id = -1;
  });
  reject([](auto &ack) {
    ack.request_id = 4294967296LL;
  });
  reject([](auto &ack) {
    ack.status = static_cast<stream::live_video_mode_ack_e>(4);
  });
  reject([](auto &ack) {
    ack.applied_sbs_mode = 4;
  });
  reject([](auto &ack) {
    ack.applied_source_width = 65536;
  });
  reject([](auto &ack) {
    ack.applied_source_height = -1;
  });
  reject([](auto &ack) {
    ack.applied_encoded_width = 65536;
  });
  reject([](auto &ack) {
    ack.applied_encoded_height = -1;
  });
  reject([](auto &ack) {
    ack.applied_framerate_x100 = -1;
  });
  reject([](auto &ack) {
    ack.applied_bitrate_kbps = 4294967296LL;
  });
  reject([](auto &ack) {
    ack.applied_generation = 0;
  });
}

TEST(AtomicPresentationAckTests, RefusalsReportTheLastProvenMode) {
  // A refusal reports the last proven mode rather than zeros or the rejected request. Status 2
  // still makes reconnect authoritative because a failed desktop rollback can invalidate it.
  video::effective_video_mode_publisher_t publisher {{
    1920,
    1080,
    6000,
    20000,
    1920,
    1080,
    1920,
    1080,
    video::SBS_OFF,
    1,
  }};
  EXPECT_EQ(publisher.current().width, 1920);

  publisher.publish({
    2560,
    1440,
    12000,
    45000,
    2560,
    1440,
    2560,
    1440,
    video::SBS_OFF,
    2,
  });
  const auto in_effect = publisher.current();
  EXPECT_EQ(in_effect.width, 2560);
  EXPECT_EQ(in_effect.height, 1440);
  EXPECT_EQ(in_effect.framerateX100, 12000);
  EXPECT_EQ(in_effect.bitrate, 45000);

  const auto ack = stream::make_live_video_mode_ack(
    42,
    stream::live_video_mode_ack_e::rejected_needs_reconnect,
    in_effect
  );
  std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_atomic_presentation_ack_payload(ack, payload));
  EXPECT_EQ(payload[1], 2);  // needs reconnect
  EXPECT_EQ(static_cast<int>(payload[4]) | (static_cast<int>(payload[5]) << 8), 42);
  EXPECT_EQ(static_cast<int>(payload[12]) | (static_cast<int>(payload[13]) << 8), 2560);
}

TEST(GameSourceWireTests, NegotiationGatesOnlyTheNewModes) {
  for (bool negotiated : {false, true}) {
    EXPECT_TRUE(stream::is_valid_live_video_sbs_mode(video::SBS_OFF, negotiated));
    EXPECT_TRUE(stream::is_valid_live_video_sbs_mode(video::SBS_AI, negotiated));
    EXPECT_EQ(stream::is_valid_live_video_sbs_mode(video::SBS_GAME_MONO, negotiated), negotiated);
    EXPECT_EQ(stream::is_valid_live_video_sbs_mode(video::SBS_GAME_SBS, negotiated), negotiated);
    EXPECT_FALSE(stream::is_valid_live_video_sbs_mode(-1, negotiated));
    EXPECT_FALSE(stream::is_valid_live_video_sbs_mode(4, negotiated));
  }
  EXPECT_EQ(stream::CLIENT_FEATURE_GAME_PROVIDER_V1, 0x80);
  EXPECT_EQ(platf::platform_caps::game_provider_v1, 0x02000000);
}

TEST(GameSourceWireTests, EncodesExactVersionedLittleEndianProviderState) {
  const video::game_source_state_t state {
    video::GAME_SOURCE_READY,
    video::GAME_PROVIDER_RESHADE,
    0x10203040,
    0x89ABCDEF,
    1920,
    1080,
    3840,
    1080,
  };
  std::uint8_t payload[stream::GAME_SOURCE_STATUS_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_game_source_status_payload(state, payload));
  const std::uint8_t expected[] {
    1,
    1,
    1,
    0,
    0x40,
    0x30,
    0x20,
    0x10,
    0xEF,
    0xCD,
    0xAB,
    0x89,
    0x80,
    0x07,
    0x38,
    0x04,
    0x00,
    0x0F,
    0x38,
    0x04,
  };
  EXPECT_EQ(sizeof(payload), sizeof(expected));
  EXPECT_TRUE(std::equal(std::begin(payload), std::end(payload), std::begin(expected)));
  const auto reject = [&](auto mutate) {
    auto invalid = state;
    mutate(invalid);
    std::fill(std::begin(payload), std::end(payload), 0xA5);
    EXPECT_FALSE(stream::encode_game_source_status_payload(invalid, payload));
    EXPECT_TRUE(std::all_of(std::begin(payload), std::end(payload), [](auto byte) {
      return byte == 0xA5;
    }));
  };
  reject([](auto &value) {
    value.state = 3;
  });
  reject([](auto &value) {
    value.provider = 2;
  });
  reject([](auto &value) {
    value.provider = video::GAME_PROVIDER_NONE;
  });
  reject([](auto &value) {
    value.presentation_generation = 0;
  });
  reject([](auto &value) {
    value.source_revision = 0;
  });
  reject([](auto &value) {
    value.source_width = 1919;
  });
  reject([](auto &value) {
    value.packed_width = 1920;
  });
  reject([](auto &value) {
    value.packed_height = 1078;
  });
}

TEST(GameSourceWireTests, FiltersStaleGenerationOrGeometryButDeliversUnsupportedMonoCaps) {
  video::effective_video_mode_t mode {
    1920,
    1080,
    6000,
    20000,
    1920,
    1080,
    1920,
    1080,
    video::SBS_GAME_MONO,
    7,
  };
  video::game_source_state_t state {video::GAME_SOURCE_READY, video::GAME_PROVIDER_RESHADE, 7, 1, 1920, 1080, 3840, 1080};
  EXPECT_TRUE(stream::game_source_status_matches_mode(state, mode));
  mode.generation = 8;
  EXPECT_FALSE(stream::game_source_status_matches_mode(state, mode));
  state.presentation_generation = 8;
  mode.source_width = 2560;
  EXPECT_FALSE(stream::game_source_status_matches_mode(state, mode));
  mode.source_width = 1920;
  mode.encoded_width = 1280;
  mode.encoded_height = 720;
  EXPECT_FALSE(stream::game_source_status_matches_mode(state, mode));
  state.state = video::GAME_SOURCE_UNSUPPORTED;
  EXPECT_TRUE(stream::game_source_status_matches_mode(state, mode));
  mode.sbs_mode = video::SBS_GAME_SBS;
  EXPECT_FALSE(stream::game_source_status_matches_mode(state, mode));
  mode.encoded_width = 3840;
  mode.encoded_height = 1080;
  EXPECT_TRUE(stream::game_source_status_matches_mode(state, mode));
  mode.sbs_mode = video::SBS_AI;
  EXPECT_FALSE(stream::game_source_status_matches_mode(state, mode));
}

TEST(GameSourceWireTests, BothGameModesUseTheExistingAtomicAckWithoutFlags) {
  for (int mode : {video::SBS_GAME_MONO, video::SBS_GAME_SBS}) {
    const video::effective_video_mode_t effective {
      1920,
      1080,
      6000,
      20000,
      1920,
      1080,
      mode == video::SBS_GAME_SBS ? 3840 : 1920,
      1080,
      mode,
      7,
    };
    const auto ack = stream::make_live_video_mode_ack(9, stream::live_video_mode_ack_e::applied, effective);
    std::uint8_t payload[stream::ATOMIC_PRESENTATION_V2_ACK_PAYLOAD_SIZE] {};
    ASSERT_TRUE(stream::encode_atomic_presentation_ack_payload(ack, payload));
    EXPECT_EQ(payload[0], 2);
    EXPECT_EQ(payload[2], mode);
    EXPECT_EQ(payload[3], 0);
    EXPECT_EQ(payload[4], 9);
    EXPECT_EQ(payload[8], 7);
  }
}

TEST(SbsTelemetryWireTests, VersionSizesFlagsAndStatusesAreFrozen) {
  EXPECT_EQ(stream::SBS_TELEMETRY_VERSION, 2);
  EXPECT_EQ(stream::SBS_TELEMETRY_SUBSCRIPTION_PAYLOAD_SIZE, 8);
  EXPECT_EQ(stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE, 240);
  EXPECT_EQ(stream::SBS_TELEMETRY_SUBSCRIBE_ENABLED, 1u << 0);
  EXPECT_EQ(stream::SBS_TELEMETRY_SUBSCRIBE_FOCUSED, 1u << 1);
  EXPECT_EQ(stream::CLIENT_FEATURE_SBS_TELEMETRY, 0x04u);

  // These are public protocol values, not the renderer's private sample-state enum.
  EXPECT_EQ(static_cast<std::uint8_t>(stream::sbs_telemetry_status_e::ok), 0);
  EXPECT_EQ(static_cast<std::uint8_t>(stream::sbs_telemetry_status_e::unavailable), 1);
  EXPECT_EQ(static_cast<std::uint8_t>(stream::sbs_telemetry_status_e::unsupported_version), 2);
  EXPECT_EQ(static_cast<std::uint8_t>(stream::sbs_telemetry_status_e::failed), 3);
}

TEST(SbsTelemetryWireTests, DecodesTheExactLittleEndianSubscriptionBody) {
  const std::array<std::uint8_t, stream::SBS_TELEMETRY_SUBSCRIPTION_PAYLOAD_SIZE> payload {
    stream::SBS_TELEMETRY_VERSION,
    stream::SBS_TELEMETRY_SUBSCRIBE_ENABLED | stream::SBS_TELEMETRY_SUBSCRIBE_FOCUSED,
    0xEF,
    0xBE,
    0xFA,
    0x00,
    0x00,
    0x00,
  };
  stream::sbs_telemetry_subscription_request_t request;
  const auto result = stream::decode_sbs_telemetry_subscription_payload(
    std::string_view {reinterpret_cast<const char *>(payload.data()), payload.size()},
    request
  );

  EXPECT_EQ(result, stream::sbs_telemetry_subscription_decode_e::ok);
  EXPECT_TRUE(request.enabled());
  EXPECT_TRUE(request.focused());
  EXPECT_EQ(request.request_id, 0xBEEF);
  EXPECT_EQ(request.interval_ms, 250);
}

TEST(SbsTelemetryWireTests, RejectsEverySubscriptionBodyThatIsNotExactlyEightBytes) {
  std::array<std::uint8_t, stream::SBS_TELEMETRY_SUBSCRIPTION_PAYLOAD_SIZE + 1> payload {};
  payload[0] = stream::SBS_TELEMETRY_VERSION;
  stream::sbs_telemetry_subscription_request_t request {
    stream::SBS_TELEMETRY_SUBSCRIBE_ENABLED,
    0xBEEF,
    250,
  };

  EXPECT_EQ(
    stream::decode_sbs_telemetry_subscription_payload(
      std::string_view {reinterpret_cast<const char *>(payload.data()), payload.size() - 2},
      request
    ),
    stream::sbs_telemetry_subscription_decode_e::invalid
  );
  EXPECT_EQ(request.flags, 0);
  EXPECT_EQ(request.request_id, 0);
  EXPECT_EQ(request.interval_ms, 0);

  EXPECT_EQ(
    stream::decode_sbs_telemetry_subscription_payload(
      std::string_view {reinterpret_cast<const char *>(payload.data()), payload.size()},
      request
    ),
    stream::sbs_telemetry_subscription_decode_e::invalid
  );
  EXPECT_EQ(request.flags, 0);
  EXPECT_EQ(request.request_id, 0);
  EXPECT_EQ(request.interval_ms, 0);
}

TEST(SbsTelemetryWireTests, ReportsUnsupportedVersionAndPreservesItsCorrelationId) {
  const std::array<std::uint8_t, stream::SBS_TELEMETRY_SUBSCRIPTION_PAYLOAD_SIZE> payload {
    static_cast<std::uint8_t>(stream::SBS_TELEMETRY_VERSION + 1),
    stream::SBS_TELEMETRY_SUBSCRIBE_ENABLED,
    0xEF,
    0xBE,
    0xFA,
    0x00,
    0x00,
    0x00,
  };
  stream::sbs_telemetry_subscription_request_t request;
  EXPECT_EQ(
    stream::decode_sbs_telemetry_subscription_payload(
      std::string_view {reinterpret_cast<const char *>(payload.data()), payload.size()},
      request
    ),
    stream::sbs_telemetry_subscription_decode_e::unsupported_version
  );
  EXPECT_EQ(request.request_id, 0xBEEF);
  EXPECT_EQ(request.interval_ms, 250);
}

TEST(SbsTelemetryWireTests, RejectsUnknownSubscriptionFlagsAndNonzeroReservedBytes) {
  std::array<std::uint8_t, stream::SBS_TELEMETRY_SUBSCRIPTION_PAYLOAD_SIZE> payload {
    stream::SBS_TELEMETRY_VERSION,
    0x80,
    0xEF,
    0xBE,
    0x00,
    0x00,
    0x00,
    0x00,
  };
  stream::sbs_telemetry_subscription_request_t request;
  const auto decode = [&](const auto &body) {
    return stream::decode_sbs_telemetry_subscription_payload(
      std::string_view {reinterpret_cast<const char *>(body.data()), body.size()},
      request
    );
  };

  EXPECT_EQ(decode(payload), stream::sbs_telemetry_subscription_decode_e::invalid);
  payload[1] = 0;
  payload[6] = 1;
  EXPECT_EQ(decode(payload), stream::sbs_telemetry_subscription_decode_e::invalid);
  payload[6] = 0;
  payload[7] = 1;
  EXPECT_EQ(decode(payload), stream::sbs_telemetry_subscription_decode_e::invalid);
}

TEST(SbsTelemetryWireTests, DefaultsAndClampsTheRequestedSamplingInterval) {
  stream::sbs_telemetry_subscription_request_t request;
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_BACKGROUND_MS
  );

  request.flags = stream::SBS_TELEMETRY_SUBSCRIBE_FOCUSED;
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_FOCUSED_MS
  );

  request.interval_ms = stream::SBS_TELEMETRY_INTERVAL_MIN_MS - 1;
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_MIN_MS
  );
  request.interval_ms = stream::SBS_TELEMETRY_INTERVAL_MIN_MS;
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_MIN_MS
  );
  request.interval_ms = 250;
  EXPECT_EQ(stream::effective_sbs_telemetry_interval_ms(request), 250);
  request.interval_ms = stream::SBS_TELEMETRY_INTERVAL_MAX_MS;
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_MAX_MS
  );
  request.interval_ms = stream::SBS_TELEMETRY_INTERVAL_MAX_MS + 1;
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_MAX_MS
  );
  request.interval_ms = std::numeric_limits<std::uint16_t>::max();
  EXPECT_EQ(
    stream::effective_sbs_telemetry_interval_ms(request),
    stream::SBS_TELEMETRY_INTERVAL_MAX_MS
  );
}

TEST(SbsTelemetryWireTests, ExplicitlyMapsRendererStatusToTheWireStatus) {
  EXPECT_EQ(
    stream::sbs_telemetry_wire_status(video::sbs_telemetry_sample_status_e::ready),
    stream::sbs_telemetry_status_e::ok
  );
  EXPECT_EQ(
    stream::sbs_telemetry_wire_status(video::sbs_telemetry_sample_status_e::unavailable),
    stream::sbs_telemetry_status_e::unavailable
  );
  EXPECT_EQ(
    stream::sbs_telemetry_wire_status(video::sbs_telemetry_sample_status_e::failed),
    stream::sbs_telemetry_status_e::failed
  );
  EXPECT_EQ(
    stream::sbs_telemetry_wire_status(
      static_cast<video::sbs_telemetry_sample_status_e>(0xFF)
    ),
    stream::sbs_telemetry_status_e::failed
  );
}

TEST(SbsTelemetryWireTests, PreRendererFallbackDoesNotFabricateConfigOrGeneration) {
  const auto snapshot = stream::unavailable_sbs_telemetry_snapshot();

  EXPECT_EQ(
    snapshot.status,
    video::sbs_telemetry_sample_status_e::unavailable
  );
  EXPECT_EQ(snapshot.generation, 0u);
  EXPECT_EQ(snapshot.sequence, 0u);
  EXPECT_EQ(snapshot.valid_fields, 0u);
  EXPECT_EQ(snapshot.runtime_flags, 0u);
  EXPECT_EQ(snapshot.depth_width, 0u);
  EXPECT_EQ(snapshot.depth_height, 0u);
  EXPECT_EQ(snapshot.zero_plane_mode, 0u);
  EXPECT_FLOAT_EQ(snapshot.pop_floor, 0.0f);
  EXPECT_FLOAT_EQ(snapshot.pop_ceiling, 0.0f);
  EXPECT_FLOAT_EQ(snapshot.effective_pop, 0.0f);
}

TEST(SbsTelemetryWireTests, EncodesEveryStateFieldAtItsFrozenLittleEndianOffset) {
  stream::sbs_telemetry_state_t state;
  state.status = stream::sbs_telemetry_status_e::unsupported_version;
  state.request_id = 0xBEEF;
  state.snapshot.generation = 0x11223344;
  state.snapshot.sequence = 0x55667788;
  state.snapshot.valid_fields = 0xA1B2C3D4;
  state.snapshot.runtime_flags = 0x10203040;
  state.snapshot.depth_width = 770;
  state.snapshot.depth_height = 434;
  state.snapshot.zero_plane_mode = 3;
  state.snapshot.pop_floor = 1.2f;
  state.snapshot.pop_ceiling = 2.0f;
  state.snapshot.effective_pop = 1.5f;
  state.snapshot.edge_fraction = 0.125f;
  state.snapshot.zero_anchor_shift_px = -2.5f;
  state.snapshot.subject_depth = 0.5f;
  state.snapshot.valid_depth_fraction = 0.75f;
  state.snapshot.effective_range_width = 0.0625f;
  state.snapshot.empty_raw_count = 0x31323334;
  state.snapshot.collapsed_raw_count = 0x41424344;
  state.snapshot.sampled_frame_id = 0xDEADBEEF;

  // Offsets 44..47 and 64..75 are reserved wire fields and stay zero.
  const std::array<std::uint8_t, stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE> expected {
    0x02,
    0x02,
    0xEF,
    0xBE,
    0x44,
    0x33,
    0x22,
    0x11,
    0x88,
    0x77,
    0x66,
    0x55,
    0xD4,
    0xC3,
    0xB2,
    0xA1,
    0x40,
    0x30,
    0x20,
    0x10,
    0x02,
    0x03,
    0xB2,
    0x01,
    0x03,
    0x00,
    0x00,
    0x00,
    0x9A,
    0x99,
    0x99,
    0x3F,
    0x00,
    0x00,
    0x00,
    0x40,
    0x00,
    0x00,
    0xC0,
    0x3F,
    0x00,
    0x00,
    0x00,
    0x3E,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x20,
    0xC0,
    0x00,
    0x00,
    0x00,
    0x3F,
    0x00,
    0x00,
    0x40,
    0x3F,
    0x00,
    0x00,
    0x80,
    0x3D,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x34,
    0x33,
    0x32,
    0x31,
    0x44,
    0x43,
    0x42,
    0x41,
    0xEF,
    0xBE,
    0xAD,
    0xDE,
  };
  std::uint8_t encoded[stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE] {};

  ASSERT_TRUE(stream::encode_sbs_telemetry_state_payload(state, encoded));
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(), encoded));
}

TEST(SbsTelemetryWireTests, FailedEncodeLeavesTheCallerBufferUntouched) {
  stream::sbs_telemetry_state_t state;
  state.status = stream::sbs_telemetry_status_e::ok;
  std::uint8_t encoded[stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE];
  std::fill(std::begin(encoded), std::end(encoded), 0xA5);

  state.snapshot.edge_fraction = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(stream::encode_sbs_telemetry_state_payload(state, encoded));
  EXPECT_TRUE(std::all_of(std::begin(encoded), std::end(encoded), [](std::uint8_t byte) {
    return byte == 0xA5;
  }));

  state.snapshot.edge_fraction = 0.0f;
  state.status = static_cast<stream::sbs_telemetry_status_e>(0xFF);
  EXPECT_FALSE(stream::encode_sbs_telemetry_state_payload(state, encoded));
  EXPECT_TRUE(std::all_of(std::begin(encoded), std::end(encoded), [](std::uint8_t byte) {
    return byte == 0xA5;
  }));
}

TEST(SbsTelemetryWireTests, V2PerformanceOffsetsIncludeActualCountsAndIndependentStageSamples) {
  using namespace models::host_sbs_telemetry;
  stream::sbs_telemetry_state_t state;
  state.status = stream::sbs_telemetry_status_e::ok;
  state.snapshot.performance = std::make_shared<collector>();
  const auto now = models::host_sbs_telemetry::clock_t::time_point {std::chrono::milliseconds(0x12345678)};
  state.snapshot.performance->record_outcomes({0x0102030405060708ull, 80, 3}, now);
  state.snapshot.performance->record_output(false, true, now);
  state.snapshot.performance->record_output(true, false, now);
  state.snapshot.performance->record_output(false, false, now);
  for (std::size_t i = 0; i < 8; ++i) {
    state.snapshot.performance->record(static_cast<stage>(i), static_cast<double>(i + 1), now);
  }
  std::uint8_t encoded[stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_sbs_telemetry_state_payload(state, encoded));
  auto u32 = [&](std::size_t offset) {
    return static_cast<std::uint32_t>(encoded[offset]) | static_cast<std::uint32_t>(encoded[offset + 1]) << 8 |
           static_cast<std::uint32_t>(encoded[offset + 2]) << 16 | static_cast<std::uint32_t>(encoded[offset + 3]) << 24;
  };
  EXPECT_EQ(encoded[0], 2u);
  EXPECT_EQ(u32(12), 0x001FF800u);
  EXPECT_EQ(u32(88), 1u);
  EXPECT_EQ(u32(92), 1u);
  EXPECT_EQ(u32(96), 0x12345678u);
  EXPECT_EQ(u32(100), 0u);
  EXPECT_EQ(u32(104), 0x05060708u);
  EXPECT_EQ(u32(108), 0x01020304u);
  EXPECT_EQ(u32(112), 80u);
  EXPECT_EQ(u32(116), 0u);
  EXPECT_EQ(u32(120), 3u);
  EXPECT_EQ(u32(124), 0u);
  EXPECT_EQ(u32(128), 0x12345678u);
  EXPECT_EQ(u32(132), 1u);
  EXPECT_EQ(u32(136), 1u);
  EXPECT_EQ(u32(140), 1u);
  for (std::size_t i = 0; i < 8; ++i) {
    const float expected = static_cast<float>(i + 1);
    std::uint32_t bits;
    std::memcpy(&bits, &expected, sizeof(bits));
    EXPECT_EQ(u32(144 + i * 12), bits);
    EXPECT_EQ(u32(148 + i * 12), 1u);
    EXPECT_EQ(u32(152 + i * 12), 0x12345678u);
  }
  EXPECT_EQ(state.snapshot.performance->snapshot().outcomes.reuse, 80u);
}

TEST(SbsTelemetryWireTests, HealthHeartbeatKeepsIdentityWhilePerformanceAdvances) {
  stream::sbs_telemetry_state_t state;
  state.status = stream::sbs_telemetry_status_e::ok;
  state.snapshot.generation = 7u;
  state.snapshot.sequence = 11u;
  state.snapshot.sampled_frame_id = 42u;
  state.snapshot.performance = std::make_shared<models::host_sbs_telemetry::collector>();
  const auto copied_at = models::host_sbs_telemetry::clock_t::time_point {1s};
  auto &performance = *state.snapshot.performance;
  performance.record_outcomes({10u, 20u, 0u}, copied_at);
  performance.record_output(false, true, copied_at);

  std::uint8_t first[stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_sbs_telemetry_state_payload(state, first));

  // The control loop keeps the same health snapshot while its retained collector advances.
  performance.record_outcomes({12u, 24u, 0u}, copied_at + 1s);
  performance.record_output(true, false, copied_at + 1s);
  std::uint8_t heartbeat[stream::SBS_TELEMETRY_STATE_PAYLOAD_SIZE] {};
  ASSERT_TRUE(stream::encode_sbs_telemetry_state_payload(state, heartbeat));

  // All health/configuration bytes, including generation, sequence and source frame, stay fixed.
  EXPECT_TRUE(std::equal(first, first + 88, heartbeat));
  const auto u32 = [&](const std::size_t offset) {
    return static_cast<std::uint32_t>(heartbeat[offset]) |
           static_cast<std::uint32_t>(heartbeat[offset + 1]) << 8 |
           static_cast<std::uint32_t>(heartbeat[offset + 2]) << 16 |
           static_cast<std::uint32_t>(heartbeat[offset + 3]) << 24;
  };
  EXPECT_EQ(u32(92), 2u);  // A distinct outcome copy, independent of health sequence 11.
  EXPECT_EQ(u32(96), 2000u);
  EXPECT_EQ(u32(104), 12u);
  EXPECT_EQ(u32(112), 24u);
  EXPECT_EQ(u32(128), 2000u);
  EXPECT_EQ(u32(132), 1u);  // One warped output and one packed repeat.
  EXPECT_EQ(u32(136), 1u);
}

TEST(SbsTelemetryWireTests, RetiredSubscriptionVersionIsUnsupportedWithoutLosingRequestId) {
  const std::array<std::uint8_t, 8> payload {1, 1, 0x34, 0x12, 0, 0, 0, 0};
  stream::sbs_telemetry_subscription_request_t request;
  EXPECT_EQ(stream::decode_sbs_telemetry_subscription_payload(std::string_view {reinterpret_cast<const char *>(payload.data()), payload.size()}, request), stream::sbs_telemetry_subscription_decode_e::unsupported_version);
  EXPECT_EQ(request.request_id, 0x1234u);
}
