/**
 * @file tests/unit/platform/test_host_sbs_telemetry_publisher.cpp
 * @brief What the Host 3D telemetry publisher raises, and every gate that skips a publication.
 */
#include "../../tests_common.h"

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <src/platform/windows/host_sbs_telemetry_publisher.h>

namespace {
  using namespace std::chrono_literals;
  using platf::dxgi::host_sbs_telemetry_publisher_t;
  using status_e = video::sbs_telemetry_sample_status_e;
  using time_point = std::chrono::steady_clock::time_point;

  time_point at(const std::chrono::milliseconds ms) {
    return time_point {ms};
  }

  // One converter's view of the publisher: its settings, its collector, and the event a control
  // thread would read. take() removes what was raised, so an empty take() is "nothing published".
  struct session_t {
    std::shared_ptr<safe::mail_raw_t> mail = std::make_shared<safe::mail_raw_t>();
    host_sbs_telemetry_publisher_t::event_t event = mail->event<video::sbs_telemetry_snapshot_t>("test_sbs_telemetry");
    std::shared_ptr<video::sbs_telemetry_subscription_t> subscription = std::make_shared<video::sbs_telemetry_subscription_t>();
    config::video_t::sbs_t settings {};
    std::shared_ptr<models::host_sbs_telemetry::collector> performance = std::make_shared<models::host_sbs_telemetry::collector>();
    host_sbs_telemetry_publisher_t publisher;

    explicit session_t(const std::uint32_t generation = 7u) {
      settings.pop_strength = 1.25;
      subscription->update(true, true, 50);
      publisher.reset(event, subscription, generation);
    }

    [[nodiscard]] host_sbs_telemetry_publisher_t::context_t context() const {
      return {settings, performance};
    }

    [[nodiscard]] std::optional<video::sbs_telemetry_snapshot_t> take() {
      return event->try_pop();
    }

    void publish(const models::depth_telemetry_poll_result &result) {
      publisher.publish_producer_result(result, context());
    }
  };

  models::depth_telemetry_poll_result sampled(const std::uint64_t frame_id, const time_point sampled_at) {
    models::depth_telemetry_sample sample;
    sample.depth_width = 518;
    sample.depth_height = 294;
    sample.pop_strength = 1.5f;
    sample.edge_fraction = 0.125f;
    sample.zero_anchor_shift_px = 3.0f;
    sample.subject_depth = 0.25f;
    sample.valid_depth_fraction = 0.75f;
    sample.effective_range_width = 0.5f;
    sample.empty_raw_count = 4u;
    sample.collapsed_raw_count = 5u;
    sample.sampled_frame_id = frame_id;
    sample.sampled_at = sampled_at;
    return {.sample = sample, .failed = false};
  }

  models::depth_input_region_t full_frame(const std::uint32_t width, const std::uint32_t height) {
    models::depth_input_region_t region;
    region.source_width = region.right = width;
    region.source_height = region.bottom = height;
    return region;
  }
}  // namespace

TEST(HostSbsTelemetryPublisherTest, NothingIsDueWithoutAnEnabledSubscriptionAndAnEvent) {
  host_sbs_telemetry_publisher_t unset;
  EXPECT_FALSE(unset.subscribed());

  session_t session;
  EXPECT_TRUE(session.publisher.subscribed());
  session.subscription->update(false, true, 50);
  EXPECT_FALSE(session.publisher.subscribed());
  session.subscription->update(true, false, 50);
  EXPECT_TRUE(session.publisher.subscribed());

  host_sbs_telemetry_publisher_t no_event;
  no_event.reset({}, session.subscription, 1u);
  EXPECT_FALSE(no_event.subscribed());
  host_sbs_telemetry_publisher_t no_subscription;
  no_subscription.reset(session.event, {}, 1u);
  EXPECT_FALSE(no_subscription.subscribed());
}

TEST(HostSbsTelemetryPublisherTest, AttemptsAreLimitedToTheSubscriptionInterval) {
  session_t session;
  // The first attempt is always due; each later one only a full interval after the latest
  // attempt that was due.
  EXPECT_TRUE(session.publisher.attempt_due(at(1000ms)));
  EXPECT_FALSE(session.publisher.attempt_due(at(1001ms)));
  EXPECT_FALSE(session.publisher.attempt_due(at(1049ms)));
  EXPECT_TRUE(session.publisher.attempt_due(at(1050ms)));
  EXPECT_FALSE(session.publisher.attempt_due(at(1099ms)));
  // A refused attempt does not move the interval.
  EXPECT_TRUE(session.publisher.attempt_due(at(1100ms)));

  // The interval is read at each attempt, and a zero interval is 1 ms.
  session.subscription->update(true, true, 10);
  EXPECT_FALSE(session.publisher.attempt_due(at(1109ms)));
  EXPECT_TRUE(session.publisher.attempt_due(at(1110ms)));
  session.subscription->update(true, true, 0);
  EXPECT_FALSE(session.publisher.attempt_due(at(1110ms)));
  EXPECT_TRUE(session.publisher.attempt_due(at(1111ms)));

  // A new output forgets the latest attempt.
  session.publisher.reset(session.event, session.subscription, 8u);
  EXPECT_TRUE(session.publisher.attempt_due(at(1111ms)));
}

TEST(HostSbsTelemetryPublisherTest, AReadySnapshotCarriesTheSampleTheSettingsAndTheCollector) {
  session_t session;
  auto result = sampled((1ull << 32) + 42u, at(5ms));
  result.sample->profile_initialized = true;
  session.publish(result);

  const auto snapshot = session.take();
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->status, status_e::ready);
  EXPECT_EQ(snapshot->generation, 7u);
  EXPECT_EQ(snapshot->sequence, 1u);
  EXPECT_EQ(
    snapshot->valid_fields,
    video::sbs_telemetry_valid_field::config | video::sbs_telemetry_valid_field::effective_pop |
      video::sbs_telemetry_valid_field::valid_fraction | video::sbs_telemetry_valid_field::faults
  );
  EXPECT_EQ(snapshot->runtime_flags, video::sbs_telemetry_runtime_flag::profile_initialized);
  EXPECT_EQ(snapshot->depth_width, 518u);
  EXPECT_EQ(snapshot->depth_height, 294u);
  EXPECT_EQ(snapshot->zero_plane_mode, 2u);
  // The sample's strength replaces the configured one in all three fields.
  EXPECT_EQ(snapshot->pop_floor, 1.5f);
  EXPECT_EQ(snapshot->pop_ceiling, 1.5f);
  EXPECT_EQ(snapshot->effective_pop, 1.5f);
  EXPECT_EQ(snapshot->edge_fraction, 0.125f);
  EXPECT_EQ(snapshot->zero_anchor_shift_px, 3.0f);
  EXPECT_EQ(snapshot->subject_depth, 0.25f);
  EXPECT_EQ(snapshot->valid_depth_fraction, 0.75f);
  EXPECT_EQ(snapshot->effective_range_width, 0.5f);
  EXPECT_EQ(snapshot->empty_raw_count, 4u);
  EXPECT_EQ(snapshot->collapsed_raw_count, 5u);
  EXPECT_EQ(snapshot->sampled_frame_id, 42u) << "the wire field keeps the low 32 bits";
  EXPECT_EQ(snapshot->performance, session.performance);

  // Depth sizes outside the 16-bit wire field are clamped, and an uninitialised profile sets no flag.
  auto extreme = sampled(43u, at(6ms));
  extreme.sample->depth_width = -3;
  extreme.sample->depth_height = 70000;
  session.publish(extreme);
  const auto clamped = session.take();
  ASSERT_TRUE(clamped);
  EXPECT_EQ(clamped->depth_width, 0u);
  EXPECT_EQ(clamped->depth_height, std::numeric_limits<std::uint16_t>::max());
  EXPECT_EQ(clamped->runtime_flags, 0u);
  EXPECT_EQ(clamped->sequence, 2u);
}

TEST(HostSbsTelemetryPublisherTest, OnlyANewCapturedSampleIsPublished) {
  session_t session;
  session.publish({});
  EXPECT_FALSE(session.take()) << "no sample yet";

  session.publish(sampled(10u, at(5ms)));
  ASSERT_TRUE(session.take());
  // Outputs that still see the same cached sample publish nothing and use no sequence.
  for (int output = 0; output < 3; ++output) {
    session.publish(sampled(10u, at(5ms)));
    EXPECT_FALSE(session.take());
  }
  session.publish(sampled(10u, at(6ms)));
  const auto resampled = session.take();
  ASSERT_TRUE(resampled);
  EXPECT_EQ(resampled->sequence, 2u);
}

TEST(HostSbsTelemetryPublisherTest, AChangedInputDomainHoldsBackOlderSamples) {
  session_t session;
  const auto region = full_frame(1920, 1080);
  EXPECT_EQ(session.publisher.min_frame_id(), 0u);
  session.publisher.note_submission_domain(region, models::input_color_space::srgb, 20u);
  EXPECT_EQ(session.publisher.min_frame_id(), 20u) << "the first submission establishes the domain";
  // Later submissions in the same domain do not move the gate.
  session.publisher.note_submission_domain(region, models::input_color_space::srgb, 21u);
  EXPECT_EQ(session.publisher.min_frame_id(), 20u);

  session.publish(sampled(19u, at(1ms)));
  EXPECT_FALSE(session.take()) << "a sample of the earlier domain";
  session.publish(sampled(20u, at(2ms)));
  const auto first = session.take();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->sequence, 1u) << "a held-back sample uses no sequence";

  // A changed raster or a changed transfer is a new domain.
  session.publisher.note_submission_domain(full_frame(2560, 1440), models::input_color_space::srgb, 30u);
  EXPECT_EQ(session.publisher.min_frame_id(), 30u);
  session.publisher.note_submission_domain(full_frame(2560, 1440), models::input_color_space::scrgb_hdr, 31u);
  EXPECT_EQ(session.publisher.min_frame_id(), 31u);
  session.publish(sampled(30u, at(3ms)));
  EXPECT_FALSE(session.take());

  // A completion that reset the estimator's domain only ever raises the gate.
  session.publisher.note_completed_domain_reset(25u);
  EXPECT_EQ(session.publisher.min_frame_id(), 31u);
  session.publisher.note_completed_domain_reset(40u);
  EXPECT_EQ(session.publisher.min_frame_id(), 40u);
  session.publish(sampled(39u, at(4ms)));
  EXPECT_FALSE(session.take());
  session.publish(sampled(40u, at(5ms)));
  EXPECT_TRUE(session.take());

  // A new output starts without a domain.
  session.publisher.reset(session.event, session.subscription, 8u);
  EXPECT_EQ(session.publisher.min_frame_id(), 0u);
  session.publisher.note_submission_domain(full_frame(2560, 1440), models::input_color_space::scrgb_hdr, 5u);
  EXPECT_EQ(session.publisher.min_frame_id(), 5u);
}

TEST(HostSbsTelemetryPublisherTest, AnInactiveProducerPublishesOneFailureUntilItIsBack) {
  session_t session;
  session.publish(sampled(10u, at(5ms)));
  ASSERT_TRUE(session.take());

  session.publisher.publish_inactive_producer(session.context());
  const auto failed = session.take();
  ASSERT_TRUE(failed);
  EXPECT_EQ(failed->status, status_e::failed);
  EXPECT_EQ(failed->generation, 7u);
  EXPECT_EQ(failed->sequence, 2u);
  EXPECT_EQ(failed->valid_fields, video::sbs_telemetry_valid_field::config);
  EXPECT_EQ(failed->pop_floor, 1.25f) << "a failure carries the configured strength";
  EXPECT_EQ(failed->performance, session.performance);
  for (int output = 0; output < 3; ++output) {
    session.publisher.publish_inactive_producer(session.context());
    EXPECT_FALSE(session.take());
  }

  // The producer is back with the sample it had cached: the failure superseded that sample on
  // the wire, so it is published again.
  session.publish(sampled(10u, at(5ms)));
  const auto recovered = session.take();
  ASSERT_TRUE(recovered);
  EXPECT_EQ(recovered->status, status_e::ready);
  EXPECT_EQ(recovered->sequence, 3u);

  // And the next loss is a new failure, even when the producer came back without a sample.
  session.publisher.publish_inactive_producer(session.context());
  ASSERT_TRUE(session.take());
  session.publish({});
  EXPECT_FALSE(session.take());
  session.publisher.publish_inactive_producer(session.context());
  EXPECT_TRUE(session.take());
}

TEST(HostSbsTelemetryPublisherTest, AFailedReadPublishesAFailureAtEveryAttempt) {
  session_t session;
  // Unlike an inactive producer, the estimator's failed read is not latched: the interval is
  // its only limit.
  for (std::uint32_t attempt = 1u; attempt <= 3u; ++attempt) {
    session.publish({.sample = sampled(10u, at(5ms)).sample, .failed = true});
    const auto failed = session.take();
    ASSERT_TRUE(failed);
    EXPECT_EQ(failed->status, status_e::failed);
    EXPECT_EQ(failed->sequence, attempt);
    EXPECT_EQ(failed->sampled_frame_id, 0u) << "a failure carries no sample";
  }
  // It does not hold back a sample below the domain gate from failing either.
  session.publisher.note_completed_domain_reset(100u);
  session.publish({.sample = std::nullopt, .failed = true});
  EXPECT_TRUE(session.take());
}

TEST(HostSbsTelemetryPublisherTest, ANewOutputRestartsTheSequence) {
  session_t session;
  session.publish(sampled(1u, at(1ms)));
  session.publish(sampled(2u, at(2ms)));
  auto latest = session.take();
  ASSERT_TRUE(latest);
  EXPECT_EQ(latest->sequence, 2u) << "the event keeps only the latest snapshot";

  session.publisher.reset(session.event, session.subscription, 9u);
  // The same sample as before the reset is new to the new output.
  session.publish(sampled(2u, at(2ms)));
  latest = session.take();
  ASSERT_TRUE(latest);
  EXPECT_EQ(latest->generation, 9u);
  EXPECT_EQ(latest->sequence, 1u);
}

TEST(HostSbsTelemetryPublisherTest, WithoutAnEventNothingIsRaisedOrCounted) {
  session_t session;
  session.publisher.reset({}, session.subscription, 7u);
  session.publish(sampled(1u, at(1ms)));
  session.publisher.publish_inactive_producer(session.context());
  session.publish({.sample = std::nullopt, .failed = true});
  EXPECT_FALSE(session.take());

  session.publisher.reset(session.event, session.subscription, 7u);
  session.publish(sampled(1u, at(1ms)));
  const auto first = session.take();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->sequence, 1u);
}
