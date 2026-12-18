/**
 * @file tests/unit/test_video.cpp
 * @brief Test src/video.*: frame diagnostics, encode pacing and teardown, capture failover, dimensions and packets.
 */
#include "test_video_support.h"

namespace {

  struct diagnostic_construction_probe_t {
    static inline unsigned constructions = 0;
    diagnostic_construction_probe_t() {
      ++constructions;
    }
  };

  TEST(VideoFrameDiagnosticsTest, DisabledDiagnosticsDoNotConstructTrackersOrReadClock) {
    diagnostic_construction_probe_t::constructions = 0;
    unsigned clock_reads = 0;
    const auto clock = [&]() {
      ++clock_reads;
      return std::chrono::steady_clock::time_point {10ms};
    };

    const auto state = video::detail::make_diagnostic_state<diagnostic_construction_probe_t>(false);
    const auto timestamp = video::detail::diagnostic_timestamp(false, clock);
    EXPECT_FALSE(state);
    EXPECT_FALSE(timestamp);
    EXPECT_EQ(diagnostic_construction_probe_t::constructions, 0u);
    EXPECT_EQ(clock_reads, 0u);
  }

  TEST(VideoFrameDiagnosticsTest, EnabledDiagnosticsConstructAndReadOnlyWhenRequested) {
    diagnostic_construction_probe_t::constructions = 0;
    unsigned clock_reads = 0;
    const auto expected = std::chrono::steady_clock::time_point {10ms};
    const auto state = video::detail::make_diagnostic_state<diagnostic_construction_probe_t>(true);
    const auto timestamp = video::detail::diagnostic_timestamp(true, [&]() {
      ++clock_reads;
      return expected;
    });

    EXPECT_TRUE(state);
    EXPECT_EQ(timestamp, expected);
    EXPECT_EQ(diagnostic_construction_probe_t::constructions, 1u);
    EXPECT_EQ(clock_reads, 1u);
  }

  TEST(VideoFrameDiagnosticsTest, MissingAndRegressedTimestampsDoNotFabricateZeroSamples) {
    const auto started = std::chrono::steady_clock::time_point {10ms};
    EXPECT_FALSE(video::detail::diagnostic_elapsed_ms(std::nullopt, started));
    EXPECT_FALSE(video::detail::diagnostic_elapsed_ms(started, started - 1us));
    EXPECT_EQ(video::detail::diagnostic_elapsed_ms(started, started), 0.0);
    EXPECT_EQ(video::detail::diagnostic_elapsed_ms(started, started + 250us), 0.25);
  }

  TEST(VideoFrameDiagnosticsTest, RepeatedOrRegressedContentDoesNotBecomeFresh) {
    using content = video::detail::diagnostic_content_e;
    video::detail::diagnostic_content_tracker_t tracker;
    const auto timestamp = std::chrono::steady_clock::time_point {10ms};

    EXPECT_EQ(tracker.observe(timestamp), content::new_content);
    EXPECT_EQ(tracker.observe(timestamp), content::repeated_content);
    EXPECT_EQ(tracker.observe(timestamp - 1ms), content::repeated_content);
    EXPECT_EQ(tracker.observe(timestamp), content::repeated_content);
    EXPECT_EQ(tracker.observe(timestamp + 1ms), content::new_content);
  }

  TEST(VideoFrameDiagnosticsTest, ExplicitIdleRepeatRemainsRepeatedOnFirstObservation) {
    using content = video::detail::diagnostic_content_e;
    video::detail::diagnostic_content_tracker_t tracker;
    const auto timestamp = std::chrono::steady_clock::time_point {10ms};

    EXPECT_EQ(tracker.observe(timestamp, true), content::repeated_content);
    EXPECT_EQ(tracker.observe(timestamp), content::repeated_content);
    EXPECT_EQ(tracker.observe(timestamp + 1ms), content::new_content);
  }

  TEST(VideoFrameDiagnosticsTest, UnknownContentDoesNotResetKnownFreshness) {
    using content = video::detail::diagnostic_content_e;
    video::detail::diagnostic_content_tracker_t tracker;
    const auto timestamp = std::chrono::steady_clock::time_point {10ms};

    EXPECT_EQ(tracker.observe(std::nullopt), content::unknown);
    EXPECT_EQ(tracker.observe(timestamp), content::new_content);
    EXPECT_EQ(tracker.observe(std::nullopt, true), content::unknown);
    EXPECT_EQ(tracker.observe(timestamp), content::repeated_content);
  }

  TEST(VideoFrameDiagnosticsTest, RepeatedContentAgeStaysSeparateFromEncodedQueueResidence) {
    using content = video::detail::diagnostic_content_e;
    video::detail::diagnostic_content_tracker_t tracker;
    const auto pixels = std::chrono::steady_clock::time_point {100ms};
    const auto encoded = pixels + 46ms;
    const auto dequeued = pixels + 48ms;

    EXPECT_EQ(tracker.observe(pixels), content::new_content);
    EXPECT_EQ(tracker.observe(pixels), content::repeated_content);
    EXPECT_EQ(video::detail::diagnostic_elapsed_ms(pixels, dequeued), 48.0);
    EXPECT_EQ(video::detail::diagnostic_elapsed_ms(encoded, dequeued), 2.0);
  }

  TEST(RenderedContentTimestampTest, MatchedT0IsPreservedWhileCurrentCadenceIsT1) {
    const auto t0 = std::chrono::steady_clock::time_point {10ms};
    const auto t1 = std::chrono::steady_clock::time_point {20ms};

    const auto rendered = video::detail::select_rendered_content_timestamp(
      false,
      std::nullopt,
      true,
      t0,
      t0,
      t1,
      t1
    );

    EXPECT_EQ(rendered, t0);
    EXPECT_EQ(t1, std::chrono::steady_clock::time_point {20ms});
  }

  TEST(RenderedContentTimestampTest, RepeatedOutputKeepsPriorRenderedContentTime) {
    const auto t0 = std::chrono::steady_clock::time_point {10ms};
    const auto t1 = std::chrono::steady_clock::time_point {20ms};

    EXPECT_EQ(
      video::detail::select_rendered_content_timestamp(
        true,
        t0,
        false,
        std::nullopt,
        std::nullopt,
        t1,
        t1
      ),
      t0
    );
  }

  TEST(RenderedContentTimestampTest, CursorOnlyPresentationKeepsRetainedContentTime) {
    const auto t0 = std::chrono::steady_clock::time_point {10ms};
    const auto t1 = std::chrono::steady_clock::time_point {20ms};

    EXPECT_EQ(
      video::detail::select_rendered_content_timestamp(
        false,
        std::nullopt,
        false,
        std::nullopt,
        std::nullopt,
        t0,
        t1
      ),
      t0
    );
  }

  TEST(RenderedContentTimestampTest, ContentAgePrefersRenderedPixelsButCadenceStaysSeparate) {
    const auto content_t0 = std::chrono::steady_clock::time_point {10ms};
    const auto presentation_t1 = std::chrono::steady_clock::time_point {20ms};

    EXPECT_EQ(
      video::detail::select_content_timestamp(content_t0, presentation_t1),
      content_t0
    );
    EXPECT_EQ(presentation_t1, std::chrono::steady_clock::time_point {20ms});
  }

  TEST(VideoFrameDiagnosticsTest, AnImageWhosePixelsCaptureSkippedHasNoContentAge) {
    // W3 10-07: while Game 3D owned the stream, capture forwarded images that kept the last copied
    // desktop's timestamps, and their "retained content age" grew 20 s per log window to 115 s.
    using content = video::detail::diagnostic_content_e;
    const auto desktop = std::chrono::steady_clock::time_point {10ms};
    platf::img_t img;
    img.content_timestamp = desktop;
    img.frame_timestamp = desktop + 5ms;
    EXPECT_EQ(video::detail::diagnostic_captured_content_timestamp(img), desktop);

    video::detail::diagnostic_content_tracker_t tracker;
    EXPECT_EQ(tracker.observe(video::detail::diagnostic_captured_content_timestamp(img)), content::new_content);
    img.pixels_skipped = true;
    img.frame_timestamp = desktop + 100s;
    EXPECT_FALSE(video::detail::diagnostic_captured_content_timestamp(img));
    EXPECT_EQ(tracker.observe(video::detail::diagnostic_captured_content_timestamp(img)), content::unknown);
    // The first desktop copied after the export is new content again.
    img.pixels_skipped = false;
    img.content_timestamp = desktop + 101s;
    EXPECT_EQ(tracker.observe(video::detail::diagnostic_captured_content_timestamp(img)), content::new_content);
  }

  TEST(VideoProcessingLatencyTest, OldContentAndCadenceDoNotInflateCurrentProcessingWork) {
    const auto content = std::chrono::steady_clock::time_point {10ms};
    const auto conversion_started = content + 30s;
    const auto sent = conversion_started + 7250us;
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(conversion_started, sent), 73u);
    EXPECT_EQ(video::detail::diagnostic_elapsed_ms(content, sent), 30007.25);
    // A retained output reports no new processing sample while content age remains observable.
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(std::nullopt, sent), 0u);
  }

  TEST(VideoProcessingLatencyTest, MissingRegressedRoundedAndSaturatedDurationsAreBounded) {
    const auto started = std::chrono::steady_clock::time_point {10ms};
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(std::nullopt, started), 0u);
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(started, started - 1us), 0u);
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(started, started + 49us), 0u);
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(started, started + 50us), 1u);
    EXPECT_EQ(video::detail::frame_processing_latency_tenths_ms(started, started + 1h), 65535u);
  }

  TEST(VideoProcessingLatencyTest, PacketPipelineKeepsSourceAgeAndProcessingDistinct) {
    const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
    const auto stream_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/stream_media.cpp");
    ASSERT_FALSE(video_source.empty());
    ASSERT_FALSE(stream_source.empty());
    // Captured with the picture's submission and carried to its packet, on whichever thread retrieves it.
    EXPECT_NE(video_source.find("frame.processing_started = processing_started;"), std::string::npos);
    EXPECT_NE(video_source.find("packet->processing_started = frame.processing_started;"), std::string::npos);
    EXPECT_NE(video_source.find("processing_started.reset();"), std::string::npos);
    EXPECT_NE(video_source.find("processing_started = std::chrono::steady_clock::now();"), std::string::npos);
    EXPECT_NE(video_source.find("bool first_encoder_output = true;"), std::string::npos);
    EXPECT_NE(video_source.find("first_encoder_output = false;"), std::string::npos);
    const auto wire_start = stream_source.find("if (packet->processing_started || stage_diagnostics)");
    const auto wire_end = stream_source.find("const auto packetization_started =", wire_start);
    ASSERT_NE(wire_start, std::string::npos);
    ASSERT_NE(wire_end, std::string::npos);
    const auto wire_body = stream_source.substr(wire_start, wire_end - wire_start);
    EXPECT_NE(wire_body.find("packet->processing_started,\n          measured_at"), std::string::npos);
    EXPECT_NE(wire_body.find("packet->content_timestamp,\n            packet->frame_timestamp"), std::string::npos);
    EXPECT_NE(wire_body.find("stage_diagnostics->repeated_content_age"), std::string::npos);
    EXPECT_NE(wire_body.find("frame_header.frame_processing_latency = 0;"), std::string::npos);
  }

  TEST(VideoFrameDiagnosticsTest, CaptureAndConversionAgeOnlyImagesWithCapturedPixels) {
    // The capture stage's diagnostics are with the capture worker, the encode stage's with its loop.
    const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
    const auto capture_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video_capture_session.cpp");
    ASSERT_FALSE(video_source.empty());
    ASSERT_FALSE(capture_source.empty());
    const auto record = capture_source.find("void record(platf::img_t &img) {");
    const auto begin = video_source.find("void begin_conversion(const platf::img_t &img) {");
    ASSERT_NE(record, std::string::npos);
    ASSERT_NE(begin, std::string::npos);
    const auto record_body = capture_source.substr(record, capture_source.find("\n      }\n", record) - record);
    const auto begin_body = video_source.substr(begin, video_source.find("\n      }\n", begin) - begin);
    // A skipped image's capture timestamps age neither stage, and its handoff starts no conversion delay.
    EXPECT_NE(record_body.find("detail::diagnostic_captured_content_timestamp(img)"), std::string::npos);
    EXPECT_NE(record_body.find("img.diagnostic_capture_ready_timestamp = img.pixels_skipped ? detail::diagnostic_timestamp_t {} : ready;"), std::string::npos);
    EXPECT_NE(begin_body.find("detail::diagnostic_captured_content_timestamp(img)"), std::string::npos);
    for (const auto &source : {
           video_source,
           capture_source,
           read_source_file(SUNSHINE_SOURCE_DIR "/src/video_internal.h"),
           read_source_file(SUNSHINE_SOURCE_DIR "/src/video_encode_session.cpp"),
         }) {
      ASSERT_FALSE(source.empty());
      EXPECT_EQ(source.find("select_content_timestamp(img.content_timestamp, img.frame_timestamp)"), std::string::npos);
    }
  }

  TEST(HostSbsTelemetryTest, CompletedHealthCannotBecomePublicationAuthority) {
    const auto display = read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
    ASSERT_FALSE(display.empty());
    const auto completion = display.find("const auto retain_completed_lineage =");
    const auto authority = display.find("// Consume a completed publication", completion);
    ASSERT_NE(completion, std::string::npos);
    ASSERT_NE(authority, std::string::npos);
    const auto observation = display.substr(completion, authority - completion);
    EXPECT_NE(observation.find("!step_observation.completed_frame_valid"), std::string::npos);
    EXPECT_NE(observation.find("render_handoff != &handoff"), std::string::npos);
    EXPECT_EQ(observation.find("receipt ="), std::string::npos);
    const auto poll = display.find("void publish_sbs_telemetry_after_output()");
    const auto poll_end = display.find("\n    }\n", poll);
    ASSERT_NE(poll, std::string::npos);
    ASSERT_NE(poll_end, std::string::npos);
    const auto poll_body = display.substr(poll, poll_end - poll);
    EXPECT_NE(poll_body.find("depth_estimator->latest_depth_telemetry()"), std::string::npos);
    EXPECT_EQ(poll_body.find("sampled_frame_id ="), std::string::npos);
    EXPECT_EQ(poll_body.find("CopyResource("), std::string::npos);
    EXPECT_EQ(poll_body.find("latest_v2_lineage."), std::string::npos);
    EXPECT_EQ(poll_body.find("poll_publication_receipts("), std::string::npos);
    // The publisher the poll hands that sample to gates it by frame id
    // (tests/unit/platform/test_host_sbs_telemetry_publisher.cpp) and reads no GPU or lineage state.
    const auto publisher = read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/host_sbs_telemetry_publisher.h");
    ASSERT_FALSE(publisher.empty());
    EXPECT_EQ(publisher.find("CopyResource("), std::string::npos);
    EXPECT_EQ(publisher.find("latest_v2_lineage."), std::string::npos);
    EXPECT_EQ(publisher.find("poll_publication_receipts("), std::string::npos);
    const auto receipt_poll = display.find("const auto publications = depth_estimator->poll_publication_receipts();");
    const auto receipt_loop = display.find("if (publications.current_publication)", receipt_poll);
    ASSERT_NE(receipt_poll, std::string::npos);
    ASSERT_NE(receipt_loop, std::string::npos);
    const auto receipt_diagnostics = display.substr(receipt_poll, receipt_loop - receipt_poll);
    EXPECT_NE(receipt_diagnostics.find("diagnostics_enabled && publications.failed"), std::string::npos);
    EXPECT_NE(receipt_diagnostics.find("matched_stats.note_publication_failure_poll();"), std::string::npos);
    EXPECT_EQ(receipt_diagnostics.find("latest_v2_lineage"), std::string::npos);
  }

}  // namespace

TEST(EncodeWaitPolicyTests, CadenceTargetIsResolvedBeforeConversionWithoutChangingTimestamp) {
  using namespace std::chrono_literals;
  const auto target = std::chrono::steady_clock::time_point {100ms};

  const auto paced = video::detail::select_encode_frame_schedule(
    target + 1ms,
    target,
    16ms,
    4ms
  );
  EXPECT_EQ(paced.presentation_timestamp, target);
  EXPECT_EQ(paced.next_encode_target, target + 16ms);

  const auto discontinuity = video::detail::select_encode_frame_schedule(
    target + 10ms,
    target,
    16ms,
    4ms
  );
  EXPECT_EQ(discontinuity.presentation_timestamp, target + 10ms);
  EXPECT_EQ(discontinuity.next_encode_target, target + 26ms);

  const auto first_source = std::chrono::steady_clock::time_point {3s};
  const auto first = video::detail::select_encode_frame_schedule(
    first_source,
    {},
    16ms,
    4ms
  );
  EXPECT_EQ(first.presentation_timestamp, first_source);
  EXPECT_EQ(first.next_encode_target, first_source + 16ms);
}

TEST(EncodedFrameBufferPoolTests, RecyclesBoundedReasonableBuffers) {
  video::encoded_frame_buffer_pool_t pool;
  std::vector<std::uint8_t> buffer(1024, 0x5A);
  const auto capacity = buffer.capacity();
  pool.recycle(std::move(buffer));

  auto reused = pool.acquire();
  EXPECT_TRUE(reused.empty());
  EXPECT_GE(reused.capacity(), capacity);
  EXPECT_TRUE(pool.acquire().empty());
}

TEST(EncodedFrameBufferPoolTests, PacketDestructionReturnsStorageToPool) {
  auto pool = std::make_shared<video::encoded_frame_buffer_pool_t>();
  std::vector<std::uint8_t> storage(4096, 0x3C);
  const auto capacity = storage.capacity();
  {
    video::encoded_packet_t packet {std::move(storage), 7, false, pool};
    EXPECT_EQ(packet.data_size(), 4096u);
  }

  auto reused = pool->acquire();
  EXPECT_TRUE(reused.empty());
  EXPECT_GE(reused.capacity(), capacity);
}

TEST(EncodedFrameBufferPoolTests, PoolIsBoundedAndRejectsOversizedCapacity) {
  video::encoded_frame_buffer_pool_t pool;
  for (std::size_t i = 0; i < video::ENCODED_FRAME_BUFFER_POOL_LIMIT + 2; ++i) {
    std::vector<std::uint8_t> storage(256 + i);
    pool.recycle(std::move(storage));
  }

  std::size_t retained = 0;
  for (std::size_t i = 0; i < video::ENCODED_FRAME_BUFFER_POOL_LIMIT + 2; ++i) {
    retained += pool.acquire().capacity() != 0 ? 1u : 0u;
  }
  EXPECT_EQ(retained, video::ENCODED_FRAME_BUFFER_POOL_LIMIT);

  std::vector<std::uint8_t> oversized(
    video::ENCODED_FRAME_BUFFER_RETAIN_LIMIT + 1
  );
  pool.recycle(std::move(oversized));
  EXPECT_EQ(pool.acquire().capacity(), 0u);
}

TEST(EffectiveVideoModePublisherTests, PublishesOnlyCoherentProvenPacingPairs) {
  video::effective_video_mode_publisher_t publisher {{1920, 1080, 6000, 20000}};

  auto pacing = publisher.pacing();
  EXPECT_EQ(pacing.bitrate, 20000);
  EXPECT_EQ(pacing.framerate_millihz, 60000);

  // Constructing a speculative request cannot affect packet pacing. Production performs the same
  // separation by publishing only after make_encode_session() returns a ready session.
  const video::effective_video_mode_t unproven {3840, 2160, 9000, 50000};
  pacing = publisher.pacing();
  EXPECT_EQ(pacing.bitrate, 20000);
  EXPECT_EQ(pacing.framerate_millihz, 60000);

  publisher.publish(unproven);
  pacing = publisher.pacing();
  EXPECT_EQ(pacing.bitrate, 50000);
  EXPECT_EQ(pacing.framerate_millihz, 90000);
  const auto effective = publisher.current();
  EXPECT_EQ(effective.width, 3840);
  EXPECT_EQ(effective.height, 2160);
  EXPECT_EQ(effective.framerateX100, 9000);
  EXPECT_EQ(effective.bitrate, pacing.bitrate);

  // Fractional cadence is retained exactly as millihertz in the sender snapshot.
  publisher.publish({1920, 1080, 2997, 17000});
  pacing = publisher.pacing();
  EXPECT_EQ(pacing.bitrate, 17000);
  EXPECT_EQ(pacing.framerate_millihz, 29970);
}

TEST(EffectiveVideoModePublisherTests, PublishesCompleteAtomicPresentationStateByGeneration) {
  video::effective_video_mode_publisher_t publisher {{
    1920, 1080, 6000, 20000, 1920, 1080, 1920, 1080, video::SBS_OFF, 1,
  }};
  publisher.publish({
    4096, 1728, 5994, 38000, 5120, 2160, 8192, 1728, video::SBS_AI,
    video::next_effective_video_mode_generation(publisher.current().generation),
  });

  const auto applied = publisher.current();
  EXPECT_EQ(applied.source_width, 5120);
  EXPECT_EQ(applied.source_height, 2160);
  EXPECT_EQ(applied.encoded_width, 8192);
  EXPECT_EQ(applied.encoded_height, 1728);
  EXPECT_EQ(applied.sbs_mode, video::SBS_AI);
  EXPECT_EQ(applied.generation, 2u);
  EXPECT_EQ(video::next_effective_video_mode_generation(
              std::numeric_limits<std::uint32_t>::max()),
            1u);
}

TEST(EffectiveVideoModePublisherTests, ProductionPublishesAfterEncoderInitialization) {
  const auto source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  ASSERT_FALSE(source.empty());

  const auto capture_begin = source.find("void capture_async(");
  ASSERT_NE(capture_begin, std::string::npos);
  const auto capture_end = source.find("\n  void capture(", capture_begin);
  ASSERT_NE(capture_end, std::string::npos);
  const auto capture = source.substr(capture_begin, capture_end - capture_begin);
  // The factory owns initialization and failure retirement. This guard covers only the live
  // caller's publication boundary; actual factory/owner fixtures exercise readiness and ownership.
  const auto encoder_init = capture.find("auto encode_session = make_encode_session(");
  const auto reject_failed_session = capture.find("if (!encode_session) {", encoder_init);
  const auto hdr_snapshot = capture.find("auto hdr_info = encode_session->hdr_info();", reject_failed_session);
  const auto effective_publish = capture.find("config.effective_mode->publish(effective_mode);", hdr_snapshot);
  // live_mode_state_t::complete_requests() answers through the atomic transaction; the ordering
  // test below pins that body.
  const auto completion_publish = capture.find("live_mode.complete_requests(config.atomic_presentation, effective_mode, desktop_mode);", effective_publish);
  const auto hdr_publish = capture.find("hdr_event->raise(std::move(hdr_info));", hdr_snapshot);
  ASSERT_NE(hdr_snapshot, std::string::npos);
  ASSERT_NE(encoder_init, std::string::npos);
  ASSERT_NE(reject_failed_session, std::string::npos);
  ASSERT_NE(effective_publish, std::string::npos);
  ASSERT_NE(completion_publish, std::string::npos);
  ASSERT_NE(hdr_publish, std::string::npos);
  EXPECT_LT(encoder_init, reject_failed_session);
  EXPECT_LT(reject_failed_session, hdr_snapshot);
  EXPECT_LT(hdr_snapshot, effective_publish);
  EXPECT_LT(effective_publish, completion_publish);
  EXPECT_LT(hdr_snapshot, hdr_publish);
}

TEST(AtomicPresentationOrderingTests, AppliesImmutableModeBeforeEncoderAndAcksAfterRollback) {
  const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  const auto stream_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/stream_live_mode.cpp");
  ASSERT_FALSE(video_source.empty());
  ASSERT_FALSE(stream_source.empty());

  // live_mode_state_t owns the transitions. A drained request installs the desired Host SBS mode
  // from its own immutable queue entry, and completion answers through the atomic transaction.
  const auto state_begin = video_source.find("class live_mode_state_t {");
  const auto state_end = video_source.find("\n  };\n", state_begin);
  ASSERT_NE(state_begin, std::string::npos);
  ASSERT_NE(state_end, std::string::npos);
  const auto state = video_source.substr(state_begin, state_end - state_begin);
  const auto apply_request = state.find("void apply_request(");
  const auto apply_install = state.find("install(mode, config);", apply_request);
  const auto apply_end = state.find("void refuse_unsupported_host_sbs(", apply_request);
  const auto install = state.find("void install(const video_mode_change_t &mode, config_t &config) {");
  const auto immutable_mode = state.find("set_sbs_mode(mode.requested_sbs_mode, config);", install);
  const auto complete_requests = state.find("void complete_requests(");
  const auto complete_transaction = state.find(
    "atomic_presentation->complete(video_mode_applied_t",
    complete_requests
  );
  ASSERT_NE(apply_request, std::string::npos);
  ASSERT_NE(apply_install, std::string::npos);
  ASSERT_NE(apply_end, std::string::npos);
  ASSERT_NE(install, std::string::npos);
  ASSERT_NE(immutable_mode, std::string::npos);
  ASSERT_NE(complete_requests, std::string::npos);
  ASSERT_NE(complete_transaction, std::string::npos);
  EXPECT_LT(apply_install, apply_end);

  // capture_async runs those transitions as named steps, in this order.
  const auto request_drain = video_source.find("while (video_mode_event->peek())");
  const auto apply_step = video_source.find(
    "live_mode.apply_request(*mode, config, capture_session, sbs_depth_status_event);",
    request_drain
  );
  const auto session_config = video_source.find("config_t session_config = config;", apply_step);
  const auto encoder_success = video_source.find("auto encode_session = make_encode_session(", session_config);
  const auto reject_failed_session = video_source.find("if (!encode_session) {", encoder_success);
  const auto state_publish = video_source.find(
    "config.effective_mode->publish(effective_mode);",
    reject_failed_session
  );
  const auto completion = video_source.find(
    "live_mode.complete_requests(config.atomic_presentation, effective_mode, desktop_mode);",
    state_publish
  );
  ASSERT_NE(request_drain, std::string::npos);
  ASSERT_NE(apply_step, std::string::npos);
  ASSERT_NE(session_config, std::string::npos);
  ASSERT_NE(encoder_success, std::string::npos);
  ASSERT_NE(reject_failed_session, std::string::npos);
  ASSERT_NE(state_publish, std::string::npos);
  ASSERT_NE(completion, std::string::npos);
  EXPECT_LT(apply_step, session_config);
  EXPECT_LT(session_config, encoder_success);
  EXPECT_LT(encoder_success, reject_failed_session);
  EXPECT_LT(reject_failed_session, state_publish);
  EXPECT_LT(state_publish, completion);

  const auto rollback_state = stream_source.find("bool rollback_restored_desktop = true;");
  // The worker's helper of that name is the one place that reaches the process.
  ASSERT_NE(
    stream_source.find("return proc::proc.apply_live_video_mode(width, height, fps_millihz, launch_session_id);"),
    std::string::npos
  );
  const auto rollback_call = stream_source.find(
    "const auto rollback_result = apply_live_video_mode(",
    rollback_state
  );
  const auto rollback_failure = stream_source.find(
    "rollback_restored_desktop = false;",
    rollback_call
  );
  const auto ack_after_rollback = stream_source.find(
    "queue_live_video_mode_ack(",
    rollback_failure
  );
  const auto reconnect_status = stream_source.find(
    "live_video_mode_ack_e::rejected_needs_reconnect",
    ack_after_rollback
  );
  ASSERT_NE(rollback_state, std::string::npos);
  ASSERT_NE(rollback_call, std::string::npos);
  ASSERT_NE(rollback_failure, std::string::npos);
  ASSERT_NE(reconnect_status, std::string::npos);
  ASSERT_NE(ack_after_rollback, std::string::npos);
  EXPECT_LT(rollback_call, rollback_failure);
  EXPECT_LT(rollback_failure, ack_after_rollback);
  EXPECT_LT(ack_after_rollback, reconnect_status);
}

TEST(CaptureShutdownPolicyTests, EitherQueueCancelsDisplayReleaseWait) {
  EXPECT_FALSE(video::detail::capture_display_release_wait_cancelled(true, true));
  EXPECT_TRUE(video::detail::capture_display_release_wait_cancelled(false, true));
  EXPECT_TRUE(video::detail::capture_display_release_wait_cancelled(true, false));
  EXPECT_TRUE(video::detail::capture_display_release_wait_cancelled(false, false));
}

TEST(AsyncTeardownWorkerTests, ExplicitDrainTracksWorkersAndSealsLateLaunches) {
  using namespace std::chrono_literals;
  video::detail::tracked_async_worker_pool_t workers;
  std::promise<void> started;
  auto started_future = started.get_future();
  std::promise<void> release;
  auto release_future = release.get_future();
  std::atomic<bool> completed {false};
  std::atomic<bool> drained {false};

  std::packaged_task<void()> task([&]() {
    started.set_value();
    release_future.wait();
    completed.store(true, std::memory_order_release);
  });
  workers.launch(std::move(task));
  const auto started_status = started_future.wait_for(2s);
  if (started_status != std::future_status::ready) {
    release.set_value();
    FAIL() << "Tracked teardown worker did not start.";
  }

  std::thread drainer([&]() {
    workers.seal_and_drain();
    drained.store(true, std::memory_order_release);
  });
  EXPECT_FALSE(drained.load(std::memory_order_acquire));
  release.set_value();
  drainer.join();
  EXPECT_TRUE(completed.load(std::memory_order_acquire));
  EXPECT_TRUE(drained.load(std::memory_order_acquire));
  EXPECT_TRUE(workers.sealed());

  // A contract violation after the process boundary must fail closed on the caller rather than
  // silently detach work beyond process-owned globals.
  const auto caller = std::this_thread::get_id();
  std::thread::id late_worker;
  std::packaged_task<void()> late([&]() {
    late_worker = std::this_thread::get_id();
  });
  workers.launch(std::move(late));
  EXPECT_EQ(late_worker, caller);
}

namespace {
  using namespace std::chrono_literals;

  // An early attempt: no stable frame count or tenure. Equal epochs mean no mode change was seen.
  video::capture_attempt_t early_attempt(
    std::uint64_t display_epoch_at_open,
    std::uint64_t display_epoch_at_end,
    platf::capture_e result = platf::capture_e::reinit,
    platf::capture_backend_e backend = platf::capture_backend_e::ddup
  ) {
    return {backend, result, 1, std::chrono::milliseconds(100), display_epoch_at_open, display_epoch_at_end};
  }
}  // namespace

TEST(CaptureBackendFailoverTest, RepeatedEarlyDdupFailuresLatchWgc) {
  video::capture_backend_failover_t failover;

  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  EXPECT_TRUE(failover.note_capture_result(early_attempt(7, 7, platf::capture_e::error)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);

  // The latch is reported once; later DDUP results cannot report or undo it.
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, StableDdupTenureForgivesOneOffReinit) {
  video::capture_backend_failover_t failover;
  EXPECT_FALSE(failover.note_capture_result(early_attempt(1, 1)));
  EXPECT_FALSE(failover.note_capture_result({
    platf::capture_backend_e::ddup,
    platf::capture_e::reinit,
    1,
    std::chrono::seconds(3),
    1,
    1,
  }));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(1, 1, platf::capture_e::error)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  // A frame-count-stable tenure also clears the pending failure.
  EXPECT_FALSE(failover.note_capture_result({
    platf::capture_backend_e::ddup,
    platf::capture_e::reinit,
    120,
    std::chrono::milliseconds(500),
    1,
    1,
  }));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(1, 1)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
}

TEST(CaptureBackendFailoverTest, AChangeTheDesktopIsStillSettlingFromExplainsEarlyFailures) {
  // One topology change can defeat several duplications in a row after its only notification:
  // the epoch is the same at open and at end, but the change is a moment old.
  video::capture_backend_failover_t failover;
  const auto settling = [](std::chrono::milliseconds since_change) {
    auto attempt = early_attempt(7, 7);
    attempt.since_display_change = since_change;
    return attempt;
  };

  for (const auto since_change : {540ms, 1830ms, 3000ms}) {
    EXPECT_FALSE(failover.note_capture_result(settling(since_change)));
  }
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  // Past the settle time the same pair is unexplained again and latches.
  EXPECT_FALSE(failover.note_capture_result(settling(3001ms)));
  EXPECT_TRUE(failover.note_capture_result(settling(4000ms)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, ASettlingFailureClearsAnEarlierUnexplainedOne) {
  video::capture_backend_failover_t failover;
  auto settling = early_attempt(7, 7);
  settling.since_display_change = 1s;

  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_FALSE(failover.note_capture_result(settling));
  // Only an unbroken pair latches.
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
  EXPECT_TRUE(failover.note_capture_result(early_attempt(7, 7)));
}

TEST(CaptureBackendFailoverTest, ADisplayChangeReleasesALatchMadeByFailures) {
  video::capture_backend_failover_t failover;
  const auto wgc_attempt = [](std::uint64_t at_open, std::uint64_t at_end) {
    return early_attempt(at_open, at_end, platf::capture_e::reinit, platf::capture_backend_e::wgc);
  };
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(7, 7)));
  failover.note_backend_opened(platf::capture_backend_e::wgc, 7);

  // WGC restarting on the unchanged desktop keeps the latch.
  EXPECT_FALSE(failover.note_capture_result(wgc_attempt(7, 7)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);

  // The desktop that defeated DDUP changed: the next open tries DDUP again.
  EXPECT_FALSE(failover.note_capture_result(wgc_attempt(7, 8)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  // DDUP starts with clean evidence and can latch again, reported again.
  EXPECT_FALSE(failover.note_capture_result(early_attempt(8, 8)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(8, 8)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, AStandInAttemptEndsWhenTheDisplayChangesAfterTheLatch) {
  // WGC keeps capturing through a change that leaves its own output alone, so the capture loop
  // asks while the attempt is open instead of waiting for it to return.
  video::capture_backend_failover_t failover;
  EXPECT_FALSE(failover.ddup_retry_due(8));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(7, 7)));
  failover.note_backend_opened(platf::capture_backend_e::wgc, 7);
  EXPECT_FALSE(failover.ddup_retry_due(7));
  EXPECT_TRUE(failover.ddup_retry_due(8));
}

TEST(CaptureBackendFailoverTest, AChangeReportedBetweenStandInAttemptsStillReleasesTheLatch) {
  // The notification arrived after one WGC attempt returned and before the next was opened, so
  // that attempt opens and ends on the new epoch.
  video::capture_backend_failover_t failover;
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(7, 7)));
  failover.note_backend_opened(platf::capture_backend_e::wgc, 8);
  EXPECT_TRUE(failover.ddup_retry_due(8));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(8, 8, platf::capture_e::reinit, platf::capture_backend_e::wgc)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
}

TEST(CaptureBackendFailoverTest, ADdupOpenThatFailsAfterTheReleaseIsRetriedAtTheNextChange) {
  video::capture_backend_failover_t failover;
  failover.note_backend_opened(platf::capture_backend_e::ddup, 7);
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 7)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(7, 7)));
  failover.note_backend_opened(platf::capture_backend_e::wgc, 7);
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 8, platf::capture_e::reinit, platf::capture_backend_e::wgc)));
  ASSERT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  // DDUP was asked for and the display fell back to WGC: still a stand-in, not the display's kind.
  failover.note_backend_opened(platf::capture_backend_e::wgc, 8);
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
  EXPECT_FALSE(failover.ddup_retry_due(8));
  EXPECT_TRUE(failover.ddup_retry_due(9));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(8, 9, platf::capture_e::reinit, platf::capture_backend_e::wgc)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
}

TEST(CaptureBackendFailoverTest, ADisplayThatOpenedAsWgcIsNotReleasedByADisplayChange) {
  // DDUP could not open this display at all; a mode change is no reason to expect otherwise.
  video::capture_backend_failover_t failover;
  failover.note_backend_opened(platf::capture_backend_e::wgc, 7);
  EXPECT_FALSE(failover.ddup_retry_due(8));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(7, 8, platf::capture_e::reinit, platf::capture_backend_e::wgc)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, TheProcessRecordsHowRecentItsNewestDisplayChangeIs) {
  platf::note_display_change();
  const auto since_change = platf::time_since_display_change();
  ASSERT_TRUE(since_change);
  EXPECT_GE(*since_change, 0ns);
  EXPECT_LT(*since_change, video::capture_backend_failover_t::display_settle_time);
}

TEST(CaptureBackendFailoverTest, WgcSelectionDoesNotOscillate) {
  video::capture_backend_failover_t failover;
  failover.note_backend_opened(platf::capture_backend_e::wgc, 7);
  EXPECT_FALSE(failover.note_capture_result(early_attempt(0, 0, platf::capture_e::error, platf::capture_backend_e::wgc)));
  EXPECT_FALSE(failover.note_capture_result({
    platf::capture_backend_e::ddup,
    platf::capture_e::reinit,
    240,
    std::chrono::seconds(3),
    0,
    0,
  }));

  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);

  failover.reset();
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
}

TEST(CaptureBackendFailoverTest, RestartsExplainedByDisplayModeChangesNeverLatch) {
  video::capture_backend_failover_t failover;
  // A game re-entering exclusive fullscreen at another rate, then the host restoring the session
  // rate, restarts every short duplication. Each attempt observed its own mode change.
  std::uint64_t epoch = 40;
  for (int restart = 0; restart < 12; ++restart) {
    const auto opened = epoch;
    epoch += restart % 2 ? 2 : 1;  // A host-applied change notes before and after its mode set.
    EXPECT_FALSE(failover.note_capture_result(early_attempt(opened, epoch, restart % 3 ? platf::capture_e::reinit : platf::capture_e::error)));
    EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
  }

  // Explained restarts do not count toward the pair either: two later unexplained ones still latch.
  EXPECT_FALSE(failover.note_capture_result(early_attempt(epoch, epoch)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(epoch, epoch)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, LateDisplayChangeNotificationExplainsTheEarlierFailure) {
  video::capture_backend_failover_t failover;
  // DDUP reported the loss before Windows delivered WM_DISPLAYCHANGE; it arrived during reopen.
  EXPECT_FALSE(failover.note_capture_result(early_attempt(5, 5)));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(6, 6)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  // The second failure is now the unexplained candidate; an unbroken successor latches.
  EXPECT_TRUE(failover.note_capture_result(early_attempt(6, 6)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, ExplainedRestartClearsAPendingUnexplainedFailure) {
  video::capture_backend_failover_t failover;
  EXPECT_FALSE(failover.note_capture_result(early_attempt(3, 3)));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(3, 4)));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(4, 4)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  // Unrelated outcomes neither count nor clear the evidence.
  EXPECT_FALSE(failover.note_capture_result(early_attempt(4, 4, platf::capture_e::timeout)));
  EXPECT_FALSE(failover.note_capture_result(early_attempt(4, 4, platf::capture_e::reinit, platf::capture_backend_e::wgc)));
  EXPECT_TRUE(failover.note_capture_result(early_attempt(4, 4)));

  // Choosing another display starts a new capture session's evidence.
  failover.reset();
  EXPECT_FALSE(failover.note_capture_result(early_attempt(4, 4)));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);
}

TEST(CaptureBackendFailoverTest, LocalArSharedFailoverReadsTheProcessDisplayChangeEpoch) {
  // Local AR keeps one failover across presenter restarts for its retained source and samples the
  // process-wide epoch before opening and after capture, exactly as the remote capture loop does.
  const auto failover = std::make_shared<video::capture_backend_failover_t>();
  const auto presenter_attempt = [&](bool display_mode_changed) {
    const auto display_epoch_at_open = platf::display_change_epoch();
    if (display_mode_changed) {
      platf::note_display_change();  // WM_DISPLAYCHANGE or a host-applied source refresh.
    }
    return failover->note_capture_result({
      platf::capture_backend_e::ddup,
      platf::capture_e::reinit,
      0,
      std::chrono::milliseconds(50),
      display_epoch_at_open,
      platf::display_change_epoch(),
    });
  };

  for (int restart = 0; restart < 6; ++restart) {
    EXPECT_FALSE(presenter_attempt(true));
  }
  EXPECT_EQ(failover->preferred_backend(), platf::capture_backend_e::ddup);

  EXPECT_FALSE(presenter_attempt(false));
  EXPECT_TRUE(presenter_attempt(false));
  EXPECT_EQ(failover->preferred_backend(), platf::capture_backend_e::wgc);
}

namespace {
  LONG WINAPI accept_color_request(DISPLAYCONFIG_DEVICE_INFO_HEADER *) {
    return ERROR_SUCCESS;
  }
}  // namespace

TEST(CaptureBackendFailoverTest, HostAppliedHdrChangeExplainsTheRestart) {
  // HDR and other Advanced Color requests restart Desktop Duplication without a mode change, and
  // Windows does not document a WM_DISPLAYCHANGE for them. The setter records the change itself.
  video::capture_backend_failover_t failover;
  const platf::display_config::device_info_api_t api {nullptr, accept_color_request};
  const auto attempt = [&](const std::function<void()> &during_capture) {
    const auto display_epoch_at_open = platf::display_change_epoch();
    during_capture();
    return failover.note_capture_result({
      platf::capture_backend_e::ddup,
      platf::capture_e::reinit,
      0,
      std::chrono::milliseconds(50),
      display_epoch_at_open,
      platf::display_change_epoch(),
    });
  };

  EXPECT_FALSE(attempt([] {}));
  // The second early restart would latch, but a host HDR toggle during it explains it.
  EXPECT_FALSE(attempt([&] {
    EXPECT_TRUE(platf::display_config::set_hdr_state(LUID {}, 1, true, api));
  }));
  EXPECT_FALSE(attempt([&] {
    EXPECT_TRUE(platf::display_config::set_wcg_state(LUID {}, 1, false, api));
  }));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::ddup);

  EXPECT_FALSE(attempt([] {}));
  EXPECT_TRUE(attempt([] {}));
  EXPECT_EQ(failover.preferred_backend(), platf::capture_backend_e::wgc);
}

TEST(CaptureBackendFailoverTest, CaptureLoopsBracketEachAttemptWithDisplayChangeEvidence) {
  // Both capture owners sample before opening the display and after capture returns; host mode
  // changes and Windows notifications advance the same process-wide epoch.
  const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video_capture_session.cpp");
  const auto capture_thread = video_source.find("void capture_session_t::run()");
  ASSERT_NE(capture_thread, std::string::npos);
  const auto initial_epoch_assignment = video_source.find("display_epoch_at_open =", capture_thread);
  // The worker reaches the platform through its operations (capture_platform_t), whose
  // production values are platf::display_change_epoch, platf::display and reset_display.
  const auto initial_epoch = video_source.find("platform_.display_change_epoch();", initial_epoch_assignment);
  const auto initial_open = video_source.find("disp = platform_.open_initial_display(", capture_thread);
  const auto reopen_epoch_assignment = video_source.find("display_epoch_at_open =", initial_open);
  const auto reopen_epoch = video_source.find("platform_.display_change_epoch();", reopen_epoch_assignment);
  const auto reopen = video_source.find("platform_.reopen_display(", reopen_epoch);
  ASSERT_NE(initial_epoch_assignment, std::string::npos);
  ASSERT_NE(initial_epoch, std::string::npos);
  ASSERT_NE(initial_open, std::string::npos);
  ASSERT_NE(reopen_epoch_assignment, std::string::npos);
  ASSERT_NE(reopen_epoch, std::string::npos);
  ASSERT_NE(reopen, std::string::npos);
  EXPECT_LT(initial_epoch_assignment, initial_epoch);
  EXPECT_LT(initial_epoch, initial_open);
  EXPECT_LT(reopen_epoch_assignment, reopen_epoch);
  EXPECT_LT(reopen_epoch, reopen);

  const auto display_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/local_presenter.cpp");
  const auto local_epoch = display_source.find("const auto display_epoch_at_open = platf::display_change_epoch();");
  const auto local_open = display_source.find("auto display = platf::display(", local_epoch);
  const auto local_note = display_source.find("config.capture_failover->note_capture_result(", local_open);
  ASSERT_NE(local_epoch, std::string::npos);
  ASSERT_NE(local_open, std::string::npos);
  ASSERT_NE(local_note, std::string::npos);
  EXPECT_NE(display_source.find("display_epoch_at_open,", local_note), std::string::npos);

  const auto vdisplay_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/virtual_display.cpp");
  const auto change = vdisplay_source.find("LONG changeDisplaySettings(");
  const auto change_end = vdisplay_source.find("std::optional<session_mode_record_t> sessionModeRecord(", change);
  ASSERT_NE(change, std::string::npos);
  ASSERT_NE(change_end, std::string::npos);
  const auto body = vdisplay_source.substr(change, change_end - change);
  const auto before = body.find("platf::note_display_change();");
  ASSERT_NE(before, std::string::npos);
  EXPECT_LT(before, body.find("changeBaselineDisplaySettings("));
  EXPECT_GT(body.rfind("platf::note_display_change();"), body.find("applyDisplaySettings("));

  const auto main_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/main.cpp");
  const auto display_change = main_source.find("case WM_DISPLAYCHANGE:");
  ASSERT_NE(display_change, std::string::npos);
  EXPECT_LT(main_source.find("platf::note_display_change();", display_change), main_source.find("return 0;", display_change));
}

struct FramerateX100Test: testing::TestWithParam<std::tuple<std::int32_t, video::rational_t>> {};

TEST_P(FramerateX100Test, ConvertsToExpectedRational) {
  const auto &[x100, expected] = GetParam();
  const auto actual = video::framerate_x100_to_rational(x100);
  EXPECT_EQ(actual.num, expected.num);
  EXPECT_EQ(actual.den, expected.den);
}

INSTANTIATE_TEST_SUITE_P(
  FramerateX100Tests,
  FramerateX100Test,
  testing::Values(
    std::make_tuple(2397, video::rational_t {24000, 1001}),
    std::make_tuple(2398, video::rational_t {24000, 1001}),
    std::make_tuple(2500, video::rational_t {25, 1}),
    std::make_tuple(2997, video::rational_t {30000, 1001}),
    std::make_tuple(3000, video::rational_t {30, 1}),
    std::make_tuple(5994, video::rational_t {60000, 1001}),
    std::make_tuple(6000, video::rational_t {60, 1}),
    std::make_tuple(11988, video::rational_t {120000, 1001}),
    std::make_tuple(23976, video::rational_t {240000, 1001}),
    std::make_tuple(9498, video::rational_t {4749, 50})
  )
);

TEST(HostSbsTelemetryTest, WireVisibleBitAssignmentsAreFrozen) {
  // stream.cpp serializes these masks and the client mirrors them. New flags are append-only:
  // renumbering an existing bit silently changes a running client's interpretation.
  EXPECT_EQ(platf::platform_caps::host_sbs_telemetry_v2, 0x40000000u);
  EXPECT_EQ(video::sbs_telemetry_valid_field::config, 1u << 0);
  EXPECT_EQ(video::sbs_telemetry_valid_field::effective_pop, 1u << 1);
  EXPECT_EQ(video::sbs_telemetry_valid_field::edge, 1u << 2);
  EXPECT_EQ(video::sbs_telemetry_valid_field::anchor, 1u << 4);
  EXPECT_EQ(video::sbs_telemetry_valid_field::subject, 1u << 5);
  EXPECT_EQ(video::sbs_telemetry_valid_field::valid_fraction, 1u << 6);
  EXPECT_EQ(video::sbs_telemetry_valid_field::range, 1u << 7);
  EXPECT_EQ(video::sbs_telemetry_valid_field::faults, 1u << 10);
  EXPECT_EQ(video::sbs_telemetry_valid_field::reserved, (1u << 3) | (1u << 8) | (1u << 9));

  EXPECT_EQ(video::sbs_telemetry_runtime_flag::profile_initialized, 1u << 0);
  EXPECT_EQ(video::sbs_telemetry_runtime_flag::adaptive_enabled, 1u << 1);
  EXPECT_EQ(video::sbs_telemetry_runtime_flag::pop_classified, 1u << 2);
  EXPECT_EQ(video::sbs_telemetry_runtime_flag::anchor_valid, 1u << 3);
  EXPECT_EQ(video::sbs_telemetry_runtime_flag::range_collapsed, 1u << 6);
  EXPECT_EQ(video::sbs_telemetry_runtime_flag::depth_ready, 1u << 7);
  EXPECT_EQ(video::sbs_telemetry_runtime_flag::reserved, (1u << 4) | (1u << 5) | (1u << 8));
}

TEST(HostSbsTelemetryTest, RendererConfigUsesNeutralWirePlaneForV2) {
  config::video_t::sbs_t settings;
  settings.pop_strength = 1.5;

  video::sbs_telemetry_snapshot_t v2;
  v2.runtime_flags = video::sbs_telemetry_runtime_flag::adaptive_enabled;
  video::apply_sbs_telemetry_config(v2, settings);
  // Telemetry v1 cannot encode V2's continuously tracked coordinate policy. Its neutral compatibility
  // value is a protocol placeholder and must not imply a configurable V2 plane.
  EXPECT_EQ(v2.zero_plane_mode, 2);
  EXPECT_FLOAT_EQ(v2.pop_floor, 1.5f);
  EXPECT_FLOAT_EQ(v2.pop_ceiling, 1.5f);
  EXPECT_FLOAT_EQ(v2.effective_pop, 1.5f);
  EXPECT_EQ(
    v2.runtime_flags & video::sbs_telemetry_runtime_flag::adaptive_enabled,
    0u
  );
  EXPECT_NE(v2.valid_fields & video::sbs_telemetry_valid_field::config, 0u);
}

TEST(HostSbsTelemetryTest, SubscriptionLatchIsDisabledUntilExplicitlyEnabled) {
  video::sbs_telemetry_subscription_t subscription;
  EXPECT_FALSE(subscription.enabled());
  EXPECT_FALSE(subscription.focused());
  EXPECT_EQ(subscription.interval_ms(), 500);

  subscription.update(true, true, 125);
  EXPECT_TRUE(subscription.enabled());
  EXPECT_TRUE(subscription.focused());
  EXPECT_EQ(subscription.interval_ms(), 125);

  subscription.update(false, false, 750);
  EXPECT_FALSE(subscription.enabled());
  EXPECT_FALSE(subscription.focused());
  EXPECT_EQ(subscription.interval_ms(), 750);
}

TEST(HostSbsTelemetryTest, RendererGenerationsAreNonzeroAndAdvance) {
  const auto first = video::next_sbs_telemetry_generation();
  const auto second = video::next_sbs_telemetry_generation();
  EXPECT_NE(first, 0u);
  EXPECT_NE(second, 0u);
  EXPECT_NE(first, second);
}

TEST(HostSbsDimensionsTest, KeepsFourKPerEyeForHevcAndAv1) {
  for (const int video_format : {1, 2}) {
    const auto dimensions = video::host_sbs_output_dimensions(
      3840,
      2160,
      video_format,
      8192,
      8192
    );
    EXPECT_EQ(dimensions.width, 7680);
    EXPECT_EQ(dimensions.height, 2160);
  }
}

TEST(HostSbsDimensionsTest, HonorsStricterConfiguredLimit) {
  const auto dimensions = video::host_sbs_output_dimensions(2560, 1440, 2, 3840, 8192);
  EXPECT_EQ(dimensions.width, 3840);
  EXPECT_EQ(dimensions.height, 1080);
}

TEST(HostSbsDimensionsTest, CapsFiveKPerEyeToCurrentNvencLimit) {
  const auto dimensions = video::host_sbs_output_dimensions(5120, 2160, 2, 8192, 8192);
  EXPECT_EQ(dimensions.width, 8192);
  EXPECT_EQ(dimensions.height, 1728);
}

TEST(HostSbsDimensionsTest, HonorsLowerRuntimeCodecCapability) {
  const auto dimensions = video::host_sbs_output_dimensions(3840, 2160, 1, 8192, 4096);
  EXPECT_EQ(dimensions.width, 4096);
  EXPECT_EQ(dimensions.height, 1152);
}

TEST(HostSbsDimensionsTest, CapsPortraitAgainstBothH264Axes) {
  const auto dimensions = video::host_sbs_output_dimensions(
    2160,
    5120,
    0,
    8192,
    4096,
    4096
  );
  EXPECT_EQ(dimensions.width, 3456);
  EXPECT_EQ(dimensions.height, 4096);
}

TEST(HostSbsDimensionsTest, KeepsPortraitWithinHevcAndAv1Limits) {
  for (const int video_format : {1, 2}) {
    const auto dimensions = video::host_sbs_output_dimensions(
      2160,
      5120,
      video_format,
      8192,
      8192,
      8192
    );
    EXPECT_EQ(dimensions.width, 4320);
    EXPECT_EQ(dimensions.height, 5120);
  }
}

TEST(HostSbsDimensionsTest, UsesMeasuredH264Capability) {
  const auto dimensions = video::host_sbs_output_dimensions(3840, 2160, 0, 8192);
  EXPECT_EQ(dimensions.width, 4096);
  EXPECT_EQ(dimensions.height, 1152);
}

TEST(HostSbsDimensionsTest, AlignsEachEyeToWholeChromaCells) {
  const auto odd_eye = video::host_sbs_output_dimensions(1919, 1081, 1, 8192, 8192);
  EXPECT_EQ(odd_eye.width, 3836);
  EXPECT_EQ(odd_eye.height, 1080);

  const auto configured = video::host_sbs_output_dimensions(3840, 2160, 1, 3838, 8192);
  EXPECT_EQ(configured.width, 3836);
  EXPECT_EQ(configured.height, 1078);

  const auto runtime = video::host_sbs_output_dimensions(3840, 2160, 1, 8192, 3838);
  EXPECT_EQ(runtime.width, configured.width);
  EXPECT_EQ(runtime.height, configured.height);
}

TEST(HostSbsDimensionsTest, HeightLimitedFitAlsoKeepsAnEvenEyeWidth) {
  const auto dimensions = video::host_sbs_output_dimensions(1919, 3000, 1, 8192, 8192, 2160);
  EXPECT_EQ(dimensions.width, 2760);
  EXPECT_EQ(dimensions.height, 2160);
}

TEST(HostSbsDimensionsTest, NeverRoundsPastRuntimeOrConfiguredCaps) {
  for (int cap_width = 3800; cap_width <= 3840; ++cap_width) {
    for (int cap_height = 1075; cap_height <= 1085; ++cap_height) {
      const auto dimensions = video::host_sbs_output_dimensions(
        1919,
        1200,
        1,
        cap_width + 2,
        cap_width,
        cap_height
      );
      EXPECT_LE(dimensions.width, cap_width);
      EXPECT_LE(dimensions.height, cap_height);
      EXPECT_EQ(dimensions.width % 4, 0);
      EXPECT_EQ(dimensions.height % 2, 0);
      // Alignment costs less than four packed columns and two rows around the aspect fit.
      EXPECT_LE(std::abs(dimensions.width * 1200 - dimensions.height * 3838), 4 * 1200 + 2 * 3838);
    }
  }
  const auto too_narrow = video::host_sbs_output_dimensions(1920, 1080, 1, 8192, 3);
  EXPECT_EQ(too_narrow.width, 0);
  EXPECT_EQ(too_narrow.height, 0);
  const auto too_short = video::host_sbs_output_dimensions(1920, 1080, 1, 8192, 8192, 1);
  EXPECT_EQ(too_short.width, 0);
  EXPECT_EQ(too_short.height, 0);
}

TEST(ClampEncodeDimensionsTest, PassesThroughAnEncodableMode) {
  for (const int video_format : {0, 1, 2}) {
    const auto dimensions = video::clamp_encode_dimensions(1920, 1080, video_format, 8192);
    EXPECT_EQ(dimensions.width, 1920);
    EXPECT_EQ(dimensions.height, 1080);
  }
}

TEST(ClampEncodeDimensionsTest, CapsAnOversizedRequestPreservingAspect) {
  // A live 0x3007 request can name any width the wire format carries. H.264 tops out at 4096, so
  // the request must be capped rather than refused: a failed non-SBS encoder creation ends the
  // whole session, whereas capping always produces a creatable mode.
  const auto dimensions = video::clamp_encode_dimensions(8192, 4320, 0, 8192);
  EXPECT_EQ(dimensions.width, 4096);
  EXPECT_EQ(dimensions.height, 2160);
}

TEST(ClampEncodeDimensionsTest, CapsTallRequestAgainstRuntimeHeight) {
  const auto dimensions = video::clamp_encode_dimensions(
    2160,
    5120,
    0,
    4096,
    4096
  );
  EXPECT_EQ(dimensions.width, 1728);
  EXPECT_EQ(dimensions.height, 4096);
}

TEST(ClampEncodeDimensionsTest, HonorsLowerRuntimeCodecCapability) {
  const auto dimensions = video::clamp_encode_dimensions(7680, 4320, 1, 4096);
  EXPECT_EQ(dimensions.width, 4096);
  EXPECT_EQ(dimensions.height, 2304);
}

TEST(ClampEncodeDimensionsTest, IgnoresAnUnknownRuntimeCapability) {
  // A zero runtime capability means "not probed yet"; the conservative per-codec ceiling applies.
  const auto hevc = video::clamp_encode_dimensions(7680, 4320, 1, 0);
  EXPECT_EQ(hevc.width, 7680);
  EXPECT_EQ(hevc.height, 4320);

  const auto h264 = video::clamp_encode_dimensions(7680, 4320, 0, 0);
  EXPECT_EQ(h264.width, 4096);
  EXPECT_EQ(h264.height, 2304);
}

TEST(ClampEncodeDimensionsTest, AlwaysProducesAnEvenEncodableSize) {
  // 4:2:0 subsampling means an odd derived height would be unencodable, and a degenerate cap must
  // still leave a usable surface rather than a zero-sized one.
  const auto scaled = video::clamp_encode_dimensions(4098, 1081, 0, 4096);
  EXPECT_EQ(scaled.width, 4096);
  EXPECT_EQ(scaled.height % 2, 0);
  EXPECT_GT(scaled.height, 0);

  const auto unscaled_odd = video::clamp_encode_dimensions(1921, 1081, 0, 4096, 4096);
  EXPECT_EQ(unscaled_odd.width, 1920);
  EXPECT_EQ(unscaled_odd.height, 1080);

  const auto degenerate = video::clamp_encode_dimensions(4096, 2160, 0, 1);
  EXPECT_EQ(degenerate.width, 2);
  EXPECT_GE(degenerate.height, 2);
  EXPECT_EQ(degenerate.height % 2, 0);
}

TEST(EncodeDimensionLimitsTest, HostSbsAndOrdinaryClampShareRuntimeCeilings) {
  const auto packed = video::host_sbs_output_dimensions(
    5000,
    3000,
    1,
    8192,
    7000,
    2800
  );
  const auto ordinary = video::clamp_encode_dimensions(
    10000,
    3000,
    1,
    7000,
    2800
  );

  EXPECT_EQ(packed.width, ordinary.width);
  EXPECT_EQ(packed.height, ordinary.height);
  EXPECT_LE(packed.width, 7000);
  EXPECT_LE(packed.height, 2800);
}

TEST(VideoPacketLifetimeTest, QueuedPacketRetainsOriginatingPoolUntilConsumption) {
  auto packets = std::make_shared<safe::queue_t<video::packet_t>>(video::ENCODED_PACKET_QUEUE_LIMIT);
  std::weak_ptr<video::encoded_frame_buffer_pool_t> pool;
  const std::uint8_t *storage = nullptr;
  std::size_t capacity = 0;
  {
    auto producer_pool = std::make_shared<video::encoded_frame_buffer_pool_t>();
    pool = producer_pool;
    std::vector<std::uint8_t> produced(256, 0x5A);
    storage = produced.data();
    capacity = produced.capacity();
    packets->raise(std::make_unique<video::encoded_packet_t>(std::move(produced), 7, true, producer_pool));
  }
  EXPECT_FALSE(pool.expired());
  auto consumed = packets->pop(0ms);
  ASSERT_TRUE(consumed);
  packets->stop();
  packets.reset();
  EXPECT_EQ(consumed->data(), storage);
  EXPECT_EQ(consumed->data_size(), 256u);
  EXPECT_TRUE(std::all_of(consumed->data(), consumed->data() + consumed->data_size(), [](auto byte) {
    return byte == 0x5A;
  }));
  auto retained_pool = pool.lock();
  ASSERT_TRUE(retained_pool);
  consumed.reset();
  auto recycled = retained_pool->acquire();
  EXPECT_TRUE(recycled.empty());
  EXPECT_GE(recycled.capacity(), capacity);
  retained_pool.reset();
  EXPECT_TRUE(pool.expired());
}

TEST(VideoPacketLifetimeTest, OverflowDiscardRecyclesEveryPacketToItsOriginatingPool) {
  constexpr auto packet_count = static_cast<std::size_t>(video::ENCODED_PACKET_QUEUE_LIMIT) + 1;
  std::array<std::shared_ptr<video::encoded_frame_buffer_pool_t>, packet_count> pools;
  std::array<const std::uint8_t *, packet_count> storage {};
  std::array<std::size_t, packet_count> capacities {};
  auto packets = std::make_shared<safe::queue_t<video::packet_t>>(video::ENCODED_PACKET_QUEUE_LIMIT);
  const auto make_packet = [&](std::size_t index) {
    pools[index] = std::make_shared<video::encoded_frame_buffer_pool_t>();
    std::vector<std::uint8_t> produced(256 + index * 64, static_cast<std::uint8_t>(index + 1));
    storage[index] = produced.data();
    capacities[index] = produced.capacity();
    return std::make_unique<video::encoded_packet_t>(std::move(produced), index + 1, false, pools[index]);
  };
  for (std::size_t index = 0; index < video::ENCODED_PACKET_QUEUE_LIMIT; ++index) {
    packets->raise(make_packet(index));
  }

  // The rejected temporary is destroyed at this statement's end, like a discarded producer packet.
  const auto result = packets->raise_with_overflow_policy(false, make_packet(packet_count - 1));
  EXPECT_FALSE(result.queued);
  EXPECT_EQ(result.dropped, video::ENCODED_PACKET_QUEUE_LIMIT);
  EXPECT_TRUE(packets->running());
  EXPECT_FALSE(packets->peek());
  EXPECT_FALSE(packets->pop(0ms));
  packets.reset();

  for (std::size_t index = 0; index < pools.size(); ++index) {
    SCOPED_TRACE(index);
    auto recycled = pools[index]->acquire();
    EXPECT_TRUE(recycled.empty());
    EXPECT_EQ(recycled.data(), storage[index]);
    EXPECT_EQ(recycled.capacity(), capacities[index]);
    const auto duplicate = pools[index]->acquire();
    EXPECT_TRUE(duplicate.empty());
    EXPECT_EQ(duplicate.capacity(), 0u);
  }
}

TEST(VideoPacketLifetimeTest, StoppedNonemptyQueueRetainsPacketsUntilQueueDestruction) {
  std::array<std::shared_ptr<video::encoded_frame_buffer_pool_t>, 2> pools;
  std::array<const std::uint8_t *, 2> storage {};
  std::array<std::size_t, 2> capacities {};
  auto packets = std::make_shared<safe::queue_t<video::packet_t>>(video::ENCODED_PACKET_QUEUE_LIMIT);
  for (std::size_t index = 0; index < pools.size(); ++index) {
    pools[index] = std::make_shared<video::encoded_frame_buffer_pool_t>();
    std::vector<std::uint8_t> produced(384 + index * 64, static_cast<std::uint8_t>(index + 1));
    storage[index] = produced.data();
    capacities[index] = produced.capacity();
    packets->raise(std::make_unique<video::encoded_packet_t>(std::move(produced), index + 1, true, pools[index]));
  }
  ASSERT_TRUE(packets->peek());
  packets->stop();
  EXPECT_FALSE(packets->running());
  EXPECT_FALSE(packets->pop(0ms));
  for (const auto &pool : pools) {
    const auto premature = pool->acquire();
    EXPECT_TRUE(premature.empty());
    EXPECT_EQ(premature.capacity(), 0u);
  }

  packets.reset();
  for (std::size_t index = 0; index < pools.size(); ++index) {
    SCOPED_TRACE(index);
    auto recycled = pools[index]->acquire();
    EXPECT_TRUE(recycled.empty());
    EXPECT_EQ(recycled.data(), storage[index]);
    EXPECT_EQ(recycled.capacity(), capacities[index]);
    const auto duplicate = pools[index]->acquire();
    EXPECT_TRUE(duplicate.empty());
    EXPECT_EQ(duplicate.capacity(), 0u);
  }
}

TEST(EncodePipelineWiringTest, ExitsRecoveryAndInvalidationKeepTheirOneAtATimeGuarantees) {
  // encode_run() with pictures in flight (Game 3D): guarantees encode_frame() gave by returning only
  // once its picture completed, checked on the loop's own source.
  const auto source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  ASSERT_FALSE(source.empty());
  const auto run = source.find("void encode_run(");
  ASSERT_NE(run, std::string::npos);

  // A lifecycle exit is clean only once the pictures in flight were delivered: one that fails
  // while they drain keeps `failed`, so recovery tracks the teardown that blocks new encoders.
  const auto lifecycle = source.find("auto lifecycle_change_requested = [&]()", run);
  const auto lifecycle_drain = source.find("if (pipeline && !pipeline->drain()) {", lifecycle);
  const auto clean_exit = source.find("failed = false;", lifecycle);
  ASSERT_NE(lifecycle, std::string::npos);
  ASSERT_NE(lifecycle_drain, std::string::npos);
  ASSERT_NE(clean_exit, std::string::npos);
  EXPECT_LT(lifecycle_drain, clean_exit);

  // The retrieving thread discards deltas submitted behind an overflow drop until the recovery IDR.
  const auto gate = source.find("!recovery_gate.admits(encoded_frame.idr)", run);
  const auto publish = source.find("publish_encoded_frame(std::move(encoded_frame), frame, *session", run);
  const auto gate_update = source.find("recovery_gate.published(result.request_idr);", run);
  ASSERT_NE(gate, std::string::npos);
  ASSERT_NE(publish, std::string::npos);
  ASSERT_NE(gate_update, std::string::npos);
  EXPECT_LT(gate, publish);
  EXPECT_LT(publish, gate_update);

  // Only an actual invalidation waits for the pictures in flight.
  const auto invalidation = source.find("while (auto frames = invalidate_ref_frames_events->pop(0ms))", lifecycle);
  const auto invalidation_drain = source.find("session->invalidation_needs_drain(frames->first, frames->second) && !pipeline->drain()", invalidation);
  const auto invalidate = source.find("session->invalidate_ref_frames(frames->first, frames->second);", invalidation);
  ASSERT_NE(invalidation, std::string::npos);
  ASSERT_NE(invalidation_drain, std::string::npos);
  ASSERT_NE(invalidate, std::string::npos);
  EXPECT_LT(invalidation_drain, invalidate);
}
