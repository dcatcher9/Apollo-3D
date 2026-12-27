/**
 * @file tests/unit/test_video_shader_sources.cpp
 * @brief Contracts read from the shader, display and harness sources as text.
 */
#include "test_video_support.h"

namespace {
  // display_vram.cpp with the sources split from it, for checks that a text is in none of them.
  std::string read_display_vram_sources() {
    std::string sources;
    for (const auto *name : {
           "display_vram.cpp",
           "display_vram_internal.h",
           "display_vram_shaders.cpp",
           "display_vram_capture.cpp",
           "display_vram_model_preparation_test.inc",
           "display_vram_conversion_poll_test.inc",
           "sbs_gpu_timer_ring.h",
           "host_sbs_telemetry_publisher.h",
         }) {
      const auto source =
        read_source_file(std::string {SUNSHINE_SOURCE_DIR "/src/platform/windows/"} + name);
      EXPECT_FALSE(source.empty()) << name;
      sources += source;
    }
    return sources;
  }
}  // namespace

TEST(DirectxShaderSourceTest, HostSbsLatestV2LineageIsNotCurrentRenderAuthorization) {
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  ASSERT_FALSE(display.empty());

  const auto retain_begin = display.find("[[nodiscard]] bool retain_latest_v2_lineage(");
  const auto retain_end = display.find("bool ensure_sbs_intermediate_storage", retain_begin);
  ASSERT_NE(retain_begin, std::string::npos);
  ASSERT_NE(retain_end, std::string::npos);
  const auto retain = display.substr(retain_begin, retain_end - retain_begin);
  EXPECT_NE(
    retain.find("host_sbs_latest_v2_completion_retention_allowed"),
    std::string::npos
  );
  EXPECT_EQ(retain.find("matched_input_reuse_kind"), std::string::npos);

  const auto frame_begin = display.find("const auto frame_id = ++sbs_frame_sequence");
  const auto post_completion = display.find(
    "// Cached fields alias the estimator's singleton V2 textures",
    frame_begin
  );
  ASSERT_NE(frame_begin, std::string::npos);
  ASSERT_NE(post_completion, std::string::npos);
  const auto selection = display.substr(frame_begin, post_completion - frame_begin);
  EXPECT_NE(selection.find("host_sbs_latest_v2_lineage_reset_required"), std::string::npos);
  EXPECT_NE(selection.find("const bool cached_geometry_render_allowed"), std::string::npos);
  EXPECT_NE(selection.find("host_sbs_cached_geometry_render_allowed"), std::string::npos);

  // Each transition that can revoke or rewrite the singleton resources must clear the borrowed
  // lineage before the branch continues. A total reset count could miss one of these boundaries
  // while counting an unrelated new reset, and would reject additional safe revocation paths.
  const auto expect_reset_between = [](const std::string &source, const char *boundary, const char *begin_anchor, const char *end_anchor, const char *operation = "latest_v2_lineage.reset();") {
    SCOPED_TRACE(boundary);
    const auto begin = source.find(begin_anchor);
    ASSERT_NE(begin, std::string::npos);
    const auto end = source.find(end_anchor, begin + std::string_view {begin_anchor}.size());
    ASSERT_NE(end, std::string::npos);
    const auto reset = source.find(operation, begin);
    ASSERT_NE(reset, std::string::npos);
    EXPECT_LT(reset, end) << "Revocation must precede the branch's next ownership action.";
  };

  struct boundary_t {
    const char *name, *begin, *end;
  };

  const boundary_t selection_boundaries[] {
    {"lost window/video authority", "!window_region_authorized_for_render(*render_attribution())", "return false;"},
    {"route/dump/reprocess/terminal revocation", "if (detail::host_sbs_latest_v2_lineage_reset_required(", "const bool cached_geometry_render_allowed"},
    {"authority changes during matched copy", "completion_finalized_before_admission && matched_render_capture &&\n                !matched_route_matches_current(", "clear_matched_selection();"},
    {"admission revokes an early publication", "!depth_estimator->publication_is_current(step_observation.publication)", "completion_finalized_before_admission = false;"},
    {"invalid adaptive submission class", "models::gpu_adaptive_submission_class_e::invalid", "if (force_infer_transaction_enqueued) {"},
    {"missing force-infer capture causality", "!matched_candidate_slot->attribution.inference_content_timestamp ||", "// The forced full-source submission has retired the old ROI authority."},
  };
  for (const auto &boundary : selection_boundaries) {
    expect_reset_between(selection, boundary.name, boundary.begin, boundary.end);
  }
  expect_reset_between(selection, "consuming the pending owner",
                       "const auto consume_matched_completion =", "std::exchange(pending_matched_frame, nullptr)");
  const boundary_t completion_boundaries[] {
    {"early ready completion or producer failure", "if (polled.ready) {", "adopt_matched_completion("},
    {"unchanged pending input completes", "unchanged_content_submission_suppressed = true;", "} else if (inference_pending"},
    {"ordinary asynchronous completion", "step_observation.completed_frame_valid &&\n                  !completion_finalized_before_admission", "adopt_matched_completion(*completed);"},
    {"current-frame completion no longer pending", "detail::host_sbs_same_frame_completion_e::keep_pending\n", "clear_matched_selection();"},
  };
  for (const auto &boundary : completion_boundaries) {
    expect_reset_between(selection, boundary.name, boundary.begin, boundary.end, "consume_matched_completion(");
  }

  expect_reset_between(display, "terminal pipeline failure", "void fail_depth_pipeline_flat()", "matched_presentation_cache.reset();");
  expect_reset_between(display, "output/session initialization", "int init_output(", "matched_presentation_cache.reset();");
}

TEST(DirectxShaderSourceTest, HostSbsCompletionBindsTheEstimatorGridToTheSubmittedDomain) {
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  ASSERT_FALSE(display.empty());

  const auto realize_begin = display.find("realize_depth_input_region(");
  const auto completion_begin = display.find(
    "depth_completion_region_matches_submission(", realize_begin
  );
  const auto cache_begin = display.find("class matched_presentation_cache_t");
  const auto slot_begin = display.find("struct matched_frame_slot_t", cache_begin);
  ASSERT_NE(realize_begin, std::string::npos);
  ASSERT_NE(completion_begin, std::string::npos);
  ASSERT_NE(cache_begin, std::string::npos);
  ASSERT_NE(slot_begin, std::string::npos);

  const auto realization = display.substr(realize_begin, completion_begin - realize_begin);
  EXPECT_NE(
    realization.find("host_sbs_convex2x_content_rect("),
    std::string::npos
  );
  EXPECT_NE(
    realization.find("host_sbs_v2_depth_shape_is_authenticated"),
    std::string::npos
  );

  const auto cache = display.substr(cache_begin, slot_begin - cache_begin);
  EXPECT_NE(
    cache.find("depth_analysis_domain_matches_realization("),
    std::string::npos
  );
  EXPECT_NE(cache.find("field_width_"), std::string::npos);
  EXPECT_NE(cache.find("field_height_"), std::string::npos);

  EXPECT_EQ(
    read_display_vram_sources().find("est.input_region != render_attribution()->depth_input_region"),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, VideoRoiExactProofIsIndependentOfInferenceAndPresentationIdentity) {
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  ASSERT_FALSE(display.empty());

  // Retained analysis carries its own proof and controls reuse independently of the draw colour.
  EXPECT_NE(display.find("latest_v2_lineage.attribution = attribution;"), std::string::npos);
  EXPECT_NE(display.find("attribution.unchanged_roi_proof.reset(attribution.inference_ddup_damage, *proof_region);"), std::string::npos);
  EXPECT_NE(display.find("attribution.unchanged_roi_proof.observe(current_damage, *region)"), std::string::npos);

  const auto colour_begin = display.find("const bool uses_current_colour =");
  const auto colour_end = display.find("const bool v2_repeat_age_expired", colour_begin);
  ASSERT_NE(colour_begin, std::string::npos);
  ASSERT_NE(colour_end, std::string::npos);
  const auto colour = display.substr(colour_begin, colour_end - colour_begin);
  EXPECT_NE(colour.find("current_source_timestamp"), std::string::npos);
  EXPECT_NE(colour.find("current_content_timestamp"), std::string::npos);
  EXPECT_NE(colour.find("reuse_now"), std::string::npos);
  EXPECT_NE(colour.find("cached_current_color_warp"), std::string::npos);
  EXPECT_NE(colour.find("const auto draw_colour = uses_current_colour ? sbs_draw_colour_t {"), std::string::npos);
  EXPECT_EQ(colour.find("inference_content_timestamp"), std::string::npos);
  EXPECT_EQ(colour.find("inference_ddup_damage"), std::string::npos);
  EXPECT_EQ(colour.find("unchanged_roi_proof"), std::string::npos);
}

TEST(DirectxShaderSourceTest, VideoRoiSamplesRetainedSourceAndCopiesOnlyForDump) {
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  const auto dump = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump.cpp"
  );
  const auto estimator = read_video_depth_estimator_sources();
  const auto preprocess = read_source_file(
    SUNSHINE_SOURCE_DIR
    "/src_assets/windows/assets/shaders/directx/rgb_to_nchw_common.hlsl"
  );
  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(dump.empty());
  ASSERT_FALSE(estimator.empty());
  ASSERT_FALSE(preprocess.empty());

  EXPECT_NE(
    display.find("matched_candidate_slot->analysis_input_srv()"),
    std::string::npos
  );
  const auto select_begin = display.find("    void select_depth_input_region(");
  const auto select_end = display.find("    bool prepare_matched_frame(", select_begin);
  ASSERT_NE(select_begin, std::string::npos);
  ASSERT_NE(select_end, std::string::npos);
  const auto selection = display.substr(select_begin, select_end - select_begin);
  EXPECT_EQ(
    selection.find("prepare_diagnostic_roi_crop("),
    std::string::npos
  );

  std::size_t diagnostic_crop_references = 0u;
  for (std::size_t offset = 0u;
       (offset = display.find("prepare_diagnostic_roi_crop(", offset)) !=
       std::string::npos;
       ++offset) {
    ++diagnostic_crop_references;
  }
  EXPECT_EQ(diagnostic_crop_references, 1u)
    << "Only the completed Dump 3D call may remain in the live display path";
  EXPECT_NE(dump.find("struct diagnostic_roi_crop"), std::string::npos);
  EXPECT_NE(
    dump.find("dumper::prepare_diagnostic_roi_crop("),
    std::string::npos
  );
  EXPECT_NE(
    dump.find("ctx->CopySubresourceRegion("),
    std::string::npos
  );
  const auto dump_begin = display.find("const bool complete_dump_snapshot =");
  const auto dump_copy = display.find("prepare_diagnostic_roi_crop(", dump_begin);
  const auto dump_ready = display.find("const bool dump_roi_source_ready", dump_begin);
  ASSERT_NE(dump_begin, std::string::npos);
  ASSERT_NE(dump_copy, std::string::npos);
  ASSERT_NE(dump_ready, std::string::npos);
  EXPECT_LT(dump_copy, dump_ready);
  const auto dump_source = display.substr(dump_begin, dump_ready - dump_begin);
  EXPECT_NE(dump_source.find("matched_render_capture &&"), std::string::npos);
  EXPECT_NE(dump_source.find("matched_render_capture->analysis_input_srv()"), std::string::npos);
  EXPECT_NE(dump_source.find("matched_render_capture->texture.get()"), std::string::npos);
  EXPECT_NE(
    display.find("dump_frame.depth_input_source = dump_depth_input_source", dump_ready),
    std::string::npos
  );
  EXPECT_NE(
    display.find("sbs_dumper.release_diagnostic_roi_crop()", dump_ready),
    std::string::npos
  );

  EXPECT_NE(
    estimator.find("requested.source_width != input_desc.Width"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("requested.source_height != input_desc.Height"),
    std::string::npos
  );
  const auto source_buffer = estimator.find("void ensure_source_region_cbuffer(");
  const auto temporal_reset = estimator.find(
    "void reset_temporal_state_for_input_domain()", source_buffer
  );
  ASSERT_NE(source_buffer, std::string::npos);
  ASSERT_NE(temporal_reset, std::string::npos);
  const auto source_buffer_body = estimator.substr(
    source_buffer, temporal_reset - source_buffer
  );
  EXPECT_NE(source_buffer_body.find("D3D11_USAGE_DEFAULT"), std::string::npos);
  EXPECT_NE(source_buffer_body.find("UpdateSubresource("), std::string::npos);
  EXPECT_NE(
    source_buffer_body.find("cb_source_region == source_region"),
    std::string::npos
  );

  EXPECT_NE(
    preprocess.find("#include \"include/depth_source_region.hlsl\""),
    std::string::npos
  );
  EXPECT_NE(
    preprocess.find("DepthSourceRegionLoadPosition("),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, Convex2xRoiRendererUsesTheAuthenticatedFieldContent) {
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  const auto dump = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/sbs_debug_dump.cpp"
  );
  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(dump.empty());

  const auto convert_begin = display.find("    int convert(");
  const auto convert_end = display.find("    bool set_stream_gamma(", convert_begin);
  ASSERT_NE(convert_begin, std::string::npos);
  ASSERT_NE(convert_end, std::string::npos);
  const auto convert = display.substr(convert_begin, convert_end - convert_begin);
  // The realized source rectangle and field content must follow the selected completed owner
  // into the renderer constants.
  const auto plan = display.find("sbs_draw_geometry_t select_sbs_draw_geometry(");
  const auto plan_end = display.find("    void emit_test_observation(", plan);
  ASSERT_NE(plan, std::string::npos);
  ASSERT_NE(plan_end, std::string::npos);
  const auto selection = display.substr(plan, plan_end - plan);
  EXPECT_NE(selection.find(".region = &completed->input_region,\n          .field_content = &completed->field_content,"), std::string::npos);
  const auto selected_domain = convert.find("const auto geometry = select_sbs_draw_geometry(");
  ASSERT_NE(selected_domain, std::string::npos);
  const auto bind = convert.find("if (!update_sbs_constant_buffer(", selected_domain);
  ASSERT_NE(bind, std::string::npos);
  const auto bind_end = convert.find("models::host_sbs_subtitle_render_constants_t subtitle_constants", bind);
  ASSERT_NE(bind_end, std::string::npos);
  const auto binding = convert.substr(bind, bind_end - bind);
  EXPECT_NE(binding.find("geometry.region,\n                  geometry.field_content"),
            std::string::npos);
  const auto forward_begin = display.find("    bool update_sbs_constant_buffer(");
  const auto forward_end = display.find(
    "    bool update_sbs_subtitle_constant_buffer(",
    forward_begin
  );
  ASSERT_NE(forward_begin, std::string::npos);
  ASSERT_NE(forward_end, std::string::npos);
  const auto forward = display.substr(forward_begin, forward_end - forward_begin);
  EXPECT_NE(
    forward.find("const models::depth_tensor_content_rect_t *field_content"),
    std::string::npos
  );
  EXPECT_NE(forward.find("host_sbs_pipeline::geometry_constants(\n        content_scale_x,\n        content_scale_y,\n        input_region,\n        field_content"), std::string::npos);
  // The live converter and the offline native pass share one b2 value owner.
  const auto pipeline = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/host_sbs_pipeline.cpp"
  );
  ASSERT_FALSE(pipeline.empty());
  const auto update_begin = pipeline.find("std::optional<models::host_sbs_v2_geometry_t> geometry_constants(");
  const auto update_end = pipeline.find("models::host_sbs_subtitle_render_constants_t subtitle_constants(", update_begin);
  ASSERT_NE(update_begin, std::string::npos);
  ASSERT_NE(update_end, std::string::npos);
  const auto update = pipeline.substr(update_begin, update_end - update_begin);
  EXPECT_NE(
    update.find("const models::depth_tensor_content_rect_t *field_content"),
    std::string::npos
  );
  EXPECT_NE(update.find("input_region && input_region->is_video_region() && input_region->valid()"), std::string::npos);
  EXPECT_NE(update.find("const auto &renderer_content = field_content ?"), std::string::npos);
  EXPECT_NE(update.find("if (!renderer_content.valid())"), std::string::npos);
  EXPECT_NE(update.find("geometry.tensor_content_left = renderer_content.left"), std::string::npos);
  EXPECT_NE(update.find("geometry.tensor_content_top = renderer_content.top"), std::string::npos);
  EXPECT_NE(update.find("geometry.tensor_content_right = renderer_content.right"), std::string::npos);
  EXPECT_NE(update.find("geometry.tensor_content_bottom = renderer_content.bottom"), std::string::npos);

  EXPECT_NE(
    dump.find("calibrated_dav2_shape_for_dump(completed)"),
    std::string::npos
  ) << "Dump 3D must authenticate the embedded DAV2 calibration separately from its single-high capture grid";
  EXPECT_NE(
    dump.find("capture_tensor_grid_is_authenticated(completed)"),
    std::string::npos
  ) << "Dump 3D must fail closed on stale split-grid or arbitrary high-resolution claims";
}

TEST(DirectxShaderSourceTest, PendingCompletionReusesThePreparedConstantBuffer) {
  const auto estimator = read_video_depth_estimator_sources();
  ASSERT_FALSE(estimator.empty());

  const auto helper_begin = estimator.find("completed_depth_metadata_t complete_ready_pending(");
  const auto finish_begin = estimator.find("depth_step_result_t finish_pending(", helper_begin);
  const auto finish_end = estimator.find("pending_depth_poll_result try_finish_pending(", finish_begin);
  ASSERT_NE(helper_begin, std::string::npos);
  ASSERT_NE(finish_begin, std::string::npos);
  ASSERT_NE(finish_end, std::string::npos);
  const auto helper = estimator.substr(helper_begin, finish_begin - helper_begin);
  EXPECT_NE(helper.find("d3d_perf_slot *d3d_timer"), std::string::npos);
  EXPECT_NE(helper.find("const bool snapshot_requested"), std::string::npos);
  EXPECT_NE(helper.find("normalize_depth_output("), std::string::npos);
  for (const auto *caller_owned : {"ensure_cbuffers(", "ensure_source_region_cbuffer(", "begin_d3d_perf(", "mark_d3d_pre_start(", "end_d3d_perf("}) {
    EXPECT_EQ(helper.find(caller_owned), std::string::npos) << caller_owned;
  }
  const auto finish = estimator.substr(finish_begin, finish_end - finish_begin);
  const auto finish_constants = finish.find("ensure_cbuffers(pending_root->color_space, pending_root->input_region);");
  const auto finish_region = finish.find("ensure_source_region_cbuffer(pending_root->input_region);");
  const auto finish_timer = finish.find("begin_d3d_perf(true, false)");
  const auto finish_complete = finish.find("complete_ready_pending(");
  ASSERT_NE(finish_constants, std::string::npos);
  ASSERT_NE(finish_region, std::string::npos);
  ASSERT_NE(finish_timer, std::string::npos);
  ASSERT_NE(finish_complete, std::string::npos);
  EXPECT_LT(finish_constants, finish_timer);
  EXPECT_LT(finish_region, finish_timer);
  EXPECT_LT(finish_timer, finish_complete);
  EXPECT_EQ(finish.find("normalize_depth_output("), std::string::npos);

  const auto constants = estimator.find("// Keep the pending transfer and crop constants");
  const auto complete = estimator.find("completed = complete_ready_pending(", constants);
  ASSERT_NE(constants, std::string::npos);
  ASSERT_NE(complete, std::string::npos);
  const auto completion_setup = estimator.substr(constants, complete - constants);
  std::size_t ensures = 0u;
  for (std::size_t offset = 0u;
       (offset = completion_setup.find("ensure_cbuffers(", offset)) !=
       std::string::npos;
       ++offset) {
    ++ensures;
  }
  EXPECT_EQ(ensures, 1u);
  EXPECT_EQ(completion_setup.find("normalize_depth_output("), std::string::npos);
  EXPECT_NE(
    completion_setup.find(
      "pending_root ? pending_root->color_space : color_space"
    ),
    std::string::npos
  );
  EXPECT_NE(
    completion_setup.find(
      "pending_root ? pending_root->input_region : input_region"
    ),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, V2ProducerFailureUsesTheCanonicalTerminalLatch) {
  const auto estimator = read_video_depth_estimator_sources();
  ASSERT_FALSE(estimator.empty());

  const auto failure = estimator.find("void fail_parallax_v2_producer(");
  const auto ensure = estimator.find("bool ensure_parallax_v2_resources()", failure);
  ASSERT_NE(failure, std::string::npos);
  ASSERT_NE(ensure, std::string::npos);
  std::size_t ensure_occurrences = 0u;
  for (std::size_t offset = 0u;
       (offset = estimator.find("ensure_parallax_v2_resources()", offset)) !=
       std::string::npos;
       ++offset) {
    ++ensure_occurrences;
  }
  EXPECT_EQ(ensure_occurrences, 2u)
    << "The lazy resource initializer must retain one terminal-latching caller.";
  const auto failure_body = estimator.substr(failure, ensure - failure);
  EXPECT_NE(
    failure_body.find("Host SBS V2 producer failed:"),
    std::string::npos
  );
  EXPECT_NE(
    failure_body.find("release_parallax_v2_resources();"),
    std::string::npos
  );

  const auto terminal = estimator.find(
    "if (!ensure_parallax_v2_resources())",
    ensure
  );
  ASSERT_NE(terminal, std::string::npos);
  const auto terminal_end = estimator.find("}", terminal);
  ASSERT_NE(terminal_end, std::string::npos);
  EXPECT_NE(
    estimator.substr(terminal, terminal_end - terminal).find(
      "mark_terminal_failure();"
    ),
    std::string::npos
  );

  EXPECT_NE(
    estimator.find("enum class lifecycle_state_e : std::uint8_t"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("if (!is_operational())"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("if (!is_operational() || !input_srv)"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("return !pimpl || !pimpl->is_operational();"),
    std::string::npos
  );
}

TEST(SbsBenchHarnessSourceTest, OfflineWarpTimingReadbackIsBoundedAndExact) {
  const auto harness = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/sbs_bench_harness.cpp"
  );
  ASSERT_FALSE(harness.empty());

  const auto begin = harness.find("const auto warp_timing_deadline =");
  const auto end = harness.find("sbs_perf::tick();", begin);
  ASSERT_NE(begin, std::string::npos);
  ASSERT_NE(end, std::string::npos);
  const auto timing = harness.substr(begin, end - begin);
  EXPECT_NE(timing.find("std::chrono::seconds {30}"), std::string::npos);
  EXPECT_NE(timing.find("D3D11_ASYNC_GETDATA_DONOTFLUSH"), std::string::npos);
  EXPECT_NE(timing.find("warp_timing_status == S_FALSE"), std::string::npos);
  EXPECT_NE(timing.find("warp_timing_status != S_OK"), std::string::npos);
  EXPECT_NE(timing.find("hs != S_OK || he != S_OK"), std::string::npos);
  EXPECT_EQ(
    harness.find(
      "while (ctx->GetData(warp_disjoint.Get(), &timing, sizeof(timing), 0) == "
      "S_FALSE)"
    ),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, LiveAndOfflineShareStatelessV2DrawRecorder) {
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  const auto harness = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/sbs_bench_harness.cpp"
  );
  const auto recorder = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/host_sbs_v2_renderer.cpp"
  );
  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(harness.empty());
  ASSERT_FALSE(recorder.empty());

  EXPECT_NE(display.find("record_host_sbs_v2_draw("), std::string::npos);
  EXPECT_NE(harness.find("record_host_sbs_v2_draw("), std::string::npos);
  EXPECT_NE(recorder.find("context->OMSetRenderTargets("), std::string::npos);
  EXPECT_NE(recorder.find("context->IASetInputLayout(nullptr)"), std::string::npos);
  EXPECT_NE(
    recorder.find("context->IASetPrimitiveTopology("),
    std::string::npos
  );
  EXPECT_NE(recorder.find("context->PSSetShaderResources("), std::string::npos);
  EXPECT_NE(recorder.find("context->PSSetConstantBuffers(2u"), std::string::npos);
  EXPECT_NE(recorder.find("context->Draw(3u, 0u)"), std::string::npos);
  EXPECT_NE(
    recorder.find("context->OMSetRenderTargets(0u, nullptr, nullptr)"),
    std::string::npos
  );
  EXPECT_NE(
    recorder.find("context->PSSetShaderResources(0u, resource_count, null_resources.data())"),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, PackedPresentationCannotSeedSemanticLineage) {
  const auto display = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp"
  );
  const auto estimator_header = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/video_depth_estimator.h"
  );
  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(estimator_header.empty());

  EXPECT_EQ(read_display_vram_sources().find("cuStreamSynchronize"), std::string::npos);
  EXPECT_NE(
    estimator_header.find("finish_pending_depth_for_evaluation"),
    std::string::npos
  ) << "Only the offline evaluator may synchronously finish its private transaction.";

  const auto retention = display.find(
    "host_sbs_packed_output_can_enter_presentation_cache("
  );
  const auto retention_end = display.find("sbs_gpu_timers.mark_warp_end", retention);
  ASSERT_NE(retention, std::string::npos);
  ASSERT_NE(retention_end, std::string::npos);
  const auto body = display.substr(retention, retention_end - retention);
  EXPECT_NE(body.find("v2_live_warp_selected"), std::string::npos);
  EXPECT_NE(body.find("draw_colour.pixel_source_frame_id"), std::string::npos);
  for (const auto *forbidden_authority : {
         "latest_v2_lineage.",
         "latest_v2_lineage =",
         "reusable_text_mask_input",
         "gpu_observation_barrier",
         "unchanged_roi_proof",
         "depth_reuse_authorization",
       }) {
    EXPECT_EQ(body.find(forbidden_authority), std::string::npos)
      << forbidden_authority;
  }

  const auto selection = display.find(
    "host_sbs_should_repeat_packed_presentation("
  );
  ASSERT_NE(selection, std::string::npos);
  const auto selection_end = display.find(");", selection);
  ASSERT_NE(selection_end, std::string::npos);
  const auto selection_body = display.substr(selection, selection_end - selection);
  EXPECT_NE(selection_body.find("repeat_hold_age"), std::string::npos);
  EXPECT_EQ(selection_body.find("repeat_source_age"), std::string::npos);
  const auto source_observation = display.find(
    "matched_presentation_cache.observe_current_source(current_source_timestamp, gamma_now)"
  );
  ASSERT_NE(source_observation, std::string::npos);
  const auto early_completion_poll = display.find("auto polled = poll_pending_depth(&*prior_poll_plan,");
  ASSERT_NE(early_completion_poll, std::string::npos);
  EXPECT_LT(source_observation, early_completion_poll);
  const auto timeout_observation = display.find(
    "matched_presentation_cache.observe_timeout(v2_repeat_age_expired, presentation_output)"
  );
  const auto recorder_failure = display.find("if (!draw_recorded)");
  ASSERT_NE(timeout_observation, std::string::npos);
  ASSERT_NE(recorder_failure, std::string::npos);
  EXPECT_LT(recorder_failure, timeout_observation);
  const auto output_classification = display.rfind("const auto presentation_output =", recorder_failure);
  ASSERT_NE(output_classification, std::string::npos);
  EXPECT_NE(display.substr(output_classification, recorder_failure - output_classification).find(
              "v2_live_warp_selected ? presentation_output_e::completed"),
            std::string::npos);
  const auto route_gate = display.rfind(
    "const bool packed_presentation_route_matches =",
    selection
  );
  ASSERT_NE(route_gate, std::string::npos);
  const auto route_body = display.substr(route_gate, selection - route_gate);
  for (const auto *required_gate : {
         "matched_presentation_cache.route_matches(",
         "live_source_desc.Width",
         "live_source_desc.Height",
         "input_color_space",
         "depth_authority_reprocess_pending",
         "producer_terminal",
         "live_presentation_authority()",
       }) {
    EXPECT_NE(route_body.find(required_gate), std::string::npos) << required_gate;
  }
  const auto forward_begin = display.find("presentation_authority_t live_presentation_authority()");
  const auto forward_end = display.find("bool matched_route_matches_current(", forward_begin);
  ASSERT_NE(forward_begin, std::string::npos);
  ASSERT_NE(forward_end, std::string::npos);
  EXPECT_NE(display.substr(forward_begin, forward_end - forward_begin).find("return authority.presentation_authority();"),
            std::string::npos);
  // The authority tracker owns the live route epoch the converter compares.
  const auto tracker = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/platform/windows/host_sbs_authority_tracker.cpp"
  );
  ASSERT_FALSE(tracker.empty());
  const auto authority_begin = tracker.find("presentation_authority_t host_sbs_authority_tracker_t::presentation_authority() const noexcept");
  const auto authority_end = tracker.find("presentation_authority_t host_sbs_authority_tracker_t::presentation_authority(\n", authority_begin);
  ASSERT_NE(authority_begin, std::string::npos);
  ASSERT_NE(authority_end, std::string::npos);
  const auto authority = tracker.substr(authority_begin, authority_end - authority_begin);
  for (const auto *field : {
         "authority_generation(live_window_authority)",
         "authority_generation(live_foreground_region)",
         "live_browser_authority_epoch",
         "interactive_move_size_observed",
       }) {
    EXPECT_NE(authority.find(field), std::string::npos) << field;
  }
  EXPECT_NE(
    display.find("class matched_presentation_cache_t {"),
    std::string::npos
  );
  const auto cache_begin = display.find("class matched_presentation_cache_t {");
  const auto cache_end = display.find("struct matched_frame_attribution_t: host_sbs_region_attribution_t {", cache_begin);
  ASSERT_NE(cache_end, std::string::npos);
  const auto cache_body = display.substr(cache_begin, cache_end - cache_begin);
  for (const auto *operation : {
         "void invalidate() noexcept",
         "void reset() noexcept",
         "void publish(",
         "bool has_fresh_pixels() const noexcept",
         "source_age(",
         "bool route_matches(",
         "presentation_authority_.permits_packed_repeat(",
         "bool has_positioned_subtitles() const noexcept",
         "private:",
       }) {
    EXPECT_NE(cache_body.find(operation), std::string::npos) << operation;
  }
  EXPECT_NE(cache_body.find("std::chrono::steady_clock::duration::max()"),
            std::string::npos);
  EXPECT_NE(cache_body.find("presentation_clock_.invalidate()"), std::string::npos);
  EXPECT_NE(cache_body.find("presentation_clock_.reset()"), std::string::npos);
  EXPECT_NE(cache_body.find("observe_current_source(current_source_timestamp, current_source_observed_at)"),
            std::string::npos);
  EXPECT_NE(cache_body.find("presentation_clock_.hold_age(source_age(now), source_timestamp_, source, now)"),
            std::string::npos);
  const auto display_sources = read_display_vram_sources();
  for (const auto *private_access : {
         "matched_presentation_cache.valid_",
         "matched_presentation_cache.source_at_",
         "matched_presentation_cache.input_region_",
         "matched_presentation_cache.color_space_",
       }) {
    EXPECT_EQ(display_sources.find(private_access), std::string::npos) << private_access;
  }
  EXPECT_NE(
    display.find("matched_presentation_cache.source_age(repeat_now)"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("matched_presentation_cache.source_matches(current_source_timestamp)"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("matched_presentation_cache.has_fresh_pixels()"),
    std::string::npos
  );
  EXPECT_NE(body.find("matched_presentation_cache.publish("), std::string::npos);
  // The cadence line's text is tested as behaviour in test_host_sbs_cadence_stats.cpp. Here:
  // the converter still writes it after the repeat selection.
  EXPECT_NE(display.find("BOOST_LOG(info) << matched_stats;", selection), std::string::npos);
  const auto continuity_exhausted = display.find(
    "Host SBS packed presentation continuity exhausted after ",
    selection
  );
  ASSERT_NE(continuity_exhausted, std::string::npos);
  const auto continuity_log = display.rfind("BOOST_LOG(", continuity_exhausted);
  ASSERT_NE(continuity_log, std::string::npos);
  EXPECT_EQ(
    display.substr(continuity_log, continuity_exhausted - continuity_log).find(
      "BOOST_LOG(error)"
    ),
    0u
  );
}

TEST(DirectxShaderSourceTest, AdaptiveReuseUsesExactCurrentPublicationAndActualDepthOwner) {
  const auto display = read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  ASSERT_FALSE(display.empty());
  const auto receipt_poll = display.find("depth_estimator->poll_publication_receipts()");
  const auto receipt_consume = display.find("consume_publications(false);", receipt_poll);
  const auto early_poll = display.find("auto polled = poll_pending_depth(&*prior_poll_plan,", receipt_consume);
  const auto admission = display.find("const bool cached_geometry_render_allowed =", early_poll);
  const auto matched_source = display.find("prepare_matched_frame(", admission);
  const auto source_prepared = display.find("if (matched_source_prepared)", matched_source);
  const auto request = display.find("models::make_gpu_adaptive_request(", source_prepared);
  const auto late_poll = display.find("consume_publications(true);", source_prepared);
  const auto candidate = display.find("gpu_undecided_candidate_matches(", source_prepared);
  const auto enqueue = display.find("auto submitted = depth_estimator->estimate_depth(", request);
  ASSERT_NE(receipt_poll, std::string::npos);
  ASSERT_NE(receipt_consume, std::string::npos);
  ASSERT_NE(early_poll, std::string::npos);
  ASSERT_NE(admission, std::string::npos);
  ASSERT_NE(matched_source, std::string::npos);
  ASSERT_NE(source_prepared, std::string::npos);
  ASSERT_NE(request, std::string::npos);
  ASSERT_NE(late_poll, std::string::npos);
  ASSERT_NE(candidate, std::string::npos);
  ASSERT_NE(enqueue, std::string::npos);
  EXPECT_LT(receipt_consume, early_poll);  // Drain before normalization can replace borrowed fields.
  EXPECT_LT(early_poll, admission);
  EXPECT_LT(matched_source, source_prepared);  // Secure the source and recheck authority first.
  EXPECT_LT(source_prepared, late_poll);
  EXPECT_LT(late_poll, candidate);
  EXPECT_LT(candidate, request);
  const auto receipt_body = display.substr(receipt_poll, early_poll - receipt_poll);
  EXPECT_NE(receipt_body.find("publications.current_publication"), std::string::npos);
  EXPECT_NE(receipt_body.find("publication_is_current(receipt.expected)"), std::string::npos);
  EXPECT_NE(receipt_body.find("matches_publication("), std::string::npos);
  EXPECT_NE(receipt_body.find("receipt, latest_v2_lineage.estimate().publication"), std::string::npos);
  EXPECT_EQ(receipt_body.find("sleep"), std::string::npos);
  EXPECT_EQ(receipt_body.find("Flush("), std::string::npos);
  const auto authorization = display.substr(source_prepared, enqueue - source_prepared);
  EXPECT_NE(authorization.find("gpu_undecided_candidate_matches("), std::string::npos);
  EXPECT_NE(authorization.find("models::depth_optional_work_allows_gpu_undecided("), std::string::npos);
  EXPECT_NE(authorization.find("!inference_pending &&"), std::string::npos);
  EXPECT_NE(authorization.find("publication_is_current(latest_v2_lineage.estimate().publication)"), std::string::npos);
  // Only a pad edit of the same paused picture, or text that its game's helper
  // reported after it, may compare the identical endpoint. Changed content must
  // advance within the same DDup history.
  EXPECT_NE(authorization.find("pad_edit || source_admission.text_changed"), std::string::npos);
  // The converter asks for that report before the frame takes its text, and counts it as this
  // frame's only once the frame was submitted.
  const auto report_asked = display.find(".text_changed = text_game_text.uses_host_depth() && text_game_text.text_changed(),");
  EXPECT_NE(display.find("text_game_text.give_text(", report_asked), std::string::npos);
  const auto submitted = display.find("if (depth_transaction_enqueued) {", enqueue);
  ASSERT_NE(submitted, std::string::npos);
  EXPECT_LT(display.find("text_game_text.note_text_submitted();", submitted), display.find('}', submitted));
  EXPECT_NE(display.find("candidate.inference_ddup_damage->history != baseline.inference_ddup_damage->history"), std::string::npos);
  EXPECT_NE(display.find("baseline.inference_ddup_damage->token == 0u"), std::string::npos);
  const auto paused = display.find("if (candidate.inference_content_timestamp == baseline.inference_content_timestamp) {");
  ASSERT_NE(paused, std::string::npos);
  const auto paused_end = display.find('}', paused);
  ASSERT_NE(paused_end, std::string::npos);
  EXPECT_LT(display.find("return paused_picture_due && candidate.inference_ddup_damage->token == baseline.inference_ddup_damage->token;", paused), paused_end);
  EXPECT_NE(display.find("return candidate.inference_ddup_damage->token > baseline.inference_ddup_damage->token &&", paused_end), std::string::npos);
  EXPECT_NE(display.find("damage_region(baseline.depth_input_region)"), std::string::npos);
  EXPECT_NE(display.find("detail::has_complete_ddup_damage_between(baseline.inference_ddup_damage, candidate.inference_ddup_damage)"), std::string::npos);
  EXPECT_NE(display.find("latest_v2_lineage.receipt ? &*latest_v2_lineage.receipt : nullptr"), std::string::npos);
  EXPECT_NE(display.find("models::classify_gpu_adaptive_submission("), std::string::npos);
  const auto exact_completion = display.find("const bool completed_current_route_matches =");
  const auto exact_completion_end = display.find("const auto completed_source_action =", exact_completion);
  ASSERT_NE(exact_completion, std::string::npos);
  ASSERT_NE(exact_completion_end, std::string::npos);
  EXPECT_EQ(display.substr(exact_completion, exact_completion_end - exact_completion)
              .find("gpu_publication_has_exact_analysis"), std::string::npos);
  // The exact retained WGC image has no DDup content clock. Its completed-source policy must
  // receive the complete lifecycle admission state, independently of DDup cache eligibility.
  EXPECT_NE(display.find("source_admission.ddup_reuse_allowed(current_content_timestamp)"), std::string::npos);
  const auto source_action_end = display.find("const bool current_source_already_completed", exact_completion_end);
  ASSERT_NE(source_action_end, std::string::npos);
  const auto source_action = display.substr(exact_completion_end, source_action_end - exact_completion_end);
  EXPECT_NE(source_action.find("current_source_timestamp,\n            source_admission,"), std::string::npos);
  // DDup packed-redelivery proof still rejects missing/regressed damage identity.
  EXPECT_NE(source_action.find("current_ddup_damage && latest_v2_lineage.attribution.inference_ddup_damage"), std::string::npos);
  EXPECT_NE(source_action.find("current_ddup_damage->token == latest_v2_lineage.attribution.inference_ddup_damage->token"), std::string::npos);

  // Packed or current-color reuse cannot mint a new publication or rename the real depth owner.
  const auto redelivery = display.find("if (current_source_already_completed)", admission);
  const auto redelivery_end = display.find("else if (retained_source_pending)", redelivery);
  ASSERT_NE(redelivery, std::string::npos);
  ASSERT_NE(redelivery_end, std::string::npos);
  const auto redelivery_body = display.substr(redelivery, redelivery_end - redelivery);
  EXPECT_EQ(redelivery_body.find("estimate_depth("), std::string::npos);
  EXPECT_EQ(redelivery_body.find("latest_v2_lineage"), std::string::npos);
  EXPECT_EQ(redelivery_body.find("adaptive_refresh_policy"), std::string::npos);
  const auto unchanged = display.find("unchanged_content_submission_suppressed = true;", admission);
  const auto unchanged_end = display.find("matched_candidate_slot = available_matched_slot(", unchanged);
  ASSERT_NE(unchanged, std::string::npos);
  ASSERT_NE(unchanged_end, std::string::npos);
  const auto unchanged_body = display.substr(unchanged, unchanged_end - unchanged);
  EXPECT_EQ(unchanged_body.find("estimate_depth("), std::string::npos);
  EXPECT_EQ(unchanged_body.find("adaptive_refresh_policy"), std::string::npos);
  const auto retain = display.find("const auto retain_completed_lineage =");
  const auto retain_end = display.find("// Consume a completed publication", retain);
  ASSERT_NE(retain, std::string::npos);
  ASSERT_NE(retain_end, std::string::npos);
  EXPECT_NE(display.substr(retain, retain_end - retain).find("render_handoff != &handoff"), std::string::npos);
  EXPECT_EQ(
    read_display_vram_sources().find("latest_v2_lineage.estimate().gpu_undecided_completion = false"),
    std::string::npos
  );

  // Current publication authentication is repeated after any completion that could overwrite it.
  const auto post_cache = display.find("const bool post_completion_cache_gate_open =");
  ASSERT_NE(post_cache, std::string::npos);
  EXPECT_NE(display.substr(post_cache, 170u).find("latest_v2_lineage.known_depth()"), std::string::npos);
  const auto route = display.find("bool latest_v2_lineage_route_matches_current(");
  const auto route_end = display.find("bool retain_latest_v2_lineage(", route);
  ASSERT_NE(route, std::string::npos);
  ASSERT_NE(route_end, std::string::npos);
  EXPECT_NE(display.substr(route, route_end - route).find("publication_is_current("), std::string::npos);
  const auto needs_poll = display.find("bool needs_conversion_poll() const");
  const auto needs_poll_end = display.find("rendered_content_timestamp() const", needs_poll);
  ASSERT_NE(needs_poll, std::string::npos);
  ASSERT_NE(needs_poll_end, std::string::npos);
  const auto needs_poll_body = display.substr(needs_poll, needs_poll_end - needs_poll);
  EXPECT_NE(needs_poll_body.find("work.needs_service("), std::string::npos);
  EXPECT_EQ(needs_poll_body.find("exact_content_refresh"), std::string::npos);
  EXPECT_EQ(needs_poll_body.find("receipt"), std::string::npos);
  EXPECT_NE(needs_poll_body.find("depth_estimator->poll_gpu_completion()"), std::string::npos);
  EXPECT_EQ(needs_poll_body.find("diagnostics_enabled"), std::string::npos);
}


TEST(DirectxShaderSourceTest, HostSbsRejectsRotationAndUsesMatchedV2Frames) {
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  const auto live_shader = read_source_file(
    SUNSHINE_SOURCE_DIR
    "/src_assets/windows/assets/shaders/directx/include/sbs_reprojection_v2_common.hlsl"
  );
  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(live_shader.empty());
  EXPECT_NE(
    display.find("display->display_rotation != DXGI_MODE_ROTATION_IDENTITY"),
    std::string::npos
  );
  EXPECT_NE(display.find("completed_slot->attribution.frame_id == completed_frame_id"), std::string::npos);
  EXPECT_NE(display.find("render_handoff->authenticate_structure()"), std::string::npos);
  const auto live_selection = display.find("const bool v2_live_warp_selected =");
  ASSERT_NE(live_selection, std::string::npos);
  EXPECT_NE(display.find("est.v2_base_final_parallax && est.v2_state;", live_selection), std::string::npos);
  EXPECT_NE(
    live_shader.find("return SourceColor.Sample(LinearSampler, sample_uv);"),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, LocalRgbPresentationPreservesTheTransferContract) {
  const std::string shader_dir =
    SUNSHINE_SOURCE_DIR "/src_assets/windows/assets/shaders/directx/";
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");
  const auto srgb_to_linear =
    read_source_file(shader_dir + "rgb_present_srgb_to_linear_ps.hlsl");

  ASSERT_FALSE(display.empty());
  ASSERT_FALSE(srgb_to_linear.empty());

  // CopyResource is valid only when both the storage layout and the transfer contract match.
  // A BGRA/sRGB source can otherwise look layout-compatible with an FP16 intermediate while the
  // local HDR swapchain interprets its code values as linear light.
  EXPECT_NE(
    display.find("input_is_linear == rgb->linear"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("rgb_present_srgb_to_linear_ps.get()"),
    std::string::npos
  );
  EXPECT_NE(
    srgb_to_linear.find("RemoveSRGBCurve(source.rgb) * source_sdr_white_scrgb"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("sdr_white_nits / 80.0f"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("PSSetConstantBuffers(1, 1, &sdr_white)"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("copy_rgb(final_sbs_texture, final_sbs_is_linear)"),
    std::string::npos
  );
  EXPECT_NE(
    display.find("copy_rgb(img_ctx->encoder_texture.get(), input_is_linear)"),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, TextMaskResolveConstantsNameOnlyTheFieldTheFinalizerCompares) {
  const auto estimator = read_video_depth_estimator_sources();
  ASSERT_FALSE(estimator.empty());
  EXPECT_NE(
    estimator.find("using text_mask_resolve_constants_t = std::array<std::uint32_t, 8u>"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("static_assert(sizeof(text_mask_resolve_constants_t) == 32u)"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("ensure_subtitle_constant_buffer(sizeof(text_mask_resolve_constants_t), text_mask_resolve_cbuffer)"),
    std::string::npos
  );

  const auto function = estimator.find("bool update_pending_text_mask_constants()");
  const auto initializer = estimator.find(
    "const text_mask_resolve_constants_t constants {", function
  );
  const auto initializer_end = estimator.find("};", initializer);
  ASSERT_NE(function, std::string::npos);
  ASSERT_NE(initializer, std::string::npos);
  ASSERT_NE(initializer_end, std::string::npos);
  const auto layout = estimator.substr(initializer, initializer_end - initializer);
  // The field's extent, two zero words, and the picture's cells in it: what the finalizer
  // compares with the depth history's own field. No frame, clock or row interval is in it.
  std::size_t cursor = 0u;
  for (const auto *word : {
         "static_cast<std::uint32_t>(target_w)",
         "static_cast<std::uint32_t>(target_h)",
         "0u,", "0u,",
         "tensor_content->left", "tensor_content->top",
         "tensor_content->right", "tensor_content->bottom",
       }) {
    cursor = layout.find(word, cursor);
    ASSERT_NE(cursor, std::string::npos) << word;
    cursor += std::char_traits<char>::length(word);
  }
  for (const auto *absent : {"frame_id", "analysis_generation", "observation_timestamp_us", "input_domain_reset", "roi", "crop_height"}) {
    EXPECT_EQ(layout.find(absent), std::string::npos) << absent;
  }
  // A subtitle publication is finalized only with these constants written.
  EXPECT_NE(
    estimator.find("!update_pending_text_mask_constants()"),
    std::string::npos
  );
  const auto normalize = estimator.find("bool normalize_depth_output(");
  ASSERT_NE(normalize, std::string::npos);
  EXPECT_NE(
    estimator.find("!dispatch_near_identical_finalizer()", normalize),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, FusedDepthMapperUsesResolvedReferenceGridGradients) {
  const std::string shader_dir =
    SUNSHINE_SOURCE_DIR "/src_assets/windows/assets/shaders/directx/";
  const auto mapper = read_source_file(shader_dir + "buffer_to_tex_cs.hlsl");
  const auto constants = read_source_file(shader_dir + "include/depth_constants.hlsl");

  ASSERT_FALSE(mapper.empty());
  ASSERT_FALSE(constants.empty());
  EXPECT_NE(
    constants.find("#define DEPTH_GRADIENT_REFERENCE_SHORT_SIDE 434.0f"),
    std::string::npos
  );
  EXPECT_NE(
    constants.find(
      "return (float)min(content.z - content.x, content.w - content.y) /"
    ),
    std::string::npos
  );
  EXPECT_NE(
    mapper.find("reference_gradient = gradient * DepthReferenceTexelScale()"),
    std::string::npos
  );
  EXPECT_NE(
    mapper.find("reference_gradient >= ema_edge_gradient"),
    std::string::npos
  );
  const auto change_rejection = mapper.find(
    "if (!(change >= ema_edge_change))"
  );
  const auto exclusion_stencil = mapper.find("TensorAnalysisCellAdmitted(uint2(neighbor)");
  const auto depth_stencil = mapper.find("float gradient = 0.0f");
  ASSERT_NE(change_rejection, std::string::npos);
  ASSERT_NE(exclusion_stencil, std::string::npos);
  ASSERT_NE(depth_stencil, std::string::npos);
  EXPECT_LT(change_rejection, exclusion_stencil);
  EXPECT_LT(change_rejection, depth_stencil);
  EXPECT_NE(
    mapper.find("float change = abs(current - previous)"),
    std::string::npos
  );
  EXPECT_NE(
    mapper.find(
      "IsMovingEdge(int2(sample_position), mapped, previous, mm,"
    ),
    std::string::npos
  );
  EXPECT_NE(
    mapper.find("RWTexture2D<uint>         MotionMask : register(u1)"),
    std::string::npos
  );
  EXPECT_NE(
    mapper.find("OutputTexture[DTid.xy] = moving ?"),
    std::string::npos
  );
}

TEST(DirectxShaderSourceTest, FusedDepthMapperSpecializesSyntheticPadding) {
  const std::string shader_dir =
    SUNSHINE_SOURCE_DIR "/src_assets/windows/assets/shaders/directx/";
  const auto mapper = read_source_file(shader_dir + "buffer_to_tex_cs.hlsl");

  ASSERT_FALSE(mapper.empty());
  EXPECT_NE(mapper.find("void pad_main"), std::string::npos);
  EXPECT_NE(
    mapper.find("OutputTexture[TensorAnalysisClampCell(DTid.xy, use_domain, domain_rectangle)]"),
    std::string::npos
  );
  EXPECT_NE(mapper.find("MotionMask[DTid.xy] = 0u"), std::string::npos);
}

TEST(DirectxShaderSourceTest, HostTelemetrySharesPublicationReadbackWithTheDepthHealthState) {
  const std::string shader_dir =
    SUNSHINE_SOURCE_DIR "/src_assets/windows/assets/shaders/directx/";
  const auto minmax = read_source_file(shader_dir + "include/depth_minmax_ema_common.hlsl");
  const auto estimator = read_video_depth_estimator_sources();
  const auto receipt_decoder =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/host_sbs/gpu_completion_receipt.h");
  const auto display =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/display_vram.cpp");

  ASSERT_FALSE(minmax.empty());
  ASSERT_FALSE(estimator.empty());
  ASSERT_FALSE(receipt_decoder.empty());
  ASSERT_FALSE(display.empty());

  // The transport is a fixed 8-word tagged state whose only GPU producer is the min/max
  // health pass; renderer geometry is carried by the separate V2 state contract.
  EXPECT_EQ(sbs_adaptive_state::word_count, 8u);
  EXPECT_NE(
    receipt_decoder.find("sbs_adaptive_state::word_count"),
    std::string::npos
  );
  EXPECT_NE(
    receipt_decoder.find("sbs_adaptive_state::initial_words"),
    std::string::npos
  );
  for (const auto *health_vector : {
         "DepthHealthState[SBS_STATE_VECTOR_EMPTY_RAW_COUNT]",
         "DepthHealthState[SBS_STATE_VECTOR_VALID_DEPTH_FRACTION]",
       }) {
    EXPECT_NE(minmax.find(health_vector), std::string::npos);
  }

  // Health diagnostics use the production publication transport; no second staging/query ring
  // or caller-supplied frame label can race the resources captured by that publication.
  EXPECT_NE(estimator.find("decode_telemetry_words("), std::string::npos);
  const auto cached_health = estimator.find("latest_depth_telemetry() const");
  ASSERT_NE(cached_health, std::string::npos);
  const auto cached_health_end = estimator.find("\n  }", cached_health);
  ASSERT_NE(cached_health_end, std::string::npos);
  const auto health_body = estimator.substr(cached_health, cached_health_end - cached_health);
  for (const auto *gpu_operation : {"GetData(", "Map(", "CopyResource(", "Flush(", "sleep_for"}) {
    EXPECT_EQ(health_body.find(gpu_operation), std::string::npos);
  }

  const auto publish_begin = display.find("void publish_sbs_telemetry_after_output()");
  const auto publish_end = display.find("\n    }\n", publish_begin);
  ASSERT_NE(publish_begin, std::string::npos);
  ASSERT_NE(publish_end, std::string::npos);
  const auto publish = display.substr(publish_begin, publish_end - publish_begin);
  // The converter keeps the order of the gates; what each gate and the publication do is the
  // publisher's (tests/unit/platform/test_host_sbs_telemetry_publisher.cpp).
  const auto enabled_gate = publish.find("!sbs_telemetry.subscribed()");
  const auto cadence_gate = publish.find("!sbs_telemetry.attempt_due(std::chrono::steady_clock::now())");
  const auto producer_gate = publish.find("if (!producer_active)");
  const auto producer_failure = publish.find("sbs_telemetry.publish_inactive_producer(context);", producer_gate);
  const auto producer_return = publish.find("return;", producer_failure);
  const auto read_health = publish.find(
    "sbs_telemetry.publish_producer_result(depth_estimator->latest_depth_telemetry(), context);"
  );
  ASSERT_NE(enabled_gate, std::string::npos);
  ASSERT_NE(cadence_gate, std::string::npos);
  ASSERT_NE(producer_gate, std::string::npos);
  ASSERT_NE(producer_failure, std::string::npos);
  ASSERT_NE(producer_return, std::string::npos);
  ASSERT_NE(read_health, std::string::npos);
  EXPECT_LT(enabled_gate, cadence_gate);
  EXPECT_LT(cadence_gate, producer_gate);
  EXPECT_LT(producer_gate, producer_failure);
  EXPECT_LT(producer_failure, producer_return);
  EXPECT_LT(producer_return, read_health);
  EXPECT_EQ(publish.find("sampled_frame_id ="), std::string::npos);
  EXPECT_EQ(publish.find("poll_publication_receipts("), std::string::npos);
  EXPECT_EQ(publish.find("CopyResource("), std::string::npos);
  const auto publisher =
    read_source_file(SUNSHINE_SOURCE_DIR "/src/platform/windows/host_sbs_telemetry_publisher.h");
  ASSERT_FALSE(publisher.empty());
  for (const auto *gpu_operation : {"GetData(", "Map(", "CopyResource(", "Flush(", "sleep_for", "poll_publication_receipts("}) {
    EXPECT_EQ(publisher.find(gpu_operation), std::string::npos) << gpu_operation;
  }
  const auto output_end = display.find("sbs_gpu_timers.end(device_ctx.get(), gpu_timer);");
  const auto telemetry_publish = display.find("publish_sbs_telemetry_after_output();", output_end);
  ASSERT_NE(output_end, std::string::npos);
  ASSERT_NE(telemetry_publish, std::string::npos);
  EXPECT_LT(output_end, telemetry_publish);

  // The shipped V2 renderer has no legacy subject, edge-risk, range, or anchor authority. Keep
  // those payload slots invalid instead of publishing stale bridge diagnostics as rendered state.
  // The renderer never sets a reserved valid or runtime wire bit.
  const auto display_sources = read_display_vram_sources();
  for (const auto *reserved_bits : {
         "sbs_telemetry_valid_field::reserved",
         "sbs_telemetry_runtime_flag::reserved",
       }) {
    EXPECT_EQ(display_sources.find(reserved_bits), std::string::npos) << reserved_bits;
  }
}
