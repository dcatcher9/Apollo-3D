/**
 * @file tests/unit/test_host_sbs_near_identical_policy.cpp
 * @brief The near-identical detector contracts read from the sources as text.
 */
#include <gtest/gtest.h>

#include "test_estimator_sources.h"

#include <src/host_sbs/shader_cache.h>

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <string>
#include <string_view>

TEST(HostSbsNearIdenticalPolicyTest, EveryRootUsesTheFusedPreprocess) {
  namespace shader_cache = models::host_sbs_shader_cache;
  const auto estimator = read_video_depth_estimator_sources();

  // Startup compiles exactly the programs the estimator is built from.
  const auto &startup_producer = shader_cache::production_prewarm_sets.front();
  EXPECT_EQ(startup_producer.specs.data(), shader_cache::parallax_v2_producer_specs.data());
  EXPECT_EQ(startup_producer.specs.size(), shader_cache::parallax_v2_producer_specs.size());
  EXPECT_EQ(startup_producer.closure, shader_cache::parallax_v2_producer_source_closure_sha256);

  // Only the tiled program is optional: a device without it uses the other one.
  const auto mandatory = estimator.find("create_producer_shader(0u, near_identical_fused_preprocess_cs) &&");
  const auto failure = estimator.find("if (!producer_shaders_ok) {", mandatory);
  const auto optional_tiled = estimator.find("if (!create_producer_shader(1u, near_identical_tiled_preprocess_cs)) {");
  ASSERT_NE(mandatory, std::string::npos);
  ASSERT_NE(failure, std::string::npos);
  ASSERT_NE(optional_tiled, std::string::npos);
  EXPECT_LT(failure, optional_tiled);

  const auto route_begin = estimator.find("const bool gpu_undecided_host_candidate =");
  const auto route_end = estimator.find("auto accepted_submission_class =", route_begin);
  ASSERT_NE(route_begin, std::string::npos);
  ASSERT_NE(route_end, std::string::npos);
  EXPECT_EQ(estimator.substr(route_begin, route_end - route_begin).find("near_identical_fused_preprocess_cs"), std::string::npos)
    << "a missing producer program must not silently change a root to force-infer";
}

TEST(HostSbsNearIdenticalPolicyTest, RetainedCudaBackingDetachesTheDecisionViewBeforeItsBuffer) {
  const auto estimator = read_video_depth_estimator_sources();
  const auto retain = estimator.find("const auto retain_all_cuda_backing =");
  const auto retain_end = estimator.find("};", retain);
  ASSERT_NE(retain, std::string::npos);
  ASSERT_NE(retain_end, std::string::npos);
  const auto retention = estimator.substr(retain, retain_end - retain);
  const auto uav_detach = retention.find("near_identical_transaction.uav.Detach()");
  const auto buffer_detach = retention.find("near_identical_transaction.buffer.Detach()");
  ASSERT_NE(uav_detach, std::string::npos);
  ASSERT_NE(buffer_detach, std::string::npos);
  EXPECT_LT(uav_detach, buffer_detach);
}

TEST(HostSbsNearIdenticalPolicyTest, CompositeRuntimeUsesSingleHighTensorBoundary) {
  const auto estimator = read_video_depth_estimator_sources();
  std::ifstream pool_stream(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/tensorrt_engine_pool.cpp",
    std::ios::binary
  );
  std::string pool {
    std::istreambuf_iterator<char> {pool_stream},
    std::istreambuf_iterator<char> {}
  };
  ASSERT_FALSE(pool.empty());
  pool.erase(std::remove(pool.begin(), pool.end(), '\r'), pool.end());

  const auto resolver_begin = pool.find("bool resolve_depth_runtime(");
  const auto resolver_end = pool.find("bool publish_serialized_engine(", resolver_begin);
  ASSERT_NE(resolver_begin, std::string::npos);
  ASSERT_NE(resolver_end, std::string::npos);
  const auto resolver = pool.substr(resolver_begin, resolver_end - resolver_begin);
  EXPECT_NE(resolver.find("raw_model.name != embedded_dav2.depth_model"), std::string::npos);
  EXPECT_NE(resolver.find("raw_model.url != embedded_dav2.depth_model_url"), std::string::npos);
  EXPECT_NE(resolver.find("prod_zipdepth_convex2x::logical_model"), std::string::npos);
  EXPECT_NE(resolver.find("prod_zipdepth_convex2x::fused_onnx_sha256"), std::string::npos);
  EXPECT_NE(
    resolver.find("composite_depth_asset_is_authenticated("),
    std::string::npos
  );

  const std::string_view preprocess_binding =
    "context->CSSetShader(preprocess_shader, nullptr, 0u)";
  const auto preprocess_first = estimator.find(preprocess_binding);
  ASSERT_NE(preprocess_first, std::string::npos);
  EXPECT_EQ(
    estimator.find(preprocess_binding, preprocess_first + preprocess_binding.size()),
    std::string::npos
  ) << "one high input must have exactly one RGB-to-NCHW producer dispatch";
  const auto preprocess_end = estimator.find("ID3D11UnorderedAccessView *null_uavs[3]", preprocess_first);
  ASSERT_NE(preprocess_end, std::string::npos);
  const auto preprocess_dispatch = estimator.substr(preprocess_first, preprocess_end - preprocess_first);
  const auto dispatch_first = preprocess_dispatch.find("context->Dispatch(");
  ASSERT_NE(dispatch_first, std::string::npos);
  EXPECT_EQ(preprocess_dispatch.find("context->Dispatch(", dispatch_first + 1u), std::string::npos);

  const auto interop_begin = estimator.find("std::array<CUgraphicsResource, 7> interop_resources");
  const auto interop_end = estimator.find("if (!bindings_ok && !dropped_for_signature_change)", interop_begin);
  ASSERT_NE(interop_begin, std::string::npos);
  ASSERT_NE(interop_end, std::string::npos);
  const auto interop = estimator.substr(interop_begin, interop_end - interop_begin);
  for (const std::string_view token : {
         "cuda_in_res",
         "cuda_out_res",
         "cuda_near_identical_decision_res",
       }) {
    EXPECT_NE(interop.find(token), std::string::npos) << token;
  }
  EXPECT_NE(interop.find("interop_resource_count, interop_resources.data(), cu_stream"), std::string::npos);
  EXPECT_NE(interop.find("if (focus_mapped) {"), std::string::npos);
  EXPECT_NE(interop.find("interop_resources[interop_resource_count++] = focus_rvm.in_res;"), std::string::npos);
  EXPECT_NE(interop.find("interop_resources[interop_resource_count++] = focus_rvm.out_res;"), std::string::npos);
  // The RVM stream may overlap DAV2, but the parent owns the mapped resources.
  const auto ready = estimator.find("focus_rvm.mark_inputs_ready(cuda, cu_stream)", interop_end);
  const auto start = estimator.find("focus_rvm.begin_inference(cu_stream, focus_stream)", ready);
  const auto launch = estimator.find("focus_rvm.enqueue(cuda, focus_stream)", start);
  const auto joined = estimator.find("focus_rvm.join_inference(cuda, cu_stream)", launch);
  const auto unmap = estimator.find("cuda.cuGraphicsUnmapResources(", interop_end);
  ASSERT_NE(unmap, std::string::npos);
  EXPECT_LT(joined, unmap);

  const auto profile = interop.find("setOptimizationProfileAsync(");
  const auto high_shape = interop.find("prod_zipdepth_convex2x::input.data()", profile);
  const auto refined_bound = interop.find("getMaxOutputSize(\n            prod_zipdepth_convex2x::refined_output.data()", high_shape);
  const auto first_address = interop.find("setTensorAddress(", refined_bound);
  ASSERT_NE(profile, std::string::npos);
  ASSERT_NE(high_shape, std::string::npos);
  ASSERT_NE(refined_bound, std::string::npos);
  ASSERT_NE(first_address, std::string::npos);
  EXPECT_LT(profile, high_shape);
  EXPECT_LT(high_shape, refined_bound);
  EXPECT_LT(refined_bound, first_address);

  EXPECT_NE(
    estimator.find("r.guidance_model_input_snapshot = r.model_input_snapshot"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("r.refined_model_depth_snapshot = r.raw_model_depth_snapshot"),
    std::string::npos
  );
}

TEST(HostSbsNearIdenticalPolicyTest, FailurePathsLogExactReasonsWithoutPerFrameSpam) {
  const auto read = [](const std::string &path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string {
      std::istreambuf_iterator<char> {stream},
      std::istreambuf_iterator<char> {}
    };
  };
  const auto estimator = read_video_depth_estimator_sources();
  const auto display = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/platform/windows/display_vram.cpp"
  );
  ASSERT_FALSE(estimator.empty());
  ASSERT_FALSE(display.empty());

  EXPECT_NE(
    estimator.find("Fused single-high input-region realization failed: source="),
    std::string::npos
  );
  EXPECT_NE(estimator.find("fused_input_region_error_logged"), std::string::npos);
  EXPECT_NE(
    estimator.find("Depth readiness preflight lacks its CUDA query capability"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("Atomic depth TensorRT interop registration failed: "),
    std::string::npos
  );
  const auto missing_profile = estimator.find("Fused DAV2 + ZipDepth has no authenticated point profile for ");
  ASSERT_NE(missing_profile, std::string::npos);
  EXPECT_LT(estimator.find("mark_terminal_failure();", missing_profile),
            estimator.find("target_w = requested_shape.width;", missing_profile));
  EXPECT_NE(
    display.find("Host SBS lost authenticated live-warp authority after parallax-v2 was active"),
    std::string::npos
  );
  EXPECT_NE(display.find("v2_live_warp_loss_logged"), std::string::npos);
}

TEST(HostSbsNearIdenticalPolicyTest, ProducerProgramsAreTakenInTheContractsOrder) {
  namespace shader_cache = models::host_sbs_shader_cache;
  // The compiler checks the programs of the depth field against the contract. The others are
  // named by their index in it.
  constexpr const auto &specs = shader_cache::parallax_v2_producer_specs;
  constexpr auto field_specs_end = specs.size() - 4u;
  const auto estimator = read_video_depth_estimator_sources();
  const auto expect_program = [&](const std::size_t index, const auto &spec, const std::string &call) {
    ASSERT_LT(index, specs.size());
    EXPECT_EQ(specs[index].filename, spec.filename);
    EXPECT_EQ(specs[index].entrypoint, spec.entrypoint);
    EXPECT_NE(estimator.find("create_producer_shader(" + call + ")"), std::string::npos) << call;
  };
  expect_program(0u, shader_cache::host_sbs_near_identical_fused_preprocess, "0u, near_identical_fused_preprocess_cs");
  expect_program(1u, shader_cache::host_sbs_near_identical_tiled_preprocess, "1u, near_identical_tiled_preprocess_cs");
  expect_program(field_specs_end, shader_cache::depth_field_history, "field_specs_end, depth_field_history_cs");
  expect_program(field_specs_end + 1u, shader_cache::host_sbs_text_mask_preprocess, "field_specs_end + 1u, text_mask_preprocess_cs");
  expect_program(field_specs_end + 2u, shader_cache::host_sbs_text_identity, "field_specs_end + 2u, text_identity_cs");
  expect_program(field_specs_end + 3u, shader_cache::host_sbs_text_mask_resolve, "field_specs_end + 3u, text_mask_cs");
}

TEST(HostSbsNearIdenticalPolicyTest, SourceWiresGpuConditionalBranchWithoutReadback) {
  const auto estimator = read_video_depth_estimator_sources();
  EXPECT_NE(estimator.find("ensure_depth_conditional_graph("), std::string::npos);
  EXPECT_NE(
    estimator.find("cuda.cuGraphLaunch(\n                depth_conditional_graph.get()"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find(
      "std::array<CUgraphicsResource, 7> interop_resources {\n"
      "        cuda_in_res,\n"
      "        cuda_out_res,\n"
      "        cuda_near_identical_decision_res,\n"
      "        cuda_text_mask_in_res,\n"
      "        cuda_text_mask_out_res,"
    ),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("constexpr unsigned int depth_resource_count = 3u;"),
    std::string::npos
  );
  EXPECT_NE(estimator.find("constexpr unsigned int text_mask_resource_count = 2u;"), std::string::npos);
  EXPECT_NE(estimator.find("depth_resource_count + (text_mask_map_requested ? text_mask_resource_count : 0u)"), std::string::npos);
  EXPECT_NE(estimator.find("cuGraphicsMapResources(\n        interop_resource_count, interop_resources.data(), cu_stream"), std::string::npos);
  // A forced root that does not run the mask network captures the network's graph while it is
  // missing, once for the stream, so the first root that arms the network only runs it. Such a
  // root maps the network's buffers; its work flags still come from the eligibility alone.
  EXPECT_NE(
    estimator.find(
      "const bool text_mask_graph_capture_only =\n"
      "        !text_mask_frame_eligible && !given_text && !snapshot_raw_model_depth &&\n"
      "        accepted_submission_class == submission_class_e::force_infer &&\n"
      "        text_mask_interop_available && !text_mask_graph_early_capture_attempted &&\n"
      "        !text_mask_inference_graph.graph && !text_mask_inference_graph.policy.capture_failed;"
    ),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("const bool text_mask_map_requested = text_mask_frame_eligible || text_mask_graph_capture_only;"),
    std::string::npos
  );
  EXPECT_NE(estimator.find("const bool text_mask_mapped = text_mask_map_requested;"), std::string::npos);
  EXPECT_NE(
    estimator.find(
      "const auto subtitle_work = subtitle_transaction_work(\n"
      "        accepted_optional_work,\n"
      "        text_mask_frame_eligible\n"
      "      );"
    ),
    std::string::npos
  );
  // Dropping the transaction must also suppress profile and address writes to the
  // context of the still-live mask graph, not just skip graph selection.
  EXPECT_NE(
    estimator.find("bool text_mask_bindings_ok = !dropped_for_signature_change && !is_terminal() &&"),
    std::string::npos
  );
  const auto armed = estimator.find("if (enqueued) {\n        if (text_mask_armed) {");
  ASSERT_NE(armed, std::string::npos);
  const auto hold = estimator.find("text_mask_held_shape = text_mask_shape;");
  ASSERT_NE(hold, std::string::npos);
  EXPECT_GT(hold, armed);
  EXPECT_LT(hold, estimator.find("\n        }", armed));
  // A capture-only root that cannot bind the network goes on without it.
  EXPECT_NE(
    estimator.find(
      "if (text_mask_mapped && !text_mask_graph_capture_only && !text_mask_bindings_ok &&\n"
      "            !dropped_for_signature_change && !is_terminal()) {"
    ),
    std::string::npos
  );
  // No argument record of the root is read before CUDA. The band cut of a root the mask network
  // may run on is a direct dispatch, and the twin is left alone until the finalizer copies it.
  const auto proposal_begin = estimator.find("const bool transaction_published =");
  const auto map_begin = estimator.find("std::array<CUgraphicsResource, 7> interop_resources", proposal_begin);
  ASSERT_NE(proposal_begin, std::string::npos);
  ASSERT_NE(map_begin, std::string::npos);
  const auto prepare = estimator.substr(proposal_begin, map_begin - proposal_begin);
  const auto optional_begin = prepare.find("if (text_mask_frame_eligible) {");
  const auto optional_end = prepare.find("\n      }", optional_begin);
  ASSERT_NE(optional_begin, std::string::npos);
  ASSERT_NE(optional_end, std::string::npos);
  EXPECT_NE(prepare.substr(optional_begin, optional_end - optional_begin).find(
              "context->Dispatch(static_cast<UINT>(text_mask_shape.width) / 16u, static_cast<UINT>(text_mask_shape.height) / 16u, 1u);"),
            std::string::npos);
  EXPECT_EQ(prepare.find("context->CopyResource("), std::string::npos);
  EXPECT_EQ(prepare.find("DispatchIndirect("), std::string::npos);

  // CUDA cannot register an argument buffer, so the arguments are read from a copy.
  EXPECT_NE(
    estimator.find("desc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS"),
    std::string::npos
  );
  const auto submit_begin = estimator.find(
    "if (bindings_ok && !is_terminal() && !dropped_for_signature_change)"
  );
  const auto submit_end = estimator.find("const auto unmap_res = cuda.cuGraphicsUnmapResources(", submit_begin);
  ASSERT_NE(submit_begin, std::string::npos);
  ASSERT_NE(submit_end, std::string::npos);
  const auto unified_submit = estimator.substr(submit_begin, submit_end - submit_begin);
  EXPECT_NE(
    unified_submit.find("prepare_depth_inference_graph(\n              cuda, allow_private_bootstrap"),
    std::string::npos
  );
  EXPECT_NE(
    unified_submit.find("prepare_text_mask_inference_graph(\n                cuda, allow_private_bootstrap"),
    std::string::npos
  );
  EXPECT_NE(unified_submit.find("ensure_depth_conditional_graph("), std::string::npos);
  EXPECT_NE(
    unified_submit.find("conditional_optional_child_policy_e::retain_if_present"),
    std::string::npos
  );
  EXPECT_NE(
    unified_submit.find("conditional_optional_child_policy_e::build_ready"),
    std::string::npos
  );
  EXPECT_NE(
    unified_submit.find("subtitle_work == cuda_conditional_graph::work_flag_e::optional_text_mask"),
    std::string::npos
  );
  EXPECT_EQ(unified_submit.find("enqueueV3("), std::string::npos);
  // Only a rejected receipt of a depth laid out anew and a changed CUDA signature ask for the
  // network again. A changed setting or window width does not.
  const std::string_view refresh_assignment = "gpu_undecided_requires_force_infer_refresh = true;";
  std::size_t refresh_assignments = 0u;
  for (auto at = estimator.find(refresh_assignment); at != std::string::npos; at = estimator.find(refresh_assignment, at + 1u)) {
    ++refresh_assignments;
  }
  EXPECT_EQ(refresh_assignments, 2u);
  const auto rejected = estimator.find("current_publication_remapped && publication_is_current(result.rejected[i])");
  ASSERT_NE(rejected, std::string::npos);
  EXPECT_LT(estimator.find(refresh_assignment, rejected), estimator.find("invalidate_publication();", rejected));
  const auto dropped = estimator.find("if (dropped_for_signature_change) {");
  ASSERT_NE(dropped, std::string::npos);
  EXPECT_LT(estimator.find(refresh_assignment, dropped), estimator.find("\n        }", dropped));
  const auto switching = estimator.find("if (switching_profile)");
  const auto select_shape = estimator.find("target_w = requested_shape.width;", switching);
  ASSERT_NE(switching, std::string::npos);
  ASSERT_NE(select_shape, std::string::npos);
  EXPECT_LT(estimator.find("processed_input_domain = {};", switching), select_shape);
  // The first eligible frame needs a forced root to capture a missing mask graph.
  // Once captured, ordinary mask work must still allow GPU depth reuse. A later
  // signature mismatch is handled after mapping the actual interop pointers.
  const auto candidate_begin = estimator.find("const bool gpu_undecided_host_candidate =");
  const auto candidate_end = estimator.find("auto accepted_submission_class =", candidate_begin);
  ASSERT_NE(candidate_begin, std::string::npos);
  ASSERT_NE(candidate_end, std::string::npos);
  const auto candidate_gate = estimator.substr(candidate_begin, candidate_end - candidate_begin);
  EXPECT_NE(candidate_gate.find("current_shape_matches"), std::string::npos);
  EXPECT_NE(candidate_gate.find("processed_input_domain.matches_analysis_domain("), std::string::npos);
  constexpr std::string_view first_capture =
    "(!text_mask_frame_eligible || text_mask_inference_graph.graph) &&";
  const auto capture_check = candidate_gate.find(first_capture);
  ASSERT_NE(capture_check, std::string::npos);
  auto ordinary_gate = candidate_gate;
  ordinary_gate.erase(capture_check, first_capture.size());
  EXPECT_EQ(ordinary_gate.find("text_mask_"), std::string::npos);
  EXPECT_EQ(ordinary_gate.find("subtitle_work"), std::string::npos);
  EXPECT_NE(
    estimator.find(
      "const bool text_mask_needs_capture =\n"
      "          text_mask_mapped && text_mask_pointer_contract_valid && text_mask_available &&\n"
      "          (!text_mask_inference_graph.graph ||\n"
      "           !detail::cuda_graph_signature_matches(text_mask_inference_graph.policy, text_mask_signature));"
    ),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find(
      "accepted_submission_class == submission_class_e::gpu_undecided &&\n"
      "          (!detail::cuda_graph_signature_matches(\n"
      "             depth_inference_graph.policy, depth_signature\n"
      "           ) ||\n"
      "           text_mask_needs_capture);"
    ),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("request.baseline_frame_id == cached_current_publication->depth_owner_frame_id"),
    std::string::npos
  ) << "Adaptive comparison must name the receipt's actual infer owner, not completed color";
  EXPECT_NE(
    estimator.find("publication_is_current(receipt.expected)"),
    std::string::npos
  );
  EXPECT_NE(estimator.find("cached_current_publication = receipt;"), std::string::npos);
  const auto completion_begin = estimator.find("completed_depth_metadata_t complete_ready_pending(");
  const auto finish_begin = estimator.find("depth_step_result_t finish_pending(", completion_begin);
  ASSERT_NE(completion_begin, std::string::npos);
  ASSERT_NE(finish_begin, std::string::npos);
  const auto completion_body = estimator.substr(completion_begin, finish_begin - completion_begin);
  const std::string_view publication_steps[] {
    "dispatch_pending_gpu_completion_trace();",
    "snapshot_pending_publication_receipt();",
    "pending_gpu_trace_append = {};",
    "mark_d3d_post_end(d3d_timer);",
    "snapshots.raw_model_depth = snapshot_buffer(",
    "snapshots.model_input = snapshot_buffer(",
    "return consume_pending_completion(",
  };
  // Time the trace and receipt with production. Dump copies follow that marker and precede
  // retirement of the pending observation.
  std::size_t next_step = 0u;
  for (const auto step : publication_steps) {
    const auto found = completion_body.find(step, next_step);
    ASSERT_NE(found, std::string::npos) << step;
    next_step = found + step.size();
  }
  for (const auto step : {publication_steps[0], publication_steps[1]}) {
    EXPECT_EQ(estimator.find(step), estimator.rfind(step)) << step;
  }
  const auto trace_begin = estimator.find("void dispatch_pending_gpu_completion_trace()");
  const auto trace_end = estimator.find("completed_depth_metadata_t consume_pending_completion(", trace_begin);
  ASSERT_NE(trace_begin, std::string::npos);
  ASSERT_NE(trace_end, std::string::npos);
  const auto trace_body = estimator.substr(trace_begin, trace_end - trace_begin);
  EXPECT_NE(trace_body.find("near_identical_transaction.srv.Get()"), std::string::npos);
  EXPECT_EQ(trace_body.find("CopyResource("), std::string::npos);
  const auto trace_dispatch = trace_body.find("context->Dispatch(1u, 1u, 1u);");
  ASSERT_NE(trace_dispatch, std::string::npos);
  EXPECT_NE(trace_body.find("context->CSSetShaderResources(0u, 2u, null_inputs);", trace_dispatch),
            std::string::npos)
    << "Release the producer SRV binding before the next transaction upload or CUDA map";
  EXPECT_NE(
    unified_submit.find(
      "\"conditional graph launch failed\",\n                  launched,\n"
      "                  true,\n                  true"
    ),
    std::string::npos
  );
  const auto wrapper_reset_begin = estimator.find(
    "[[nodiscard]] bool reset_depth_conditional_graph()"
  );
  const auto wrapper_reset_end = estimator.find(
    "[[nodiscard]] bool destroy_inference_graph(", wrapper_reset_begin
  );
  ASSERT_NE(wrapper_reset_begin, std::string::npos);
  ASSERT_NE(wrapper_reset_end, std::string::npos);
  const auto wrapper_reset = estimator.substr(
    wrapper_reset_begin, wrapper_reset_end - wrapper_reset_begin
  );
  EXPECT_NE(
    wrapper_reset.find("if (depth_conditional_optional_child_graph)"),
    std::string::npos
  );
  const auto prepare_begin = estimator.find("bool prepare_depth_inference_graph(");
  const auto prepare_end = estimator.find("// Caching", prepare_begin);
  ASSERT_NE(prepare_begin, std::string::npos);
  ASSERT_NE(prepare_end, std::string::npos);
  const auto prepare_body = estimator.substr(prepare_begin, prepare_end - prepare_begin);
  EXPECT_NE(prepare_body.find("exec_context->enqueueV3(cu_stream)"), std::string::npos);
  EXPECT_NE(prepare_body.find("text_mask_exec_context->enqueueV3(cu_stream)"), std::string::npos);
  EXPECT_EQ(prepare_body.find("cuGraphInstantiateWithFlags"), std::string::npos);

  const auto wrapper_launch = estimator.find(
    "const CUresult launched = cuda.cuGraphLaunch(", submit_begin
  );
  const auto joined_unmap = estimator.find(
    "cuda.cuGraphicsUnmapResources(\n        interop_resource_count, interop_resources.data(), cu_stream", submit_end
  );
  const auto joined_event = estimator.find(
    "record_inference_done_event(\n          cuda,", joined_unmap
  );
  ASSERT_NE(wrapper_launch, std::string::npos);
  ASSERT_NE(joined_unmap, std::string::npos);
  ASSERT_NE(joined_event, std::string::npos);
  EXPECT_LT(wrapper_launch, joined_unmap);
  EXPECT_LT(joined_unmap, joined_event);

  // A forced root launches the wrapper too, but its passes are dispatched directly. Every pass of a
  // root the GPU decides takes its arguments from the finalizer.
  const auto dispatch_begin = estimator.find("void dispatch_infer_postprocess(");
  const auto dispatch_end = estimator.find(
    "bool dispatch_near_identical_finalizer()",
    dispatch_begin
  );
  ASSERT_NE(dispatch_begin, std::string::npos);
  ASSERT_NE(dispatch_end, std::string::npos);
  const auto dispatch_body = estimator.substr(dispatch_begin, dispatch_end - dispatch_begin);
  EXPECT_NE(
    dispatch_body.find("if (!gpu_undecided_postprocess_pending())"),
    std::string::npos
  );
  EXPECT_NE(dispatch_body.find("context->Dispatch(direct_x, direct_y, direct_z)"), std::string::npos);
  EXPECT_NE(dispatch_body.find("context->DispatchIndirect("), std::string::npos);
  const auto finalizer_begin = estimator.find(
    "bool dispatch_near_identical_finalizer()"
  );
  const auto finalizer_end = estimator.find(
    "static prepared_text_mask_ptr prepare_text_mask_context(", finalizer_begin
  );
  ASSERT_NE(finalizer_begin, std::string::npos);
  ASSERT_NE(finalizer_end, std::string::npos);
  const auto finalizer_body = estimator.substr(
    finalizer_begin, finalizer_end - finalizer_begin
  );
  const auto one_direct_dispatch = finalizer_body.find("context->Dispatch(1u, 1u, 1u)");
  ASSERT_NE(one_direct_dispatch, std::string::npos);
  EXPECT_EQ(
    finalizer_body.find("context->Dispatch(1u, 1u, 1u)", one_direct_dispatch + 1u),
    std::string::npos
  );
  const auto unbind = finalizer_body.find("context->CSSetUnorderedAccessViews(0u, 4u, null_outputs, nullptr);", one_direct_dispatch);
  const auto receipt_copy = finalizer_body.find("context->CopyResource(");
  ASSERT_NE(unbind, std::string::npos);
  ASSERT_NE(receipt_copy, std::string::npos);
  EXPECT_LT(unbind, receipt_copy);
  EXPECT_EQ(finalizer_body.find("context->CopyResource(", receipt_copy + 1u), std::string::npos);
  EXPECT_NE(finalizer_body.find("near_identical_transaction.dispatch.Get()", receipt_copy), std::string::npos);
  EXPECT_NE(finalizer_body.find("near_identical_transaction.buffer.Get()", receipt_copy), std::string::npos);
  // The arguments of a kept depth (u0) are strictly D3D-only. CUDA's transaction stays at u3.
  EXPECT_NE(
    finalizer_body.find(
      "ID3D11UnorderedAccessView *outputs[4] = {\n"
      "        kept_dispatch_uav.Get(),\n"
      "        nullptr,\n"
      "        nullptr,\n"
      "        near_identical_transaction.uav.Get(),\n"
      "      };"
    ),
    std::string::npos
  );
  EXPECT_NE(finalizer_body.find("update_pending_text_mask_constants()"), std::string::npos);
}

TEST(HostSbsNearIdenticalPolicyTest, AFinishedRootIsPublishedInOrderAndWithoutWaiting) {
  const auto estimator = read_video_depth_estimator_sources();
  const auto begin = estimator.find("bool publish_completed_root(\n");
  const auto end = estimator.find("void update_throughput_stats()", begin);
  ASSERT_NE(begin, std::string::npos);
  ASSERT_NE(end, std::string::npos);
  const auto body = estimator.substr(begin, end - begin);

  // The finalizer writes the arguments of every later pass. The history belongs to the depth that
  // was just made, and the text is laid over it last.
  std::size_t next = 0u;
  for (const std::string_view step : {
         "invalidate_publication();",
         "dispatch_near_identical_finalizer()",
         "depth_field.record(",
         "dispatch_depth_history(skip_input_history)",
         "dispatch_text_protection()",
       }) {
    const auto found = body.find(step, next);
    ASSERT_NE(found, std::string::npos) << step;
    next = found + step.size();
  }
  // A root the GPU decides has its passes follow the GPU's own arguments.
  EXPECT_NE(body.find(".infer = near_identical_transaction.uav.Get(),"), std::string::npos);
  EXPECT_NE(body.find(".remap = kept_dispatch_uav.Get(),"), std::string::npos);
  EXPECT_NE(body.find("gpu_undecided_postprocess_pending() ? &decision : nullptr"), std::string::npos);
  for (const auto *blocking : {"->Map(", "GetData(", "Flush(", "cuStreamSynchronize", "sleep_for"}) {
    EXPECT_EQ(body.find(blocking), std::string::npos) << blocking;
  }
}
