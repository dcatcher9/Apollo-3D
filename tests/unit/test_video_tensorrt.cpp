/**
 * @file tests/unit/test_video_tensorrt.cpp
 * @brief TensorRT context lifecycle, CUDA graph policy and depth input region rules that need no GPU.
 */
#include "test_video_support.h"

TEST(TensorRtContextLifecycleTest, WarmedContextQuarantineStartsOnlyAfterAsyncExecution) {
  using failure_e = models::detail::warmed_execution_context_failure_e;
  using health_t = models::detail::warmed_execution_context_health_t;

  std::size_t quarantined_contexts = 0u;
  for (std::size_t session = 0u; session < 4u; ++session) {
    health_t session_health;
    session_health.observe(failure_e::pre_enqueue_interop_or_binding);
    quarantined_contexts += session_health.poisoned() ? 1u : 0u;
  }
  EXPECT_EQ(quarantined_contexts, 0u);

  health_t execution_health;
  execution_health.observe(failure_e::asynchronous_execution_or_query);
  EXPECT_TRUE(execution_health.poisoned());

  health_t teardown_health;
  teardown_health.observe(failure_e::unsafe_teardown);
  EXPECT_TRUE(teardown_health.poisoned());
}

TEST(TensorRtContextLifecycleTest, JoinedCudaFailuresFailClosedAtTheCorrectLifetime) {
  using policy_t = models::detail::joined_cuda_failure_policy_t;
  const auto classify = models::detail::joined_cuda_failure_policy;

  EXPECT_EQ(classify(false, false, false), policy_t {})
    << "Optional diagnostics may fail before any asynchronous inference work was submitted";
  EXPECT_EQ(
    classify(true, false, false),
    (policy_t {.terminal = true})
  ) << "A first-frame required interop failure is terminal but has no async context to poison";
  EXPECT_EQ(
    classify(false, true, false),
    (policy_t {.terminal = true, .quarantine_depth = true})
  ) << "Any later CUDA event failure may report an earlier bootstrap/root fault";
  EXPECT_EQ(
    classify(true, true, true),
    (policy_t {
      .terminal = true,
      .quarantine_depth = true,
      .quarantine_text_mask = true,
    })
  ) << "Once text mask was armed, a late CUDA failure has ambiguous joined-root ownership";
}

TEST(TensorRtContextLifecycleTest, TeardownReleasesOnlyAReadyStreamBeforeTheDeadline) {
  using action_e = models::detail::teardown_quiescence_action_e;
  using readiness_e = models::detail::async_stream_readiness_e;
  const auto action = models::detail::teardown_quiescence_action;

  EXPECT_EQ(action(readiness_e::ready, true), action_e::release_operands);
  EXPECT_EQ(action(readiness_e::ready, false), action_e::release_operands)
    << "A final ready observation at the deadline is a positive quiescence proof";
  EXPECT_EQ(action(readiness_e::busy, true), action_e::retry_query);
  EXPECT_EQ(action(readiness_e::busy, false), action_e::retain_operands);
  EXPECT_EQ(action(readiness_e::failed, true), action_e::retain_operands);
  EXPECT_EQ(action(readiness_e::failed, false), action_e::retain_operands);
}

TEST(TensorRtContextLifecycleTest, TeardownForgetsOnlyAbsentOrDestroyedCudaHandles) {
  const auto may_forget = models::detail::teardown_cuda_handle_may_be_forgotten;

  EXPECT_TRUE(may_forget(false, false, false));
  EXPECT_TRUE(may_forget(false, true, false));
  EXPECT_FALSE(may_forget(true, false, false));
  EXPECT_FALSE(may_forget(true, true, false));
  EXPECT_TRUE(may_forget(true, true, true));
}

TEST(TensorRtContextLifecycleTest, CudaTeardownChainNeverRecoversAfterFirstFailure) {
  const auto may_continue = models::detail::cuda_teardown_chain_may_continue;

  EXPECT_TRUE(may_continue(true, true));
  EXPECT_FALSE(may_continue(true, false));
  EXPECT_FALSE(may_continue(false, true))
    << "A later successful release cannot authorize work after an earlier CUDA failure";
  EXPECT_FALSE(may_continue(false, false));
}

TEST(TensorRtContextLifecycleTest, PoisonedBridgeFailureInheritsHistoricalAndCurrentTextMask) {
  const auto quarantines_text_mask = models::detail::bridge_failure_quarantines_text_mask;

  EXPECT_FALSE(quarantines_text_mask(false, true));
  EXPECT_FALSE(quarantines_text_mask(true, false));

  constexpr bool current_suppressed = false;
  constexpr bool historical_text_mask_participated = true;
  EXPECT_TRUE(quarantines_text_mask(
    true, historical_text_mask_participated || current_suppressed
  )) << "Current suppression cannot erase an earlier text mask launch from the same stream";

  constexpr bool current_text_mask_may_be_partially_submitted = true;
  constexpr bool no_historical_text_mask = false;
  EXPECT_TRUE(quarantines_text_mask(
    true, no_historical_text_mask || current_text_mask_may_be_partially_submitted
  )) << "A failed current root launch is not proof that its text mask child never started";
}

TEST(TensorRtContextLifecycleTest, ConditionalLaunchFailurePublishesLifetimeBeforeCudaCall) {
  const auto source = read_video_depth_estimator_sources();
  ASSERT_FALSE(source.empty());

  const auto helper_begin = source.find("void fail_gpu_conditional_bridge_once(");
  const auto helper_end = source.find("bool ensure_depth_conditional_graph(", helper_begin);
  ASSERT_NE(helper_begin, std::string::npos);
  ASSERT_NE(helper_end, std::string::npos);
  const auto helper = source.substr(helper_begin, helper_end - helper_begin);
  EXPECT_NE(helper.find("bridge_failure_quarantines_text_mask("), std::string::npos);
  EXPECT_NE(
    helper.find("joined_stream_text_mask_ever_submitted_or_armed"),
    std::string::npos
  );
  EXPECT_NE(
    helper.find("asynchronous_execution_or_query"),
    std::string::npos
  );

  const auto launch_begin = source.find(
    "const bool launch_text_mask_may_participate ="
  );
  const auto launch_call = source.find("cuda.cuGraphLaunch(", launch_begin);
  const auto lifetime = source.find(
    "joined_stream_text_mask_ever_submitted_or_armed =",
    launch_begin
  );
  const auto failure = source.find(
    "fail_gpu_conditional_bridge_once(",
    launch_call
  );
  ASSERT_NE(launch_begin, std::string::npos);
  ASSERT_NE(lifetime, std::string::npos);
  ASSERT_NE(launch_call, std::string::npos);
  ASSERT_NE(failure, std::string::npos);
  EXPECT_LT(lifetime, launch_call);
  EXPECT_LT(launch_call, failure);
  const auto failure_call = source.substr(failure, 240u);
  EXPECT_NE(failure_call.find("true,\n                  true"), std::string::npos)
    << "Launch failure must poison execution and retain the possibly-live wrapper";
}

TEST(TensorRtContextLifecycleTest, ConditionalGraphAdoptionPrecedesPointerPublication) {
  const auto source = read_video_depth_estimator_sources();
  ASSERT_FALSE(source.empty());

  const auto helper_begin = source.find(
    "[[nodiscard]] bool adopt_depth_conditional_candidate("
  );
  const auto helper_end = source.find(
    "bool ensure_depth_conditional_graph(",
    helper_begin
  );
  ASSERT_NE(helper_begin, std::string::npos);
  ASSERT_NE(helper_end, std::string::npos);
  const auto helper = source.substr(helper_begin, helper_end - helper_begin);
  const auto adoption = helper.find(
    "if (!depth_conditional_graph.adopt_from_empty(std::move(candidate)))"
  );
  const auto decision_pointer = helper.find(
    "depth_conditional_decision_ptr = decision_record;"
  );
  const auto request_pointer = helper.find(
    "depth_conditional_request_ptr = request_record;"
  );
  const auto child_pointer = helper.find(
    "depth_conditional_child_graph = child_graph;"
  );
  const auto optional_pointer = helper.find(
    "depth_conditional_optional_child_graph = optional_child_graph;"
  );
  ASSERT_NE(adoption, std::string::npos);
  ASSERT_NE(decision_pointer, std::string::npos);
  ASSERT_NE(request_pointer, std::string::npos);
  ASSERT_NE(child_pointer, std::string::npos);
  ASSERT_NE(optional_pointer, std::string::npos);
  EXPECT_LT(adoption, decision_pointer);
  EXPECT_LT(adoption, request_pointer);
  EXPECT_LT(adoption, child_pointer);
  EXPECT_LT(adoption, optional_pointer);
  EXPECT_NE(helper.find("candidate.abandon_unsafe();"), std::string::npos)
    << "An impossible second-owner state must retain the candidate's CUDA dependencies";

  const auto ensure = source.substr(helper_end);
  const auto failed_build_adoption = ensure.find(
    "if (!adopt_depth_conditional_candidate("
  );
  const auto ready_build_adoption = ensure.find(
    "if (!adopt_depth_conditional_candidate(",
    failed_build_adoption + 1u
  );
  const auto active_log = ensure.find(
    "Host SBS GPU near-identical arbitration is active"
  );
  ASSERT_NE(failed_build_adoption, std::string::npos);
  ASSERT_NE(ready_build_adoption, std::string::npos);
  ASSERT_NE(active_log, std::string::npos);
  EXPECT_LT(ready_build_adoption, active_log);
}

TEST(TensorRtContextLifecycleTest, EstimatorDestructorUsesOnlyBoundedNonblockingQuiescence) {
  const auto source = read_video_depth_estimator_sources();
  ASSERT_FALSE(source.empty());
  const auto begin = source.find("~impl() {");
  const auto end = source.find("void mark_d3d_text_start(", begin);
  ASSERT_NE(begin, std::string::npos);
  ASSERT_NE(end, std::string::npos);
  const auto destructor = source.substr(begin, end - begin);

  EXPECT_EQ(destructor.find("cuStreamSynchronize"), std::string::npos);
  EXPECT_NE(destructor.find("cuda.cuStreamQuery(cu_stream)"), std::string::npos);
  EXPECT_NE(
    destructor.find("normalized_cuda_readiness(last_query)"),
    std::string::npos
  ) << "Only CUDA_ERROR_NOT_READY may become the retryable busy policy state.";
  EXPECT_NE(
    destructor.find("std::chrono::milliseconds {250}"),
    std::string::npos
  );
  EXPECT_NE(
    destructor.find("std::this_thread::sleep_for(std::chrono::milliseconds {1})"),
    std::string::npos
  ) << "The bounded teardown worker must not busy-spin while a weak GPU finishes.";
  EXPECT_NE(
    destructor.find("teardown_quiescence_action("),
    std::string::npos
  );
  EXPECT_NE(destructor.find("retain_all_cuda_backing();"), std::string::npos);
  EXPECT_NE(destructor.find("depth_conditional_graph.abandon_unsafe();"), std::string::npos);
  const auto chain_begin = destructor.find("bool cuda_teardown_may_continue = true;");
  const auto known_context_failure = destructor.find(
    "!gpu_conditional_bridge_context_failed",
    chain_begin
  );
  const auto event_destroy = destructor.find("perf_depth_conditional.destroy_events(cuda)");
  const auto inference_event_destroy = destructor.find(
    "destroy_inference_done_events(cuda)",
    event_destroy
  );
  const auto decision_interop_destroy = destructor.find(
    "unregister_near_identical_decision_interop(cuda)",
    inference_event_destroy
  );
  const auto depth_graph_destroy = destructor.find(
    "destroy_inference_graph(cuda, depth_inference_graph)",
    decision_interop_destroy
  );
  const auto text_mask_graph_destroy = destructor.find(
    "destroy_inference_graph(cuda, text_mask_inference_graph)",
    depth_graph_destroy
  );
  const auto stream_destroy = destructor.find("cuda.cuStreamDestroy(cu_stream)");
  const auto depth_input_unregister = destructor.find(
    "unregister_cuda_graphics_resource(cuda, cuda_in_res)",
    stream_destroy
  );
  const auto depth_output_unregister = destructor.find(
    "unregister_cuda_graphics_resource(cuda, cuda_out_res)",
    depth_input_unregister
  );
  const auto text_mask_input_unregister = destructor.find(
    "unregister_cuda_graphics_resource(cuda, cuda_text_mask_in_res)",
    depth_output_unregister
  );
  const auto text_mask_output_unregister = destructor.find(
    "unregister_cuda_graphics_resource(cuda, cuda_text_mask_out_res)",
    text_mask_input_unregister
  );
  const auto chain_failure = destructor.find(
    "if (!cuda_teardown_may_continue)",
    text_mask_output_unregister
  );
  ASSERT_NE(chain_begin, std::string::npos);
  ASSERT_NE(known_context_failure, std::string::npos);
  ASSERT_NE(event_destroy, std::string::npos);
  ASSERT_NE(inference_event_destroy, std::string::npos);
  ASSERT_NE(decision_interop_destroy, std::string::npos);
  ASSERT_NE(depth_graph_destroy, std::string::npos);
  ASSERT_NE(text_mask_graph_destroy, std::string::npos);
  ASSERT_NE(stream_destroy, std::string::npos);
  ASSERT_NE(depth_input_unregister, std::string::npos);
  ASSERT_NE(depth_output_unregister, std::string::npos);
  ASSERT_NE(text_mask_input_unregister, std::string::npos);
  ASSERT_NE(text_mask_output_unregister, std::string::npos);
  ASSERT_NE(chain_failure, std::string::npos);
  EXPECT_LT(chain_begin, known_context_failure);
  EXPECT_LT(known_context_failure, event_destroy);
  EXPECT_LT(event_destroy, inference_event_destroy);
  EXPECT_LT(inference_event_destroy, decision_interop_destroy);
  EXPECT_LT(decision_interop_destroy, depth_graph_destroy);
  EXPECT_LT(depth_graph_destroy, text_mask_graph_destroy);
  EXPECT_LT(text_mask_graph_destroy, stream_destroy);
  EXPECT_LT(stream_destroy, depth_input_unregister);
  EXPECT_LT(depth_input_unregister, depth_output_unregister);
  EXPECT_LT(depth_output_unregister, text_mask_input_unregister);
  EXPECT_LT(text_mask_input_unregister, text_mask_output_unregister);
  EXPECT_LT(text_mask_output_unregister, chain_failure);
  EXPECT_EQ(
    destructor.find("const bool output_unregistered", chain_begin),
    std::string::npos
  ) << "CUDA teardown must not collect independent results after a first failure";
  std::size_t guarded_followup_count = 0u;
  for (
    auto guard = destructor.find("if (cuda_teardown_may_continue)", chain_begin);
    guard != std::string::npos && guard < chain_failure;
    guard = destructor.find("if (cuda_teardown_may_continue)", guard + 1u)
  ) {
    ++guarded_followup_count;
  }
  EXPECT_GE(guarded_followup_count, 10u)
    << "Every later event/graph/interop teardown operation must be gated by the monotonic chain";
  EXPECT_NE(
    destructor.find("if (cuda_teardown_may_continue && cu_stream)", chain_begin),
    std::string::npos
  ) << "Stream destruction must also be gated by the monotonic chain";
  const auto retained_after_failure = destructor.find(
    "retain_all_cuda_backing();",
    chain_failure
  );
  const auto wrapper_abandoned_after_failure = destructor.find(
    "depth_conditional_graph.abandon_unsafe();",
    chain_failure
  );
  ASSERT_NE(retained_after_failure, std::string::npos);
  ASSERT_NE(wrapper_abandoned_after_failure, std::string::npos);
  EXPECT_LT(chain_failure, retained_after_failure);
  EXPECT_LT(chain_failure, wrapper_abandoned_after_failure);
  EXPECT_NE(
    destructor.find(
      "if (joined_stream_text_mask_ever_submitted_or_armed)",
      chain_failure
    ),
    std::string::npos
  ) << "A late teardown fault quarantines text mask only when text mask participated in this stream.";

  const auto reset_begin = source.find(
    "[[nodiscard]] bool reset_depth_conditional_graph()"
  );
  const auto reset_end = source.find(
    "[[nodiscard]] bool destroy_inference_graph(",
    reset_begin
  );
  ASSERT_NE(reset_begin, std::string::npos);
  ASSERT_NE(reset_end, std::string::npos);
  const auto reset = source.substr(reset_begin, reset_end - reset_begin);
  EXPECT_NE(reset.find("return reset_ok;"), std::string::npos)
    << "A failed wrapper context restore must stop before decision interop unregister";

  const auto decision_release_begin = source.find(
    "bool unregister_near_identical_decision_interop(cuda_driver_api &cuda)"
  );
  const auto decision_release_end = source.find(
    "bool ensure_near_identical_decision_interop(cuda_driver_api &cuda)",
    decision_release_begin
  );
  ASSERT_NE(decision_release_begin, std::string::npos);
  ASSERT_NE(decision_release_end, std::string::npos);
  const auto decision_release = source.substr(
    decision_release_begin,
    decision_release_end - decision_release_begin
  );
  std::size_t reset_call_count = 0u;
  for (
    auto reset_call = decision_release.find("reset_depth_conditional_graph()");
    reset_call != std::string::npos;
    reset_call = decision_release.find("reset_depth_conditional_graph()", reset_call + 1u)
  ) {
    ++reset_call_count;
  }
  EXPECT_EQ(reset_call_count, 1u)
    << "Failure reporting must not retry wrapper teardown after its first CUDA failure";
  std::size_t failure_report_count = 0u;
  for (auto report = decision_release.find("fail_gpu_conditional_bridge_once(");
       report != std::string::npos;) {
    ++failure_report_count;
    const auto call_end = decision_release.find(");", report);
    ASSERT_NE(call_end, std::string::npos);
    const auto call = decision_release.substr(report, call_end + 2u - report);
    const auto result_arg = call.find("CUDA_SUCCESS");
    ASSERT_NE(result_arg, std::string::npos);
    const auto poison_arg = call.find("true", result_arg);
    ASSERT_NE(poison_arg, std::string::npos);
    const auto retain_arg = call.find("true", poison_arg + 4u);
    ASSERT_NE(retain_arg, std::string::npos);
    EXPECT_EQ(call.find("true", retain_arg + 4u), std::string::npos);
    EXPECT_EQ(call.find("false", result_arg), std::string::npos);
    report = decision_release.find("fail_gpu_conditional_bridge_once(", call_end + 2u);
  }
  EXPECT_EQ(failure_report_count, 2u);

  const auto timing_source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/host_sbs/depth_gpu_timing.cpp"
  );
  ASSERT_FALSE(timing_source.empty());
  const auto perf_begin = timing_source.find(
    "bool cuda_event_ring_t::destroy_events(cuda_driver_api &cuda)"
  );
  const auto perf_end = timing_source.find(
    "}  // namespace models::host_sbs_depth_gpu_timing",
    perf_begin
  );
  ASSERT_NE(perf_begin, std::string::npos);
  ASSERT_NE(perf_end, std::string::npos);
  const auto perf_destroy = timing_source.substr(perf_begin, perf_end - perf_begin);
  const auto destroy_policy = perf_destroy.find(
    "teardown_cuda_handle_may_be_forgotten("
  );
  const auto forget_handle = perf_destroy.find("*event.first = nullptr;", destroy_policy);
  const auto retain_handle = perf_destroy.find("return false;", forget_handle);
  ASSERT_NE(destroy_policy, std::string::npos);
  ASSERT_NE(forget_handle, std::string::npos);
  ASSERT_NE(retain_handle, std::string::npos);
  EXPECT_LT(destroy_policy, forget_handle);
  EXPECT_LT(forget_handle, retain_handle);
  EXPECT_NE(perf_destroy.find("destroy failed: result="), std::string::npos);
}

TEST(TensorRtContextLifecycleTest, PrivateBootstrapSubmissionOwnsLateCudaFailureLineage) {
  const auto source = read_video_depth_estimator_sources();
  ASSERT_FALSE(source.empty());

  const auto depth_begin = source.find("bool prepare_depth_inference_graph(");
  const auto text_mask_begin = source.find("bool prepare_text_mask_inference_graph(", depth_begin);
  ASSERT_NE(depth_begin, std::string::npos);
  ASSERT_NE(text_mask_begin, std::string::npos);
  const auto depth = source.substr(depth_begin, text_mask_begin - depth_begin);
  const auto depth_enqueue = depth.find("if (!exec_context->enqueueV3(cu_stream))");
  const auto depth_lineage = depth.find(
    "joined_stream_work_ever_submitted = true;",
    depth_enqueue
  );
  const auto depth_warmed = depth.find(
    "depth_inference_graph.policy.signature_warmed = true;",
    depth_lineage
  );
  ASSERT_NE(depth_enqueue, std::string::npos);
  ASSERT_NE(depth_lineage, std::string::npos);
  ASSERT_NE(depth_warmed, std::string::npos);
  EXPECT_LT(depth_enqueue, depth_lineage);
  EXPECT_LT(depth_lineage, depth_warmed);

  const auto text_mask_end = source.find("bool prepare_", text_mask_begin + 5u);
  const auto text_mask = source.substr(text_mask_begin, text_mask_end - text_mask_begin);
  const auto text_mask_enqueue = text_mask.find("if (!text_mask_exec_context->enqueueV3(cu_stream))");
  const auto text_mask_work_lineage = text_mask.find(
    "joined_stream_work_ever_submitted = true;",
    text_mask_enqueue
  );
  const auto text_mask_lineage = text_mask.find(
    "joined_stream_text_mask_ever_submitted_or_armed = true;",
    text_mask_work_lineage
  );
  const auto text_mask_warmed = text_mask.find(
    "text_mask_inference_graph.policy.signature_warmed = true;",
    text_mask_lineage
  );
  ASSERT_NE(text_mask_enqueue, std::string::npos);
  ASSERT_NE(text_mask_work_lineage, std::string::npos);
  ASSERT_NE(text_mask_lineage, std::string::npos);
  ASSERT_NE(text_mask_warmed, std::string::npos);
  EXPECT_LT(text_mask_enqueue, text_mask_work_lineage);
  EXPECT_LT(text_mask_work_lineage, text_mask_lineage);
  EXPECT_LT(text_mask_lineage, text_mask_warmed);
}

TEST(TensorRtContextLifecycleTest, ReleasesWarmupOperandsOnlyAfterProvenQuiescence) {
  using readiness_e = models::detail::async_stream_readiness_e;
  const auto releasable = models::detail::asynchronous_operands_may_be_released;

  EXPECT_TRUE(releasable(false, false, readiness_e::failed));
  EXPECT_TRUE(releasable(true, true, readiness_e::ready));
  EXPECT_FALSE(releasable(true, false, readiness_e::ready));
  EXPECT_FALSE(releasable(true, true, readiness_e::busy));
  EXPECT_FALSE(releasable(true, true, readiness_e::failed));
}

TEST(TensorRtContextLifecycleTest, AccountingBoundsQuarantinedAndReusableContextsTogether) {
  models::detail::execution_context_accounting_t accounting;
  EXPECT_TRUE(accounting.reserve(2u));
  accounting.mark_warmed();
  EXPECT_TRUE(accounting.reserve(2u));
  EXPECT_FALSE(accounting.reserve(2u));
  EXPECT_EQ(accounting.allocated(), 2u);
  EXPECT_EQ(accounting.warmed(), 1u);

  accounting.quarantine(true);
  EXPECT_EQ(accounting.usable(), 1u);
  EXPECT_EQ(accounting.warmed(), 0u);
  EXPECT_EQ(accounting.quarantined(), 1u);
  EXPECT_FALSE(accounting.reserve(2u));

  accounting.release_reservation();
  EXPECT_TRUE(accounting.reserve(2u));
  accounting.mark_warmed();
  accounting.detach_pooled(1u);
  EXPECT_EQ(accounting.usable(), 0u);
  EXPECT_EQ(accounting.warmed(), 0u);
  EXPECT_EQ(accounting.quarantined(), 2u);
}

TEST(TensorRtContextLifecycleTest, FusedProfileOwnershipIsOnePhysicalContextLifetime) {
  EXPECT_EQ(models::detail::tensorrt_context_limit(true), 1u);
  EXPECT_EQ(models::detail::tensorrt_context_limit(false), 4u);

  models::detail::execution_context_accounting_t fused;
  ASSERT_TRUE(fused.reserve(models::detail::tensorrt_context_limit(true)));
  fused.mark_warmed();
  EXPECT_FALSE(fused.reserve(models::detail::tensorrt_context_limit(true)))
    << "a second context could concurrently own the same shape profile";
  fused.quarantine(true);
  EXPECT_EQ(fused.usable(), 0u);
  EXPECT_EQ(fused.quarantined(), 1u);
  EXPECT_FALSE(fused.reserve(models::detail::tensorrt_context_limit(true)))
    << "a leaked/quarantined profile owner requires process restart";

  models::detail::execution_context_accounting_t legacy;
  for (std::size_t index = 0u;
       index < models::detail::tensorrt_context_limit(false);
       ++index) {
    EXPECT_TRUE(legacy.reserve(models::detail::tensorrt_context_limit(false)));
  }
  EXPECT_FALSE(legacy.reserve(models::detail::tensorrt_context_limit(false)));
}

TEST(TensorRtCudaGraphPolicyTest, SignatureChangesInvalidateThePrivateCaptureWarmup) {
  using policy_t = models::detail::cuda_graph_replay_policy_t;
  using signature_t = models::detail::cuda_graph_signature_t;

  policy_t policy;
  const signature_t depth {1u, 2u, 770, 434};
  const signature_t resized {3u, 4u, 518, 294};
  const signature_t fused {1u, 2u, 1540, 868, 0u};
  const signature_t changed_input {5u, 2u, 1540, 868, 0u};
  const signature_t changed_output {1u, 6u, 1540, 868, 0u};
  const signature_t changed_profile {1u, 2u, 1540, 868, 1u};

  EXPECT_TRUE(models::detail::select_cuda_graph_signature(policy, depth));
  EXPECT_EQ(policy.signature, depth);
  EXPECT_FALSE(policy.signature_warmed);
  EXPECT_FALSE(models::detail::cuda_graph_signature_matches(policy, depth));
  policy.signature_warmed = true;
  EXPECT_FALSE(models::detail::select_cuda_graph_signature(policy, depth));
  EXPECT_TRUE(policy.signature_warmed);
  EXPECT_TRUE(models::detail::cuda_graph_signature_matches(policy, depth));
  EXPECT_FALSE(models::detail::cuda_graph_signature_matches(policy, resized));

  EXPECT_TRUE(models::detail::select_cuda_graph_signature(policy, resized));
  EXPECT_EQ(policy.signature, resized);
  EXPECT_FALSE(policy.signature_warmed);
  EXPECT_FALSE(models::detail::cuda_graph_signature_matches(policy, resized));
  EXPECT_FALSE(models::detail::select_cuda_graph_signature(policy, resized));

  EXPECT_TRUE(models::detail::select_cuda_graph_signature(policy, fused));
  policy.signature_warmed = true;
  EXPECT_TRUE(models::detail::cuda_graph_signature_matches(policy, fused));
  EXPECT_FALSE(models::detail::cuda_graph_signature_matches(policy, changed_input));
  EXPECT_FALSE(models::detail::cuda_graph_signature_matches(policy, changed_output));
  EXPECT_FALSE(models::detail::cuda_graph_signature_matches(policy, changed_profile));
}

TEST(DepthInputRegionTest, RequiresCanonicalFullSourceOrAuthenticatedRoiAuthority) {
  const models::depth_input_region_t full_source {
    .source_width = 1920u,
    .source_height = 1080u,
    .left = 0u,
    .top = 0u,
    .right = 1920u,
    .bottom = 1080u,
    .tensor_content = {0u, 0u, 770u, 434u},
  };
  EXPECT_TRUE(full_source.valid());
  EXPECT_FALSE(full_source.is_video_region());
  EXPECT_EQ(
    models::near_identical_input_domain_tag(
      full_source, models::input_color_space::srgb, 770u, 434u
    ),
    0xE415D56DF26017E3ull
  ) << "Removing the stored ROI bit must not change the established full-source tag ABI.";

  auto partial_without_video_identity = full_source;
  partial_without_video_identity.left = 100u;
  EXPECT_FALSE(partial_without_video_identity.valid());

  auto full_with_generation = full_source;
  full_with_generation.analysis_generation = 1u;
  EXPECT_FALSE(full_with_generation.valid());

  const models::depth_input_region_t video_region {
    .source_width = 3840u,
    .source_height = 2160u,
    .left = 820u,
    .top = 510u,
    .right = 2471u,
    .bottom = 1439u,
    .tensor_content = {0u, 0u, 770u, 433u},
    .analysis_generation = 7u,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  EXPECT_TRUE(video_region.valid());
  EXPECT_TRUE(video_region.is_video_region());
  EXPECT_EQ(
    models::near_identical_input_domain_tag(
      video_region, models::input_color_space::srgb, 770u, 434u
    ),
    0xE5292A104A0DCC07ull
  ) << "The authority-derived ROI bit must preserve the established tag ABI.";

  auto video_without_identity = video_region;
  video_without_identity.analysis_generation = 0u;
  EXPECT_FALSE(video_without_identity.valid());

  auto roi_without_authority = video_region;
  roi_without_authority.authority = models::depth_analysis_authority_e::full_source;
  EXPECT_FALSE(roi_without_authority.valid());

  auto roi_with_unknown_authority = video_region;
  roi_with_unknown_authority.authority =
    static_cast<models::depth_analysis_authority_e>(0xFFu);
  EXPECT_FALSE(roi_with_unknown_authority.valid());
  EXPECT_FALSE(roi_with_unknown_authority.is_video_region());

  auto foreground_region = video_region;
  foreground_region.authority = models::depth_analysis_authority_e::foreground_client;
  EXPECT_TRUE(foreground_region.valid());

  auto full_with_roi_authority = full_source;
  full_with_roi_authority.authority = models::depth_analysis_authority_e::foreground_client;
  EXPECT_FALSE(full_with_roi_authority.valid());

  auto out_of_bounds = video_region;
  out_of_bounds.right = out_of_bounds.source_width + 1u;
  EXPECT_FALSE(out_of_bounds.valid());
}

TEST(DepthInputRegionTest, PictureInsetTracksVisibleEdgesButIgnoresWindowTranslation) {
  const auto uv = [](float left, float top, float right, float bottom) {
    return platf::video_dom::normalized_rect_t {left / 3840.f, top / 2160.f, right / 3840.f, bottom / 2160.f};
  };
  const std::array<float, 4> zero {};
  const models::depth_input_region_t full {
    .source_width = 3840u, .source_height = 2160u, .right = 3840u, .bottom = 2160u,
    .tensor_content = {0u, 0u, 770u, 434u},
  };
  EXPECT_EQ(full.picture_inset({}), zero);
  EXPECT_EQ(full.picture_inset(uv(0, 0, 3840, 2160)), zero);
  EXPECT_EQ(full.picture_inset(uv(0, 257, 3840, 1905)), (std::array {0.f, 257 / 2160.f, 0.f, 255 / 2160.f}));

  models::depth_input_region_t window {
    .source_width = 3840u, .source_height = 2160u,
    .left = 277u, .top = 416u, .right = 2811u, .bottom = 1841u,
    .tensor_content = {0u, 0u, 770u, 433u}, .analysis_generation = 7u,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  EXPECT_EQ(window.picture_inset(uv(277, 416, 2811, 1841)), zero);
  EXPECT_EQ(window.picture_inset(uv(276, 585, 2811, 1672)), zero);  // Outside the analysis.
  EXPECT_EQ(window.picture_inset(uv(500, 585, 500, 1672)), zero);
  const auto inset = window.picture_inset(uv(278, 585, 2809, 1673));
  EXPECT_EQ(inset, (std::array {1 / 2534.f, 169 / 1425.f, 2 / 2534.f, 168 / 1425.f}));
  window.left += 411u;
  window.right += 411u;
  window.top -= 193u;
  window.bottom -= 193u;
  EXPECT_EQ(window.picture_inset(uv(689, 392, 3220, 1480)), inset);
  EXPECT_NE(window.picture_inset(uv(689, 393, 3220, 1480)), inset);
}

TEST(DepthInputRegionTest, AnalysisDomainIgnoresOnlyPurePositionMoves) {
  const models::depth_input_region_t original {
    .source_width = 3840u,
    .source_height = 2160u,
    .left = 820u,
    .top = 510u,
    .right = 2471u,
    .bottom = 1439u,
    .tensor_content = {0u, 0u, 770u, 433u},
    .analysis_generation = 7u,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  auto moved = original;
  moved.left += 100u;
  moved.right += 100u;
  EXPECT_TRUE(original.same_analysis_domain(moved));
  EXPECT_NE(original, moved);

  auto resized = original;
  resized.right += 1u;
  EXPECT_FALSE(original.same_analysis_domain(resized));

  auto new_content_mapping = original;
  --new_content_mapping.tensor_content.bottom;
  EXPECT_FALSE(original.same_analysis_domain(new_content_mapping));

  auto new_video = original;
  new_video.analysis_generation += 1u;
  EXPECT_FALSE(original.same_analysis_domain(new_video));

  auto new_authority = original;
  new_authority.authority = models::depth_analysis_authority_e::foreground_client;
  EXPECT_FALSE(original.same_analysis_domain(new_authority));

  auto new_source = original;
  new_source.source_width += 1u;
  EXPECT_FALSE(original.same_analysis_domain(new_source));

  auto full_source = original;
  full_source.left = 0u;
  full_source.top = 0u;
  full_source.right = full_source.source_width;
  full_source.bottom = full_source.source_height;
  full_source.analysis_generation = 0u;
  full_source.authority = models::depth_analysis_authority_e::full_source;
  EXPECT_FALSE(original.same_analysis_domain(full_source));
}

TEST(DepthInputRegionTest, GenerationIdentityIncludesAuthorityKind) {
  models::depth_analysis_generation_tracker_t generation_tracker;
  const models::depth_analysis_domain_key_t chromium {
    .source_width = 1920u,
    .source_height = 1080u,
    .semantic_width = 1280u,
    .semantic_height = 720u,
    .crop_width = 1280u,
    .crop_height = 720u,
    .hwnd = 0x1234u,
    .process_id = 52u,
    .document_id = 7,
    .video_id = 11,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  const auto chromium_generation = generation_tracker.select(chromium);
  ASSERT_NE(chromium_generation, 0u);
  EXPECT_EQ(generation_tracker.select(chromium), chromium_generation);

  auto foreground = chromium;
  foreground.authority = models::depth_analysis_authority_e::foreground_client;
  const auto foreground_generation = generation_tracker.select(foreground);
  EXPECT_NE(foreground_generation, chromium_generation);
  EXPECT_EQ(generation_tracker.select(foreground), foreground_generation);
}

TEST(DepthInputRegionTest, DomainTransitionDecisionResetsExactlyOncePerStableChange) {
  models::depth_analysis_generation_tracker_t generation_tracker;
  models::depth_input_domain_tracker_t domain_tracker;
  const models::depth_input_region_t full_source {
    .source_width = 3840u,
    .source_height = 2160u,
    .left = 0u,
    .top = 0u,
    .right = 3840u,
    .bottom = 2160u,
    .tensor_content = {0u, 0u, 770u, 434u},
  };
  EXPECT_FALSE(domain_tracker.matches_analysis_domain(
    full_source,
    models::input_color_space::srgb
  ));
  EXPECT_TRUE(domain_tracker.update(full_source, models::input_color_space::srgb));
  EXPECT_TRUE(domain_tracker.matches_analysis_domain(
    full_source,
    models::input_color_space::srgb
  ));
  EXPECT_FALSE(domain_tracker.matches_analysis_domain(
    full_source,
    models::input_color_space::linear_sdr
  ));
  EXPECT_FALSE(domain_tracker.update(full_source, models::input_color_space::srgb));

  models::depth_analysis_domain_key_t key {
    .source_width = 3840u,
    .source_height = 2160u,
    .semantic_width = 2682u,
    .semantic_height = 1508u,
    .crop_width = 2674u,
    .crop_height = 1504u,
    .hwnd = 0x1234u,
    .process_id = 52u,
    .document_id = 7,
    .video_id = 11,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  const auto first_generation = generation_tracker.select(key);
  ASSERT_NE(first_generation, 0u);
  models::depth_input_region_t roi {
    .source_width = 3840u,
    .source_height = 2160u,
    .left = 580u,
    .top = 326u,
    .right = 3254u,
    .bottom = 1830u,
    .tensor_content = {0u, 0u, 770u, 433u},
    .analysis_generation = first_generation,
    .authority = models::depth_analysis_authority_e::chromium_video,
  };
  ASSERT_TRUE(roi.valid());
  EXPECT_TRUE(domain_tracker.update(roi, models::input_color_space::srgb));
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::srgb));

  // Observer generation is matched-frame provenance outside the stable key. An otherwise
  // identical heartbeat therefore preserves both generation and estimator analysis state.
  std::uint64_t observer_generation = 100u;
  ++observer_generation;
  EXPECT_EQ(generation_tracker.select(key), first_generation);
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::srgb));
  EXPECT_EQ(observer_generation, 101u);

  auto moved = roi;
  moved.left += 40u;
  moved.right += 40u;
  ASSERT_TRUE(moved.valid());
  EXPECT_TRUE(domain_tracker.matches_analysis_domain(
    moved,
    models::input_color_space::srgb
  ));
  EXPECT_FALSE(domain_tracker.update(moved, models::input_color_space::srgb));

  auto semantic_resize = key;
  ++semantic_resize.semantic_width;
  roi.analysis_generation = generation_tracker.select(semantic_resize);
  EXPECT_NE(roi.analysis_generation, first_generation);
  EXPECT_FALSE(domain_tracker.matches_analysis_domain(
    roi,
    models::input_color_space::srgb
  ));
  EXPECT_TRUE(domain_tracker.update(roi, models::input_color_space::srgb));
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::srgb));

  auto new_identity = semantic_resize;
  ++new_identity.video_id;
  roi.analysis_generation = generation_tracker.select(new_identity);
  EXPECT_TRUE(domain_tracker.update(roi, models::input_color_space::srgb));
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::srgb));

  auto foreground_key = new_identity;
  foreground_key.document_id = 0;
  foreground_key.video_id = 0;
  foreground_key.authority = models::depth_analysis_authority_e::foreground_client;
  const auto foreground_generation = generation_tracker.select(foreground_key);
  EXPECT_NE(foreground_generation, roi.analysis_generation);
  roi.analysis_generation = foreground_generation;
  roi.authority = models::depth_analysis_authority_e::foreground_client;
  EXPECT_TRUE(domain_tracker.update(roi, models::input_color_space::srgb));
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::srgb));

  EXPECT_TRUE(domain_tracker.update(roi, models::input_color_space::linear_sdr));
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::linear_sdr));

  generation_tracker.select_full_source();
  EXPECT_TRUE(domain_tracker.update(full_source, models::input_color_space::linear_sdr));
  EXPECT_FALSE(domain_tracker.update(full_source, models::input_color_space::linear_sdr));
  new_identity.authority = models::depth_analysis_authority_e::chromium_video;
  roi.analysis_generation = generation_tracker.select(new_identity);
  roi.authority = models::depth_analysis_authority_e::chromium_video;
  EXPECT_TRUE(domain_tracker.update(roi, models::input_color_space::linear_sdr));
  EXPECT_FALSE(domain_tracker.update(roi, models::input_color_space::linear_sdr));
}
