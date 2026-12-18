/**
 * @file tests/unit/test_video_encode_lifecycle_sources.cpp
 * @brief Encode wake, ready-event, startup input hold and teardown order, read from the sources as text.
 */
#include "test_video_support.h"

TEST(LocalPresenterLifecycleSourceTests, RetainsFinalSourceAndDoesNotSwallowLateReadyEvent) {
  // The local presenter moved out of display_vram.cpp and reaches the converter through a handle.
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/local_presenter.cpp"
  );
  ASSERT_FALSE(display.empty());

  const auto callback_begin = display.find("auto push_image =");
  const auto callback_end = display.find("const auto capture_backend =", callback_begin);
  ASSERT_NE(callback_begin, std::string::npos);
  ASSERT_NE(callback_end, std::string::npos);
  const auto callback = display.substr(callback_begin, callback_end - callback_begin);

  const auto retain = callback.find("retained_presenter_source = std::move(image);");
  const auto observe = callback.find("presenter_retry.observe_source();", retain);
  const auto ready_sample = callback.find("const bool depth_pipeline_ready =", observe);
  const auto process_decision = callback.find("presenter_retry.should_process(", ready_sample);
  const auto latency_wait = callback.find("WaitForSingleObject(frame_latency_waitable, 0)", process_decision);
  const auto ready_pop = callback.find("depth_pipeline_ready_event->pop(0ms);", latency_wait);
  const auto schedule = callback.find("presenter_schedule.begin_frame(std::chrono::steady_clock::now())", latency_wait);
  const auto convert = callback.find("converter.convert_rgb(", ready_pop);
  const auto converted = callback.find("presenter_retry.record_converted();", convert);
  const auto present = callback.find("swapchain->Present1(", converted);
  const auto busy = callback.find("status == DXGI_ERROR_WAS_STILL_DRAWING", present);
  const auto presented = callback.find("presenter_retry.record_presented();", busy);
  ASSERT_NE(retain, std::string::npos);
  ASSERT_NE(observe, std::string::npos);
  ASSERT_NE(ready_sample, std::string::npos);
  ASSERT_NE(process_decision, std::string::npos);
  ASSERT_NE(latency_wait, std::string::npos);
  ASSERT_NE(ready_pop, std::string::npos);
  ASSERT_NE(schedule, std::string::npos);
  ASSERT_NE(convert, std::string::npos);
  ASSERT_NE(converted, std::string::npos);
  ASSERT_NE(present, std::string::npos);
  ASSERT_NE(busy, std::string::npos);
  ASSERT_NE(presented, std::string::npos);
  EXPECT_LT(retain, observe);
  EXPECT_LT(observe, ready_sample);
  EXPECT_LT(ready_sample, process_decision);
  EXPECT_LT(process_decision, latency_wait);
  EXPECT_LT(latency_wait, ready_pop)
    << "A latency-busy return must leave the sampled notification queued.";
  EXPECT_LT(latency_wait, schedule);
  EXPECT_LT(schedule, convert);
  EXPECT_NE(callback.substr(convert, converted - convert).find("presentation_target"), std::string::npos)
    << "Local 3D must pass its owner cadence deadline to conversion.";
  // The converter's RGB wrapper stays with the converter in display_vram.cpp.
  const auto converter_source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  const auto rgb_begin = converter_source.find(" convert_rgb(");
  const auto rgb_end = converter_source.find("bool needs_conversion_poll()", rgb_begin);
  ASSERT_NE(rgb_begin, std::string::npos);
  ASSERT_NE(rgb_end, std::string::npos);
  EXPECT_NE(
    converter_source.substr(rgb_begin, rgb_end - rgb_begin).find("convert(img, presentation_target, &output)"),
    std::string::npos
  ) << "The RGB wrapper must forward the presentation deadline to conversion.";
  EXPECT_LT(ready_pop, convert);
  EXPECT_LT(convert, converted);
  EXPECT_LT(converted, present);
  EXPECT_LT(present, busy);
  EXPECT_LT(busy, presented);

  const auto after_convert = callback.substr(convert, presented - convert);
  EXPECT_EQ(after_convert.find("depth_pipeline_ready_event->peek()"), std::string::npos);
  EXPECT_EQ(after_convert.find("depth_pipeline_ready_event->pop(0ms);"), std::string::npos)
    << "Only the readiness value sampled before conversion may be consumed.";
}

TEST(EncodeReadyEventLifecycleSourceTests, ConsumesOnlyReadinessSampledBeforeConversion) {
  const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  ASSERT_FALSE(video_source.empty());
  const auto encode_run = video_source.find("void encode_run(");
  const auto capture_async = video_source.find("void capture_async(", encode_run);
  ASSERT_NE(encode_run, std::string::npos);
  ASSERT_NE(capture_async, std::string::npos);
  const auto encode_scope = video_source.substr(encode_run, capture_async - encode_run);

  const auto flag = encode_scope.find("bool consume_sampled_depth_pipeline_ready = false;");
  const auto sample = encode_scope.find(
    "consume_sampled_depth_pipeline_ready =",
    flag
  );
  const auto ready_peek = encode_scope.find("depth_pipeline_ready_event->peek();", sample);
  const auto convert = encode_scope.find("convert_frame(*last_img, next_encode_target ? next_encode_target : completion_wait_target)", ready_peek);
  // Any completed conversion consumes it, including one that kept the encoder input.
  const auto consume = encode_scope.find(
    "conversion_ran && consume_sampled_depth_pipeline_ready && depth_pipeline_ready_event",
    convert
  );
  const auto pop = encode_scope.find("depth_pipeline_ready_event->pop(0ms);", consume);
  ASSERT_NE(flag, std::string::npos);
  ASSERT_NE(sample, std::string::npos);
  ASSERT_NE(ready_peek, std::string::npos);
  ASSERT_NE(convert, std::string::npos);
  ASSERT_NE(consume, std::string::npos);
  ASSERT_NE(pop, std::string::npos);
  EXPECT_LT(sample, convert);
  EXPECT_LT(ready_peek, convert);
  EXPECT_LT(convert, consume);
  EXPECT_LT(consume, pop);
  EXPECT_EQ(
    encode_scope.find(
      "if (converted_frame && depth_pipeline_ready_event && depth_pipeline_ready_event->peek())"
    ),
    std::string::npos
  );
}

namespace {
  std::string encode_run_source_scope() {
    const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
    const auto encode_run = video_source.find("void encode_run(");
    const auto capture_async = video_source.find("void capture_async(", encode_run);
    if (encode_run == std::string::npos || capture_async == std::string::npos) {
      return {};
    }
    return video_source.substr(encode_run, capture_async - encode_run);
  }

  // The body of the scope guard declared by `declaration`, which closes at loop-body indentation.
  std::string encode_run_guard_body(const std::string &scope, const std::string &declaration) {
    const auto start = scope.find(declaration);
    const auto end = scope.find("\n    });", start);
    if (start == std::string::npos || end == std::string::npos) {
      return {};
    }
    return scope.substr(start, end - start);
  }
}  // namespace

TEST(EncodeWakeLifecycleSourceTests, ControlStreamSharesTheSessionWakeWithTheEncodeLoop) {
  const auto stream_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/stream.cpp");
  ASSERT_FALSE(stream_source.empty());
  EXPECT_NE(stream_source.find("session->config.monitor.encode_wake = session->video->encode_wake;"), std::string::npos);
}

TEST(EncodeWakeLifecycleSourceTests, RemoteLoopInstallsTheWakeAndUninstallsItBeforeSourceHandoff) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  const auto gate = scope.find("if (config.encode_wake) {");
  const auto install = scope.find("config.encode_wake->install(", gate);
  ASSERT_NE(gate, std::string::npos);
  ASSERT_NE(install, std::string::npos);
  EXPECT_LT(install, scope.find('}', gate)) << "The install must be the gate's own body.";

  // A guard declared later runs first: no wake outlives the loop, and capture copies the
  // desktop again, before the source is handed to a replacement.
  const auto retain = scope.find("auto retain_source = util::fail_guard(");
  const auto release = scope.find("auto release_external_frames = util::fail_guard(");
  ASSERT_NE(retain, std::string::npos);
  ASSERT_NE(release, std::string::npos);
  EXPECT_LT(retain, release);
  const auto release_body = encode_run_guard_body(scope, "auto release_external_frames = util::fail_guard(");
  EXPECT_NE(release_body.find("session->set_external_frame_wake({});"), std::string::npos);
  EXPECT_NE(release_body.find("config.encode_wake->install({});"), std::string::npos);
}

TEST(EncodeWakeLifecycleSourceTests, KeptInputIsNotConvertedContentAndLossRecoveryEncodesAtOnce) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  const auto finish = scope.find("const auto finish_conversion = [&]() {");
  const auto finish_end = scope.find("};", finish);
  ASSERT_NE(finish, std::string::npos);
  ASSERT_NE(finish_end, std::string::npos);
  const auto finish_body = scope.substr(finish, finish_end - finish);
  EXPECT_NE(finish_body.find("converted_frame = !session->conversion_kept_input();"), std::string::npos);
  EXPECT_NE(
    scope.find("recovery_frame_requested = requested_idr_frame || invalidated_ref_frames"),
    std::string::npos
  );
}

TEST(EncodeWakeLifecycleSourceTests, ARecoveryRequestDuringAProviderHoldMakesTheHeldFrameTheRecoveryFrame) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  const auto controls = scope.find("const auto poll_encode_requests =");
  const auto hold = scope.find("hold_timer->sleep_for(*hold);");
  ASSERT_NE(controls, std::string::npos);
  ASSERT_NE(hold, std::string::npos);
  EXPECT_LT(controls, hold);
  // A control wake cannot end the hold. Read both the latest image and the requests that arrived
  // during the hold before converting the recovery picture.
  const auto take = scope.find("pending_source_wait = std::chrono::nanoseconds::zero();", hold);
  const auto pop = scope.find("auto img = detail::pop_encode_image(*images, image_wait, image_deadline_waiter.get());", hold);
  const auto recheck = scope.find("if (!poll_encode_requests(requested_idr_frame, invalidated_ref_frames))", pop);
  const auto convert = scope.find("convert_delivery(schedule.presentation_timestamp", pop);
  ASSERT_NE(take, std::string::npos);
  ASSERT_NE(pop, std::string::npos);
  ASSERT_NE(recheck, std::string::npos);
  ASSERT_NE(convert, std::string::npos);
  EXPECT_LT(take, pop);
  EXPECT_LT(pop, recheck);
  EXPECT_LT(recheck, convert);
}

TEST(EncodeWakeLifecycleSourceTests, EveryImageWaitKeepsItsBoundOnTheDeadlineTimer) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  // Desktop, Host SBS, Game 3D and keepalive image waits are one wait, created before the loop.
  const auto waiter = scope.find("const auto image_deadline_waiter = platf::create_deadline_waiter();");
  const auto loop = scope.find("while (true) {", waiter);
  ASSERT_NE(waiter, std::string::npos);
  ASSERT_NE(loop, std::string::npos);
  EXPECT_NE(scope.find("detail::pop_encode_image(*images, image_wait, image_deadline_waiter.get())", loop), std::string::npos);
  EXPECT_EQ(scope.find("images->pop("), std::string::npos) << "An image wait on the condition variable ends at a scheduler tick.";
  EXPECT_NE(scope.find("loop_stats->set_deadline_timer(image_deadline_waiter != nullptr);"), std::string::npos);
}

TEST(EncodeWakeLifecycleSourceTests, LoopStatsCountEncodesByContentIdentity) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  // A keepalive that re-renders an unchanged export converts, but its encode repeats content.
  const auto classify = scope.find("loop_content.observe(content_timestamp, !converted_frame) == detail::diagnostic_content_e::new_content");
  const auto encode = scope.find("const auto publish_result = encode(", classify);
  const auto record = scope.find("loop_stats->encoded(new_loop_content,", encode);
  ASSERT_NE(classify, std::string::npos);
  ASSERT_NE(encode, std::string::npos);
  ASSERT_NE(record, std::string::npos);
  EXPECT_EQ(scope.find("loop_stats->encoded(converted_frame"), std::string::npos);
}

TEST(EncodeWakeLifecycleSourceTests, KeptInputGammaConversionAdvancesTheProviderSchedule) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  const auto gamma = scope.find("if (!conversion_ran && stream_gamma.pending() && last_img) {");
  const auto failure = scope.find("Could not convert the retained source with stream gamma", gamma);
  const auto kept = scope.find("if (provider_paced && !converted_frame) {", failure);
  const auto advance = scope.find("encode_frame_timestamp = schedule.next_encode_target;", kept);
  const auto next_branch = scope.find("if (!conversion_ran && depth_pipeline_ready_event", gamma);
  ASSERT_NE(gamma, std::string::npos);
  ASSERT_NE(failure, std::string::npos);
  ASSERT_NE(kept, std::string::npos);
  ASSERT_NE(advance, std::string::npos);
  ASSERT_NE(next_branch, std::string::npos);
  EXPECT_LT(advance, next_branch) << "Without the advance, a past target makes the next wait zero.";
}

TEST(RemoteEncodeStartupInputHoldTest, DisplayRetirementPreservesBootAndSameDisplayHandoff) {
  // Reuse an address for two successive owners, as a display allocator is free to do.
  int storage = 0;
  auto open = [&] { return std::shared_ptr<int>(&storage, [](int *) {}); };
  std::weak_ptr<int> previous;
  auto display = open();
  EXPECT_FALSE(video::detail::display_rebuild_needs_startup_hold(previous, display, 1));
  previous = display;
  EXPECT_FALSE(video::detail::display_rebuild_needs_startup_hold(previous, display, 42));

  // Capture can revoke the display after the encoder has returned its retained image.
  display.reset();
  ASSERT_TRUE(previous.expired());
  display = open();
  EXPECT_FALSE(video::detail::display_rebuild_needs_startup_hold(previous, display, 1));
  EXPECT_TRUE(video::detail::display_rebuild_needs_startup_hold(previous, display, 42));
}

TEST(RemoteEncodeStartupInputHoldTest, ReopenedDisplayWaitsForRealPixelsOrTheDeadline) {
  using namespace std::chrono_literals;
  const auto start = std::chrono::steady_clock::time_point {};
  std::weak_ptr<int> retired = std::make_shared<int>(1);
  ASSERT_TRUE(retired.expired());
  const auto display = std::make_shared<int>(2);
  const bool hold = video::detail::display_rebuild_needs_startup_hold(retired, display, 42);
  video::detail::startup_input_hold_t delayed {start, hold};
  // A recovery wake has no pixels. The keepalive at 55 ms cannot end the hold either.
  ASSERT_TRUE(delayed.active(start + 5ms));
  EXPECT_EQ(delayed.wait(start + 5ms, 55ms), 55ms);
  ASSERT_TRUE(delayed.active(start + 55ms));
  ASSERT_TRUE(delayed.active(start + 150ms));
  delayed.replaced();
  EXPECT_FALSE(delayed.active(start + 150ms));

  video::detail::startup_input_hold_t missing {start, hold};
  const auto deadline = start + video::detail::desktop_after_export_wait;
  EXPECT_EQ(missing.wait(deadline - 1ms, 55ms), 1ms);
  EXPECT_TRUE(missing.active(deadline - 1ms));
  EXPECT_FALSE(missing.active(deadline));
}

TEST(EncodeWakeLifecycleSourceTests, ReplacementHoldsAPixelLessPredecessorsStartupInput) {
  const auto scope = encode_run_source_scope();
  ASSERT_FALSE(scope.empty());
  const auto hold = scope.find("detail::startup_input_hold_t startup_input_hold {std::chrono::steady_clock::now(), awaiting_desktop};");
  const auto retain = scope.find("auto retain_source = util::fail_guard(");
  ASSERT_NE(hold, std::string::npos);
  ASSERT_NE(retain, std::string::npos);
  EXPECT_LT(hold, retain) << "The guard reads the hold on exit.";
  const auto retain_body = encode_run_guard_body(scope, "auto retain_source = util::fail_guard(");
  const auto handoff = retain_body.find("source.return_for_rebuild(*images, shutdown_event->peek(), generation.revoked(), holds_pixels);");
  const auto carried = retain_body.find("awaiting_desktop = !holds_pixels || startup_input_hold.active(");
  ASSERT_NE(handoff, std::string::npos);
  ASSERT_NE(carried, std::string::npos);

  // While held, even a recovery request waits for capture, and only the hold bounds that wait.
  EXPECT_NE(scope.find("if (!recovery_frame_requested || images->peek() || hold_startup_input) {"), std::string::npos);
  EXPECT_NE(scope.find("startup_input_hold.wait(wait_started, keepalive_interval)"), std::string::npos);
  EXPECT_NE(scope.find("detail::encode_image_wait(idle_wait, encode_frame_threshold, last_img && !hold_startup_input,"), std::string::npos);
  // No exact hold to a provider's poll target delays a held startup input or a recovery frame.
  EXPECT_NE(scope.find("hold_timer && !hold_startup_input && !recovery_frame_requested && !depth_pipeline_ready ?"), std::string::npos);
  // The capture that ends the hold converts at once; a deferral would wait out the idle interval.
  EXPECT_NE(scope.find("if (!source.due(now, provider_poll_target, recovery_frame_requested || hold_startup_input)) {"), std::string::npos);

  // Neither a keepalive nor a recovery request encodes the held input.
  const auto replaced = scope.find("startup_input_hold.replaced();");
  const auto held = scope.find("} else if (startup_input_hold.active(std::chrono::steady_clock::now())) {", replaced);
  const auto skip = scope.find("continue;", held);
  const auto keepalive_skip = scope.find("if (wake_without_picture && !recovery_frame_requested", held);
  const auto encode = scope.find("const auto publish_result = encode(", held);
  ASSERT_NE(replaced, std::string::npos);
  ASSERT_NE(held, std::string::npos);
  ASSERT_NE(skip, std::string::npos);
  ASSERT_NE(keepalive_skip, std::string::npos);
  ASSERT_NE(encode, std::string::npos);
  EXPECT_LT(skip, keepalive_skip);
  EXPECT_LT(keepalive_skip, encode);

  const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  const auto acquire = video_source.find("auto generation = capture_session.try_acquire_display();");
  const auto carry = video_source.find("awaiting_desktop = awaiting_desktop ||", acquire);
  const auto compare = video_source.find("detail::display_rebuild_needs_startup_hold(previous_encoder_display, display, frame_nr)", carry);
  const auto remember = video_source.find("previous_encoder_display = display;", compare);
  const auto call = video_source.find("encode_run(\n        frame_nr,\n        awaiting_desktop,", remember);
  EXPECT_NE(call, std::string::npos) << "capture_async checks the replacement's actual lease before each encode loop.";

  // A recovery request received during the hold remains latched until a successful submission.
  const auto idr = scope.find("session->request_idr_frame();");
  const auto normal = scope.find("session->request_normal_frame();");
  ASSERT_NE(idr, std::string::npos);
  ASSERT_NE(normal, std::string::npos);
  EXPECT_LT(idr, held);
  EXPECT_GT(normal, encode);
}

TEST(EncodeWakeLifecycleSourceTests, DesktopDuplicationReduplicatesOnlyAfterAnIdleSourceTimeout) {
  const auto display = read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram_capture.cpp");
  ASSERT_FALSE(display.empty());
  const auto snapshot = display.find("capture_e display_ddup_vram_t::snapshot(");
  const auto snapshot_end = display.find("capture_e display_ddup_vram_t::release_snapshot(", snapshot);
  ASSERT_NE(snapshot, std::string::npos);
  ASSERT_NE(snapshot_end, std::string::npos);
  const auto body = display.substr(snapshot, snapshot_end - snapshot);
  const std::string reduplicate_call = "dropped_desktop.reduplicate_on_timeout(export_owns_output)";
  const auto reduplicate = body.find(reduplicate_call);
  ASSERT_NE(reduplicate, std::string::npos);
  EXPECT_EQ(body.find("reduplicate_on_timeout(", reduplicate + reduplicate_call.size()), std::string::npos);
  const auto line_start = body.rfind('\n', reduplicate);
  const auto line = body.substr(line_start, body.find('\n', reduplicate) - line_start);
  EXPECT_NE(line.find("if (capture_status == capture_e::timeout && "), std::string::npos);
  EXPECT_NE(line.find("detail::capture_wait_policy_t::waited_for_source(timeout)"), std::string::npos);
  const auto not_ok = body.find("if (capture_status != capture_e::ok) {");
  ASSERT_NE(not_ok, std::string::npos);
  EXPECT_LT(reduplicate, not_ok) << "Only a timeout, through the once-per-drop policy, re-duplicates.";
}

TEST(AsyncTeardownLifecycleSourceTests, DrainsTrackedOwnersBeforeProcessGlobals) {
  const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  const auto main_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/main.cpp");
  const auto config_http = read_source_file(SUNSHINE_SOURCE_DIR "/src/confighttp_config.cpp");
  // The capture worker's wait for its previous display is in its own source.
  const auto capture_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video_capture_session.cpp");
  ASSERT_FALSE(video_source.empty());
  ASSERT_FALSE(capture_source.empty());
  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(main_source.empty());
  ASSERT_FALSE(config_http.empty());

  const auto reinit_wait = capture_source.find("while (!(returned_display = generation->retirement()->wait_for(0ms)))");
  const auto cancellation = capture_source.find(
    "detail::capture_display_release_wait_cancelled(",
    reinit_wait
  );
  const auto reinit_wait_for = capture_source.find("generation->retirement()->wait_for(20ms)", cancellation);
  ASSERT_NE(reinit_wait, std::string::npos);
  ASSERT_NE(cancellation, std::string::npos);
  ASSERT_NE(reinit_wait_for, std::string::npos);
  EXPECT_LT(cancellation, reinit_wait_for);

  // VideoCaptureLifecycleTest exercises the concrete capture owner's stop-before-join order.

  const auto encode_run = video_source.find("void encode_run(");
  const auto capture_async = video_source.find("void capture_async(", encode_run);
  ASSERT_NE(encode_run, std::string::npos);
  ASSERT_NE(capture_async, std::string::npos);
  const auto encode_scope = video_source.substr(encode_run, capture_async - encode_run);
  const auto retirement_guard = encode_scope.find("auto fail_guard = util::fail_guard(");
  const auto recovery_receipt = encode_scope.find("recovery.start(std::move(*session).retire());", retirement_guard);
  const auto retrieval_pipeline = encode_scope.find("std::optional<detail::encode_pipeline_t<encoded_frame_context_t>> pipeline;");
  ASSERT_NE(retirement_guard, std::string::npos);
  ASSERT_NE(recovery_receipt, std::string::npos);
  ASSERT_NE(retrieval_pipeline, std::string::npos);
  // Reverse local destruction drains/joins retrieval before the guard consumes the backend.
  EXPECT_LT(retirement_guard, retrieval_pipeline);
  EXPECT_EQ(encode_scope.find(".detach()"), std::string::npos);

  // The device destructor hands its estimators and build to the member destroyed last, which
  // gives them to one tracked worker that flushes the device after releasing them.
  const auto retirement_member = display.find("} pipeline_retirement;");
  const auto base_destructor = display.find("~d3d_base_encode_device()", retirement_member);
  const auto retire_active = display.find(
    "pipeline_retirement.estimators.push_back(std::move(depth_estimator));",
    base_destructor
  );
  const auto retire_build = display.find(
    "pipeline_retirement.build = std::move(depth_estimator_build);",
    retire_active
  );
  const auto retire_worker = display.find("void retire_depth_pipeline(");
  const auto retire_flush = display.find("context->Flush();", retire_worker);
  const auto retire_launch = display.find("::video::launch_async_teardown_worker(std::move(worker));", retire_flush);
  ASSERT_NE(retirement_member, std::string::npos);
  ASSERT_NE(base_destructor, std::string::npos);
  ASSERT_NE(retire_active, std::string::npos);
  ASSERT_NE(retire_build, std::string::npos);
  ASSERT_NE(retire_worker, std::string::npos);
  ASSERT_NE(retire_flush, std::string::npos);
  ASSERT_NE(retire_launch, std::string::npos);
  EXPECT_LT(retire_worker, retirement_member);
  EXPECT_LT(retire_active, retire_build);
  EXPECT_NE(read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/local_presenter.cpp").find("busy_retries="), std::string::npos);

  const auto normal_shutdown = main_source.find(
    "UI/API shutdown does not necessarily pass through the signal handler"
  );
  const auto async_drain_guard = main_source.find(
    "auto async_teardown_drain_guard = util::fail_guard("
  );
  const auto ar_guard = main_source.find("auto ar_glasses_deinit_guard = ar_glasses::init();");
  const auto initial_encoder_probe = main_source.find("if (video::probe_encoders()) {");
  const auto arm_watchdog = main_source.find("watchdog_pool.pushDelayed(task, 10s)", normal_shutdown);
  const auto stop_process = main_source.find("proc::proc.terminate(false, false);", arm_watchdog);
  const auto stop_local = main_source.find("ar_glasses_deinit_guard.reset();", stop_process);
  const auto stop_monitor = main_source.find("stop_session_monitor();", stop_local);
  const auto drain_workers = main_source.find("video::drain_async_teardown_workers();", stop_monitor);
  const auto disable_drain_guard = main_source.find(
    "async_teardown_drain_guard.disable();",
    drain_workers
  );
  const auto stop_pool = main_source.find("task_pool.stop();", drain_workers);
  ASSERT_NE(async_drain_guard, std::string::npos);
  ASSERT_NE(ar_guard, std::string::npos);
  ASSERT_NE(initial_encoder_probe, std::string::npos);
  ASSERT_NE(normal_shutdown, std::string::npos);
  ASSERT_NE(arm_watchdog, std::string::npos);
  ASSERT_NE(stop_process, std::string::npos);
  ASSERT_NE(stop_local, std::string::npos);
  ASSERT_NE(stop_monitor, std::string::npos);
  ASSERT_NE(drain_workers, std::string::npos);
  ASSERT_NE(disable_drain_guard, std::string::npos);
  ASSERT_NE(stop_pool, std::string::npos);
  EXPECT_LT(async_drain_guard, ar_guard)
    << "Early returns must destroy the local presenter before the fallback worker drain.";
  EXPECT_LT(async_drain_guard, initial_encoder_probe)
    << "A failed encoder probe can retain submitted GPU work on a teardown worker.";
  EXPECT_LT(arm_watchdog, stop_process);
  EXPECT_LT(stop_process, stop_local);
  EXPECT_LT(stop_local, stop_monitor);
  EXPECT_LT(stop_monitor, drain_workers);
  EXPECT_LT(drain_workers, disable_drain_guard);
  EXPECT_LT(drain_workers, stop_pool);

  const auto monitor_begin = main_source.find(
    "// We must create a hidden window to receive shutdown notifications"
  );
  const auto monitor_end = main_source.find("task_pool.start(1);", monitor_begin);
  ASSERT_NE(monitor_begin, std::string::npos);
  ASSERT_NE(monitor_end, std::string::npos);
  const auto monitor_scope = main_source.substr(monitor_begin, monitor_end - monitor_begin);
  EXPECT_NE(monitor_scope.find("session_monitor_thread.join();"), std::string::npos);
  EXPECT_EQ(monitor_scope.find("session_monitor_thread.detach();"), std::string::npos)
    << "The monitor owns references to main-thread state and may never outlive it.";

  const auto quit_begin = config_http.find("void quit(resp_https_t response");
  const auto quit_end = config_http.find("}  // namespace confighttp", quit_begin);
  ASSERT_NE(quit_begin, std::string::npos);
  ASSERT_NE(quit_end, std::string::npos);
  const auto quit_scope = config_http.substr(quit_begin, quit_end - quit_begin);
  const auto write_response = quit_scope.find("response->write();");
  const auto request_shutdown = quit_scope.find("lifetime::exit_sunshine(");
  ASSERT_NE(write_response, std::string::npos);
  ASSERT_NE(request_shutdown, std::string::npos);
  EXPECT_LT(write_response, request_shutdown);
  EXPECT_EQ(quit_scope.find("pushDelayed"), std::string::npos);
  EXPECT_EQ(quit_scope.find(".detach()"), std::string::npos);
}
