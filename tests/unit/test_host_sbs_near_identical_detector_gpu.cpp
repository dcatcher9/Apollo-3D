#include <gtest/gtest.h>

#include <src/cuda_conditional_graph.h>
#include <src/host_sbs_shader_cache.h>
#include <src/prod_zipdepth_convex2x.h>
#include <src/video_depth_estimator.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

TEST(HostSbsNearIdenticalPolicyTest, RawDecisionLayoutMatchesCudaBridge) {
  EXPECT_EQ(models::near_identical_gpu_decision_byte_count, 256u);
  EXPECT_EQ(models::near_identical_gpu_decision_record_byte_offset, 0u);
  EXPECT_EQ(models::near_identical_gpu_request_record_byte_offset, 32u);
  EXPECT_EQ(models::near_identical_gpu_decision_record_byte_offset % 16u, 0u);
  EXPECT_EQ(models::near_identical_gpu_request_record_byte_offset % 16u, 0u);
  EXPECT_EQ(models::near_identical_gpu_infer_reduce_byte_offset, 64u);
  EXPECT_EQ(models::near_identical_gpu_infer_one_byte_offset, 80u);
  EXPECT_EQ(models::near_identical_gpu_infer_grid16_byte_offset, 96u);
  EXPECT_EQ(models::near_identical_gpu_infer_columns_byte_offset, 128u);
  EXPECT_EQ(models::near_identical_gpu_infer_rows_byte_offset, 144u);
  EXPECT_EQ(models::near_identical_gpu_reuse_grid16_byte_offset, 160u);
  EXPECT_EQ(models::near_identical_gpu_reserved_byte_offset, 176u);
  EXPECT_EQ(models::near_identical_gpu_reserved_word_count, 8u);
  EXPECT_EQ(models::near_identical_gpu_optional_one_byte_offset, 208u);
  EXPECT_EQ(models::near_identical_gpu_infer_without_optional_one_byte_offset, 224u);
  EXPECT_EQ(models::near_identical_gpu_subtitle_record_one_byte_offset, 224u);
  EXPECT_EQ(models::near_identical_gpu_observation_one_byte_offset, 240u);
  EXPECT_EQ(models::near_identical_proposal_magic, 0x504F5250u);
  EXPECT_EQ(models::near_identical_request_magic, 0x54535152u);
  EXPECT_EQ(models::near_identical_receipt_magic, 0x47524243u);
  EXPECT_EQ(models::near_identical_history_owner_contract_tag, 0x3142484Eu);
  EXPECT_EQ(models::near_identical_history_owner_contract_schema, 2u);
  EXPECT_EQ(models::near_identical_history_owner_word_count, 10u);
  EXPECT_EQ(models::near_identical_work_optional_text_mask, 1u);
  EXPECT_EQ(models::near_identical_work_subtitle_observation, 2u);
}

TEST(HostSbsNearIdenticalPolicyTest, SoleFusedPreprocessIsMandatoryAndNoComparatorRemains) {
  namespace shader_cache = models::host_sbs_shader_cache;
  const auto read = [](const std::string &path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string {
      std::istreambuf_iterator<char> {stream},
      std::istreambuf_iterator<char> {}
    };
  };
  auto estimator = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/video_depth_estimator.cpp"
  );
  const auto cache = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/host_sbs_shader_cache.cpp"
  );
  const auto cache_header = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/generated/host_sbs_shader_manifest.h"
  );
  const auto detector = read(
    std::string {SUNSHINE_SHADERS_DIR} +
    "/host_sbs_near_identical_detector_cs.hlsl"
  );
  const auto preprocess = read(
    std::string {SUNSHINE_SHADERS_DIR} + "/rgb_to_nchw_cs.hlsl"
  );
  const auto fused = read(
    std::string {SUNSHINE_SHADERS_DIR} +
    "/rgb_to_nchw_near_identical_cs.hlsl"
  );
  ASSERT_FALSE(estimator.empty());
  ASSERT_FALSE(cache.empty());
  ASSERT_FALSE(cache_header.empty());
  ASSERT_FALSE(detector.empty());
  ASSERT_FALSE(preprocess.empty());
  ASSERT_FALSE(fused.empty());
  estimator.erase(
    std::remove(estimator.begin(), estimator.end(), '\r'),
    estimator.end()
  );

  const auto producer_loop = estimator.find(
    "for (std::size_t index = 0; index < producer_shader_outputs.size(); ++index)"
  );
  const auto producer_end = estimator.find(
    "parallax_v2_shader_provenance =", producer_loop
  );
  ASSERT_NE(producer_loop, std::string::npos);
  ASSERT_NE(producer_end, std::string::npos);
  const auto producer_body = estimator.substr(
    producer_loop, producer_end - producer_loop
  );
  ASSERT_NE(estimator.find(
    "const std::array producer_shader_outputs {\n"
    "        std::addressof(near_identical_fused_preprocess_cs),\n"
    "        std::addressof(near_identical_tiled_preprocess_cs),"
  ), std::string::npos);
  const auto mandatory_assignment = producer_body.find(
    "producer_shaders_ok = !output || create_shader"
  );
  ASSERT_NE(mandatory_assignment, std::string::npos);
  const auto optional_tiled = producer_body.find("output == std::addressof(near_identical_tiled_preprocess_cs)");
  ASSERT_NE(optional_tiled, std::string::npos);
  EXPECT_LT(optional_tiled, mandatory_assignment);
  EXPECT_EQ(producer_body.find("near_identical_fused_preprocess_cs.Reset()"), std::string::npos);
  EXPECT_EQ(producer_body.find("Optional Host SBS fused preprocess"), std::string::npos);
  EXPECT_EQ(cache.find("prewarm_producer_set"), std::string::npos);
  const auto &startup_producer = shader_cache::production_prewarm_sets.front();
  EXPECT_EQ(startup_producer.specs.data(), shader_cache::parallax_v2_producer_specs.data());
  EXPECT_EQ(startup_producer.specs.size(), shader_cache::parallax_v2_producer_specs.size());
  EXPECT_EQ(startup_producer.closure, shader_cache::parallax_v2_producer_source_closure_sha256);

  const auto route_begin = estimator.find("const bool gpu_undecided_host_candidate =");
  const auto route_end = estimator.find(
    "auto accepted_submission_class =", route_begin
  );
  ASSERT_NE(route_begin, std::string::npos);
  ASSERT_NE(route_end, std::string::npos);
  const auto route = estimator.substr(route_begin, route_end - route_begin);
  EXPECT_EQ(route.find("near_identical_fused_preprocess_cs"), std::string::npos)
    << "mandatory producer availability must not silently change a root to force-infer";
  EXPECT_NE(
    estimator.find(
      "context->CSSetShader(preprocess_shader, nullptr, 0u)"
    ),
    std::string::npos
  );
  EXPECT_NE(estimator.find("const bool use_source_tile = near_identical_tiled_preprocess_cs &&"), std::string::npos);
  EXPECT_NE(estimator.find("near_identical_tiled_preprocess_cs.Get() : near_identical_fused_preprocess_cs.Get()"), std::string::npos);
  EXPECT_NE(fused.find("void fused_tiled_main("), std::string::npos);
  EXPECT_NE(fused.find("void fused_domain_main("), std::string::npos);
  EXPECT_NE(fused.find("void fused_tiled_domain_main("), std::string::npos);
  EXPECT_EQ(shader_cache::host_sbs_near_identical_fused_preprocess.entrypoint, "fused_domain_main");
  EXPECT_EQ(shader_cache::host_sbs_near_identical_tiled_preprocess.entrypoint, "fused_tiled_domain_main");
  EXPECT_NE(
    estimator.find(
      "gpu_undecided_host_candidate ?\n          fused_preprocess_compare_cbuffer.Get() :\n"
      "          fused_preprocess_force_cbuffer.Get()"
    ),
    std::string::npos
  );
  EXPECT_NE(estimator.find("tensor_previous_input_srv.Get(),"), std::string::npos);
  EXPECT_NE(estimator.find("near_identical_tile.uav.Get(),"), std::string::npos);
  EXPECT_NE(
    estimator.find("dispatch_near_identical_detector()", route_end),
    std::string::npos
  );
  EXPECT_EQ(cache_header.find("host_sbs_near_identical_compare"), std::string::npos);
  EXPECT_EQ(detector.find("CurrentModelInput"), std::string::npos);
  EXPECT_EQ(preprocess.find("void pad_main"), std::string::npos);
  EXPECT_NE(fused.find("NearIdenticalEvidenceEnabled"), std::string::npos);
  EXPECT_NE(fused.find("disabled_evidence.admitted = 0u"), std::string::npos);
}

TEST(HostSbsNearIdenticalPolicyTest, D3dResourcesUseTypedBundlesWithoutChangingCudaRetention) {
  std::ifstream stream(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/video_depth_estimator.cpp",
    std::ios::binary
  );
  std::string estimator {
    std::istreambuf_iterator<char> {stream},
    std::istreambuf_iterator<char> {}
  };
  ASSERT_FALSE(estimator.empty());
  estimator.erase(
    std::remove(estimator.begin(), estimator.end(), '\r'),
    estimator.end()
  );

  const auto bundle_begin = estimator.find("struct d3d_buffer_views_t");
  const auto bundle_end = estimator.find("struct d3d_texture_views_t", bundle_begin);
  ASSERT_NE(bundle_begin, std::string::npos);
  ASSERT_NE(bundle_end, std::string::npos);
  const auto buffer_bundle = estimator.substr(bundle_begin, bundle_end - bundle_begin);
  EXPECT_NE(buffer_bundle.find("near_identical_tile"), std::string::npos);
  EXPECT_NE(buffer_bundle.find("near_identical_history_owner"), std::string::npos);
  EXPECT_NE(
    estimator.find("struct near_identical_transaction_resources_t : d3d_buffer_views_t"),
    std::string::npos
  );
  EXPECT_NE(estimator.find("} near_identical_transaction;"), std::string::npos);
  EXPECT_NE(
    estimator.find("CUgraphicsResource cuda_near_identical_decision_res = nullptr;"),
    std::string::npos
  );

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
  EXPECT_EQ(retention.find("near_identical_transaction.dispatch.Detach()"), std::string::npos);
  EXPECT_EQ(retention.find("near_identical_transaction.srv.Detach()"), std::string::npos);
}

TEST(HostSbsNearIdenticalPolicyTest, CompositeRuntimeUsesSingleHighTensorBoundary) {
  std::ifstream stream(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/video_depth_estimator.cpp",
    std::ios::binary
  );
  std::string estimator {
    std::istreambuf_iterator<char> {stream},
    std::istreambuf_iterator<char> {}
  };
  std::ifstream detector_stream(
    std::string {SUNSHINE_SHADERS_DIR} +
      "/host_sbs_near_identical_detector_cs.hlsl",
    std::ios::binary
  );
  const std::string detector {
    std::istreambuf_iterator<char> {detector_stream},
    std::istreambuf_iterator<char> {}
  };
  std::ifstream pool_stream(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/tensorrt_engine_pool.cpp",
    std::ios::binary
  );
  std::string pool {
    std::istreambuf_iterator<char> {pool_stream},
    std::istreambuf_iterator<char> {}
  };
  ASSERT_FALSE(estimator.empty());
  ASSERT_FALSE(detector.empty());
  ASSERT_FALSE(pool.empty());
  estimator.erase(
    std::remove(estimator.begin(), estimator.end(), '\r'),
    estimator.end()
  );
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
  EXPECT_EQ(resolver.find("legacy"), std::string::npos)
    << "the required fused asset must not retain a DAV2 fallback";

  EXPECT_NE(estimator.find("field_w = target_w;"), std::string::npos);
  EXPECT_NE(estimator.find("field_h = target_h;"), std::string::npos);
  EXPECT_NE(
    estimator.find("field_w != target_w || field_h != target_h"),
    std::string::npos
  );
  EXPECT_NE(
    detector.find(
      "NearIdenticalTileInput.GetDimensions(tile_buffer_count, tile_buffer_stride)"
    ),
    std::string::npos
  );
  EXPECT_NE(
    detector.find("tile_buffer_count == expected_tile_count"),
    std::string::npos
  );
  EXPECT_NE(
    detector.find("tile_buffer_stride == 4u * 4u"),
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

  const auto interop_begin = estimator.find("std::array<CUgraphicsResource, 5> interop_resources");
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

  EXPECT_NE(estimator.find("r.raw_model_depth = tensor_out_srv;"), std::string::npos);
  EXPECT_NE(
    estimator.find(".raw_depth = tensor_out_srv.Get(),"),
    std::string::npos
  );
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
  const auto estimator = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/video_depth_estimator.cpp"
  );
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

TEST(HostSbsNearIdenticalPolicyTest, ProducerOutputsMatchCanonicalShaderOrder) {
  const auto read = [](const std::string &path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string {
      std::istreambuf_iterator<char> {stream},
      std::istreambuf_iterator<char> {}
    };
  };
  auto cache_header = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/generated/host_sbs_shader_manifest.h"
  );
  auto estimator = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/video_depth_estimator.cpp"
  );
  ASSERT_FALSE(cache_header.empty());
  ASSERT_FALSE(estimator.empty());
  cache_header.erase(
    std::remove(cache_header.begin(), cache_header.end(), '\r'),
    cache_header.end()
  );
  estimator.erase(
    std::remove(estimator.begin(), estimator.end(), '\r'),
    estimator.end()
  );

  const auto specs_begin = cache_header.find(
    "inline constexpr std::array parallax_v2_producer_specs {"
  );
  const auto specs_end = cache_header.find("\n  };", specs_begin);
  const auto outputs_begin = estimator.find(
    "const std::array producer_shader_outputs {"
  );
  const auto outputs_end = estimator.find("\n      };", outputs_begin);
  ASSERT_NE(specs_begin, std::string::npos);
  ASSERT_NE(specs_end, std::string::npos);
  ASSERT_NE(outputs_begin, std::string::npos);
  ASSERT_NE(outputs_end, std::string::npos);
  const auto specs = cache_header.substr(specs_begin, specs_end - specs_begin);
  const auto outputs = estimator.substr(outputs_begin, outputs_end - outputs_begin);

  const std::array expected_bindings {
    std::pair {std::string_view {"host_sbs_near_identical_fused_preprocess"},
               std::string_view {"near_identical_fused_preprocess_cs"}},
    std::pair {std::string_view {"host_sbs_near_identical_tiled_preprocess"},
               std::string_view {"near_identical_tiled_preprocess_cs"}},
    std::pair {std::string_view {"buffer_to_tex"}, std::string_view {"buffer_to_tex_cs"}},
    std::pair {std::string_view {"buffer_to_tex_pad"}, std::string_view {"buffer_to_tex_pad_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_moments"},
               std::string_view {"depth_coordinate_v2_moments_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_frame_resolve"},
               std::string_view {"depth_coordinate_v2_frame_resolve_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_histogram"},
               std::string_view {"depth_coordinate_v2_histogram_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_publish"},
               std::string_view {"depth_coordinate_v2_publish_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_map"},
               std::string_view {"depth_coordinate_v2_map_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_map_compact"},
               std::string_view {"depth_coordinate_v2_map_compact_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_vertical_limit"},
               std::string_view {"depth_coordinate_v2_vertical_limit_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_limit"},
               std::string_view {"depth_coordinate_v2_limit_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_vertical_limit_compact"},
               std::string_view {"depth_coordinate_v2_vertical_limit_compact_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_limit_compact"},
               std::string_view {"depth_coordinate_v2_limit_compact_cs"}},
    std::pair {std::string_view {"host_sbs_text_mask_preprocess"},
               std::string_view {"text_mask_preprocess_cs"}},
    std::pair {std::string_view {"host_sbs_text_plane_begin"},
               std::string_view {"text_plane_begin_cs"}},
    std::pair {std::string_view {"host_sbs_text_mask_resolve"},
               std::string_view {"text_mask_cs"}},
    std::pair {std::string_view {"host_sbs_text_plane_count"},
               std::string_view {"text_plane_count_cs"}},
    std::pair {std::string_view {"host_sbs_text_plane_resolve"},
               std::string_view {"text_plane_resolve_cs"}},
  };
  EXPECT_EQ(
    static_cast<std::size_t>(std::count(specs.begin(), specs.end(), ',')),
    expected_bindings.size()
  );
  EXPECT_EQ(
    static_cast<std::size_t>(std::count(outputs.begin(), outputs.end(), ',')),
    expected_bindings.size()
  );

  std::size_t spec_cursor = 0u;
  std::size_t output_cursor = 0u;
  for (const auto &[spec, output] : expected_bindings) {
    const auto spec_token = "\n    " + std::string {spec} + ",";
    const auto output_address = "std::addressof(" + std::string {output} + ")";
    auto output_token = "\n        " + output_address + ",";
    if (spec == "buffer_to_tex" || spec == "buffer_to_tex_pad") {
      output_token = "\n        normalized_depth_diagnostics_enabled ? " + output_address + " : nullptr,";
    } else if (spec.ends_with("_compact")) {
      output_token = "\n        normalized_depth_diagnostics_enabled ? nullptr : " + output_address + ",";
    }
    const auto spec_position = specs.find(spec_token, spec_cursor);
    const auto output_position = outputs.find(output_token, output_cursor);
    ASSERT_NE(spec_position, std::string::npos) << spec;
    ASSERT_NE(output_position, std::string::npos) << output;
    spec_cursor = spec_position + spec_token.size();
    output_cursor = output_position + output_token.size();
  }
  EXPECT_NE(
    estimator.find(
      "producer_shader_outputs.size() ==\n"
      "        host_sbs_shader_cache::parallax_v2_producer_specs.size()"
    ),
    std::string::npos
  );
}

TEST(HostSbsNearIdenticalPolicyTest, SourceWiresGpuConditionalBranchWithoutReadback) {
  const auto read = [](const std::string &path) {
    std::ifstream stream(path, std::ios::binary);
    std::string source {
      std::istreambuf_iterator<char> {stream},
      std::istreambuf_iterator<char> {}
    };
    // Source structure is independent of checkout line endings. Keep the exact token checks
    // below while admitting both LF and Windows CRLF files.
    source.erase(std::remove(source.begin(), source.end(), '\r'), source.end());
    return source;
  };
  auto estimator = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/video_depth_estimator.cpp"
  );
  const auto executor = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/host_sbs_v2_gpu_executor.cpp"
  );
  const auto shader = read(
    std::string {SUNSHINE_SHADERS_DIR} +
    "/host_sbs_near_identical_detector_cs.hlsl"
  );
  const auto compare_contract = read(
    std::string {SUNSHINE_SHADERS_DIR} +
    "/include/host_sbs_near_identical_compare.hlsl"
  );
  const auto shared_constants = read(
    std::string {SUNSHINE_SHADERS_DIR} +
    "/include/host_sbs_near_identical_constants.hlsl"
  );
  const auto history_owner_contract = read(
    std::string {SUNSHINE_SHADERS_DIR} +
    "/include/host_sbs_near_identical_history_owner.hlsl"
  );
  const auto fused_map = read(
    std::string {SUNSHINE_SHADERS_DIR} + "/depth_coordinate_v2_map_cs.hlsl"
  );
  ASSERT_FALSE(estimator.empty());
  ASSERT_FALSE(executor.empty());
  ASSERT_FALSE(shader.empty());
  ASSERT_FALSE(compare_contract.empty());
  ASSERT_FALSE(shared_constants.empty());
  ASSERT_FALSE(history_owner_contract.empty());
  ASSERT_FALSE(fused_map.empty());
  estimator.erase(
    std::remove(estimator.begin(), estimator.end(), '\r'),
    estimator.end()
  );
  EXPECT_EQ(
    estimator.find("gpu_conditional_bridge_runtime_enabled"),
    std::string::npos
  );
  EXPECT_NE(estimator.find("ensure_depth_conditional_graph("), std::string::npos);
  EXPECT_NE(
    estimator.find("cuda.cuGraphLaunch(\n                depth_conditional_graph.get()"),
    std::string::npos
  );
  EXPECT_EQ(estimator.find("gpu_decision_resource_requested"), std::string::npos);
  EXPECT_NE(
    estimator.find(
      "std::array<CUgraphicsResource, 5> interop_resources {\n"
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
  EXPECT_NE(estimator.find("near_identical_transaction.dispatch"), std::string::npos);
  // No argument record of the root is read before CUDA. The band cut of a root the mask network
  // may run on is a direct dispatch, and the twin is left alone until the finalizer copies it.
  const auto proposal_begin = estimator.find("const bool transaction_published =");
  const auto map_begin = estimator.find("std::array<CUgraphicsResource, 5> interop_resources", proposal_begin);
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
  EXPECT_EQ(estimator.find("near_identical_gpu_reserved_byte_offset"), std::string::npos);

  EXPECT_NE(
    estimator.find("desc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("accepted_optional_work == depth_optional_work_mode_e::ordinary"),
    std::string::npos
  );
  EXPECT_NE(estimator.find("!snapshot_raw_model_depth"), std::string::npos);
  EXPECT_NE(estimator.find("dispatch_infer_postprocess("), std::string::npos);
  EXPECT_NE(estimator.find("dispatch_near_identical_reuse_depth();"), std::string::npos);
  EXPECT_NE(estimator.find("publish_force_infer_transaction("), std::string::npos);
  EXPECT_EQ(
    estimator.find("fit_near_identical_subtitle_tile_band("), std::string::npos
  );
  EXPECT_NE(estimator.find("prepare_depth_inference_graph("), std::string::npos);
  EXPECT_NE(estimator.find("prepare_text_mask_inference_graph("), std::string::npos);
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
  EXPECT_NE(unified_submit.find("optional_child"), std::string::npos);
  EXPECT_NE(
    unified_submit.find("conditional_optional_child_policy_e::retain_if_present"),
    std::string::npos
  );
  EXPECT_NE(
    unified_submit.find("conditional_optional_child_policy_e::build_ready"),
    std::string::npos
  );
  EXPECT_NE(
    unified_submit.find(
      "optional_child_ready = buildable_optional_child != nullptr"
    ),
    std::string::npos
  );
  EXPECT_NE(
    unified_submit.find("subtitle_work == cuda_conditional_graph::work_flag_e::optional_text_mask"),
    std::string::npos
  );
  EXPECT_NE(estimator.find(".subtitle_work = subtitle_work"), std::string::npos);
  EXPECT_NE(unified_submit.find("depth_conditional_graph.get()"), std::string::npos);
  EXPECT_EQ(unified_submit.find("enqueueV3("), std::string::npos);
  const auto signature_refresh_assignment =
    estimator.find("gpu_undecided_requires_force_infer_refresh = true;");
  ASSERT_NE(signature_refresh_assignment, std::string::npos);
  EXPECT_EQ(
    estimator.find(
      "gpu_undecided_requires_force_infer_refresh = true;",
      signature_refresh_assignment + 1u
    ),
    std::string::npos
  ) << "Only a CUDA signature change requires the separate force-infer repair path";
  const auto switching = estimator.find("if (switching_profile)");
  const auto select_shape = estimator.find("target_w = requested_shape.width;", switching);
  ASSERT_NE(switching, std::string::npos);
  ASSERT_NE(select_shape, std::string::npos);
  EXPECT_LT(estimator.find("processed_input_domain = {};", switching), select_shape);
  EXPECT_NE(
    estimator.find("!detail::cuda_graph_signature_matches("),
    std::string::npos
  );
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
    estimator.find(
      "<< (text_mask_needs_capture ? \"The text mask graph is not captured for\"sv :\n"
      "                                          \"The DAV2 interop address changed during\"sv)\n"
      "            << \" a GPU-undecided candidate; dropping it and rebuilding on the next force-infer transaction.\"sv;"
    ),
    std::string::npos
  );
  EXPECT_NE(estimator.find("it now runs only as the authenticated optional child."), std::string::npos);
  EXPECT_NE(estimator.find("gpu_undecided_baseline_authorized("), std::string::npos);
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
    "dispatch_parallax_v2_coordinate_diagnostic();",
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
  const auto trace_end = estimator.find("bool ensure_parallax_v2_coordinate_diagnostic_resource()", trace_begin);
  ASSERT_NE(trace_begin, std::string::npos);
  ASSERT_NE(trace_end, std::string::npos);
  const auto trace_body = estimator.substr(trace_begin, trace_end - trace_begin);
  EXPECT_NE(trace_body.find("near_identical_transaction.srv.Get()"), std::string::npos);
  EXPECT_EQ(trace_body.find("CopyResource("), std::string::npos);
  const auto trace_dispatch = trace_body.find("context->Dispatch(1u, 1u, 1u);");
  ASSERT_NE(trace_dispatch, std::string::npos);
  EXPECT_NE(trace_body.find("context->CSSetShaderResources(0u, 3u, null_inputs);", trace_dispatch),
            std::string::npos)
    << "Release the producer SRV binding before the next transaction upload or CUDA map";
  EXPECT_NE(
    estimator.find("using near_identical_constants_t = std::array<std::uint32_t, 20u>"),
    std::string::npos
  );
  EXPECT_NE(
    estimator.find("constants_desc.ByteWidth = static_cast<UINT>(sizeof(near_identical_constants_t))"),
    std::string::npos
  );
  EXPECT_NE(history_owner_contract.find("#define NEAR_IDENTICAL_HISTORY_OWNER_SCHEMA 2u"),
            std::string::npos);
  EXPECT_NE(shader.find("owner_at_or_before_host_baseline"), std::string::npos);
  EXPECT_NE(shader.find("owner_precedes_current"),
            std::string::npos);
  EXPECT_NE(shader.find("owner_order_valid && observation_order_valid"),
            std::string::npos);
  EXPECT_NE(shader.find("observation_not_regressed"), std::string::npos);
  EXPECT_NE(shader.find("near_identical_observation_timestamp_low"), std::string::npos);
  EXPECT_NE(shader.find("near_identical_observation_timestamp_high"), std::string::npos);
  EXPECT_NE(
    shared_constants.find("uint near_identical_timestamp_padding1;"),
    std::string::npos
  );
  EXPECT_EQ(
    estimator.find("depth_conditional_graph.empty()) {\n                  enqueued ="),
    std::string::npos
  );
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
  EXPECT_NE(prepare_body.find("private bootstrap only"), std::string::npos);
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

  // A CPU-completed force-infer still launches the wrapper. Depth postprocess is direct, but every
  // optional observation is receipt-gated: force failure emits infer-without-optional while an
  // opaque invalid receipt restores only the retained normalized depth and freezes all infer,
  // scene, history, text mask, and plane authority.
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
    "void dispatch_near_identical_reuse_depth()", finalizer_begin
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
  EXPECT_NE(
    finalizer_body.find("near_identical_finalize_cs.Get()"),
    std::string::npos
  );
  // The finalizer's only output is the transaction: u0, u1 and u2 stay empty.
  EXPECT_NE(
    finalizer_body.find(
      "ID3D11UnorderedAccessView *outputs[4] = {\n"
      "        nullptr,\n"
      "        nullptr,\n"
      "        nullptr,\n"
      "        near_identical_transaction.uav.Get(),\n"
      "      };"
    ),
    std::string::npos
  );
  EXPECT_NE(finalizer_body.find("update_pending_text_mask_constants()"), std::string::npos);
  const auto text_mask_constants_begin = shader.find("cbuffer NearIdenticalTextMaskConstants : register(b2)");
  const auto text_mask_constants_end = shader.find("};", text_mask_constants_begin);
  ASSERT_NE(text_mask_constants_begin, std::string::npos);
  ASSERT_NE(text_mask_constants_end, std::string::npos);
  const auto text_mask_constants = shader.substr(text_mask_constants_begin, text_mask_constants_end - text_mask_constants_begin);
  // Eight words, in this order: the field's extent, two zero words, the picture's cells.
  std::size_t text_mask_word = 0u;
  for (const auto *field : {
         "uint near_identical_text_mask_field_width;",
         "uint near_identical_text_mask_field_height;",
         "uint2 near_identical_text_mask_reserved;",
         "uint4 near_identical_text_mask_tensor_content;",
       }) {
    text_mask_word = text_mask_constants.find(field, text_mask_word);
    ASSERT_NE(text_mask_word, std::string::npos) << field;
    text_mask_word += std::char_traits<char>::length(field);
  }
  EXPECT_EQ(std::count(text_mask_constants.begin(), text_mask_constants.end(), ';'), 4);
  for (const auto *retired : {"_frame_", "_analysis_generation_", "_source_", "_crop_", "_roi_", "_observation_", "_input_domain_reset"}) {
    EXPECT_EQ(text_mask_constants.find(retired), std::string::npos) << retired;
  }
  EXPECT_NE(shader.find("void finalize_main("), std::string::npos);
  EXPECT_NE(
    shader.find("[numthreads(1, 1, 1)]\nvoid finalize_main"),
    std::string::npos
  );
  // The finalizer writes no record of its own at u1.
  EXPECT_EQ(shader.find("register(u1)"), std::string::npos);
  EXPECT_EQ(shader.find("NEAR_IDENTICAL_FINALIZE_THREADS"), std::string::npos);
  EXPECT_EQ(shader.find("NearIdenticalFinalizeRunRecord"), std::string::npos);
  EXPECT_EQ(estimator.find("completed_input_domain_reset = true"), std::string::npos);
  EXPECT_NE(
    compare_contract.find("abs(current_nchw - previous_nchw)"),
    std::string::npos
  );
  EXPECT_NE(shader.find("* 40u <="), std::string::npos);
  EXPECT_NE(shader.find("* 10u <="), std::string::npos);
  EXPECT_EQ(shader.find("NEAR_IDENTICAL_SUBTITLE_MEDIUM_PERCENT"), std::string::npos);
  EXPECT_EQ(shader.find("NEAR_IDENTICAL_SUBTITLE_STRONG_PERCENT"), std::string::npos);
  EXPECT_EQ(shader.find("NearIdenticalResolveSubtitle"), std::string::npos);
  EXPECT_EQ(
    shader.find("NearIdenticalSubtitlePlaneState : register(t6)"),
    std::string::npos
  );
  EXPECT_NE(
    fused_map.find("#include \"include/depth_valid_history_contract.hlsl\""),
    std::string::npos
  );
  EXPECT_NE(fused_map.find("DepthValidHistoryAdvances("), std::string::npos);
  EXPECT_NE(fused_map.find("CurrentModelInput : register(t4)"), std::string::npos);
  EXPECT_NE(fused_map.find("NearIdenticalHistoryOwnerOutput : register(u2)"),
            std::string::npos);
  EXPECT_NE(estimator.find("minmax_ema_srv.Get(),"), std::string::npos);
  EXPECT_NE(estimator.find("host_sbs_v2_gpu::record_base_geometry("), std::string::npos);
  EXPECT_NE(executor.find("CSSetShaderResources(0u, 6u, map_inputs)"), std::string::npos);
  EXPECT_NE(executor.find("CSSetUnorderedAccessViews(0u, 3u, map_outputs"), std::string::npos);
  EXPECT_NE(estimator.find("CSSetShaderResources(0u, 4u, resolve_inputs)"), std::string::npos);
  EXPECT_EQ(shader.find("NearIdenticalSubtitleCoherentTransition"), std::string::npos);
  EXPECT_EQ(shader.find("NearIdenticalSubtitleStateSteady"), std::string::npos);
  EXPECT_NE(shader.find("near_identical_expected_work"), std::string::npos);
  EXPECT_NE(shader.find("force_exact_publication"), std::string::npos);
  EXPECT_EQ(shader.find("void text_mask_restamp_main"), std::string::npos);
  EXPECT_NE(shader.find("tile.admitted >= 64u"), std::string::npos);
  EXPECT_NE(
    shader.find("tile.strong_changed * 4u > tile.admitted * 3u"),
    std::string::npos
  );
  EXPECT_NE(shader.find("NearIdenticalExpectedReduceGroups()"), std::string::npos);
  EXPECT_NE(
    shader.find("near_identical_reduce_groups == NearIdenticalExpectedReduceGroups()"),
    std::string::npos
  );
  EXPECT_EQ(shader.find("NearIdenticalResolveHottestStrong"), std::string::npos);
}

#include <d3d11.h>
#include <d3dcompiler.h>
#include <src/generated/sbs_adaptive_state_contract.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;

  constexpr UINT field_width = 112u;
  constexpr UINT field_height = 96u;
  constexpr UINT field_texels = field_width * field_height;
  constexpr UINT tile_group_width = (field_width + 15u) / 16u;
  constexpr UINT tile_group_height = (field_height + 15u) / 16u;
  constexpr UINT tile_group_count = tile_group_width * tile_group_height;
  constexpr UINT reduction_group_count = 42u;
  constexpr models::depth_tensor_content_rect_t content {0u, 0u, 97u, 81u};
  constexpr UINT subtitle_field_width = 770u;
  constexpr UINT subtitle_field_height = 434u;
  constexpr UINT subtitle_tile_group_width =
    (subtitle_field_width + 15u) / 16u;
  constexpr UINT subtitle_tile_group_height =
    (subtitle_field_height + 15u) / 16u;
  constexpr UINT subtitle_reduction_group_count = 64u;
  constexpr models::depth_tensor_content_rect_t subtitle_content {
    0u, 0u, subtitle_field_width, subtitle_field_height,
  };
  constexpr std::uint64_t baseline_frame_id = 0x12345678ffffffffull;
  constexpr std::uint64_t current_frame_id = 0x1234567900000000ull;
  constexpr std::uint64_t domain_tag = 0xfedcba9876543210ull;
  constexpr std::uint64_t request_token = 0x13579bdf2468ace0ull;
  constexpr std::uint64_t owner_observation_timestamp_us = 1'000'000u;
  constexpr std::uint64_t current_observation_timestamp_us =
    owner_observation_timestamp_us + 99'999u;
  constexpr std::array<float, 4> valid_minmax_ema {0.1f, 0.9f, 1.0f, 1.0f};
  constexpr std::array<float, 4> invalid_minmax_ema {0.1f, 0.9f, 1.0f, 0.0f};

  using decision_words_t =
    std::array<std::uint32_t, models::near_identical_gpu_decision_word_count>;
  using tile_evidence_t = std::array<std::uint32_t, 4>;
  using tile_records_t = std::array<tile_evidence_t, tile_group_count>;

  struct fused_map_result_t {
    std::vector<float> output;
    std::vector<float> previous_model_input;
    std::array<std::uint32_t, models::near_identical_history_owner_word_count> owner {};
  };

  constexpr std::size_t word(const models::near_identical_gpu_decision_word_e value) {
    return models::near_identical_gpu_decision_word_index(value);
  }

  tile_records_t classify_model_inputs(
    const std::span<const float> current,
    const std::span<const float> previous,
    const models::depth_tensor_content_rect_t tensor_content,
    const std::span<const std::uint32_t> exclusion = {}
  ) {
    tile_records_t records {};
    if (current.size() != 3u * field_texels || previous.size() != current.size() ||
        (!exclusion.empty() && exclusion.size() != field_texels)) {
      return records;
    }
    constexpr std::array standard_deviation {0.229f, 0.224f, 0.225f};
    for (UINT y = 0u; y < field_height; ++y) {
      for (UINT x = 0u; x < field_width; ++x) {
        const auto index = static_cast<std::size_t>(y) * field_width + x;
        const bool admitted =
          x >= tensor_content.left && x < tensor_content.right &&
          y >= tensor_content.top && y < tensor_content.bottom &&
          (exclusion.empty() || exclusion[index] == 0u);
        if (!admitted) {
          continue;
        }
        auto &tile = records[(y / 16u) * tile_group_width + x / 16u];
        ++tile[0];
        bool finite = true;
        float maximum_delta = 0.0f;
        for (UINT channel = 0u; channel < 3u; ++channel) {
          const auto channel_index = index + channel * field_texels;
          finite = finite && std::isfinite(current[channel_index]) &&
                   std::isfinite(previous[channel_index]);
          maximum_delta = std::max(
            maximum_delta,
            std::abs(current[channel_index] - previous[channel_index]) *
              standard_deviation[channel]
          );
        }
        if (!finite) {
          ++tile[3];
        } else {
          tile[1] += maximum_delta >= 1.0f / 64.0f ? 1u : 0u;
          tile[2] += maximum_delta >= 0.20f ? 1u : 0u;
        }
      }
    }
    return records;
  }

  // The tagged depth-health state at its CPU-initialized values.
  std::array<float, sbs_adaptive_state::word_count> health_state() {
    return sbs_adaptive_state::initial_values;
  }

  models::depth_coordinate_v2::state_words_t authenticated_mapping_state() {
    namespace v2 = models::depth_coordinate_v2;
    auto state = v2::state_initial_words;
    state[v2::inverse_scale] = std::bit_cast<std::uint32_t>(1.0f);
    state[v2::frame_valid] = std::bit_cast<std::uint32_t>(1.0f);
    state[v2::renderer_authorization_bits] = v2::contract_tag;
    return state;
  }

  class near_identical_gpu_fixture_t {
  public:
    enum class initialize_result_e {ready, d3d_unavailable, failed};

    initialize_result_e initialize(std::string &error, const bool hardware = false) {
      constexpr D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
      D3D_FEATURE_LEVEL actual {};
      const auto status = D3D11CreateDevice(
        nullptr,
        hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
        nullptr,
        0u,
        requested,
        static_cast<UINT>(std::size(requested)),
        D3D11_SDK_VERSION,
        &device_,
        &actual,
        &context_
      );
      if (FAILED(status) || actual < D3D_FEATURE_LEVEL_11_0) {
        error = "Selected D3D11 feature level 11 device is unavailable";
        return initialize_result_e::d3d_unavailable;
      }
      const std::filesystem::path shader_path =
        SUNSHINE_SHADERS_DIR "/host_sbs_near_identical_detector_cs.hlsl";
      const std::filesystem::path preprocess_path =
        SUNSHINE_SHADERS_DIR "/rgb_to_nchw_cs.hlsl";
      const std::filesystem::path fused_preprocess_path =
        SUNSHINE_SHADERS_DIR "/rgb_to_nchw_near_identical_cs.hlsl";
      const std::filesystem::path fused_map_path =
        SUNSHINE_SHADERS_DIR "/depth_coordinate_v2_map_cs.hlsl";
      if (!compile(preprocess_path, "main", preprocess_shader_, error) ||
          !compile_specialized_oracle(error) ||
          !compile(fused_preprocess_path, "fused_main", fused_preprocess_shader_, error) ||
          !compile(fused_preprocess_path, "fused_tiled_main", tiled_preprocess_shader_, error) ||
          !compile(fused_preprocess_path, "fused_domain_main", domain_preprocess_shader_, error) ||
          !compile(fused_preprocess_path, "fused_tiled_domain_main", tiled_domain_preprocess_shader_, error) ||
          !compile(fused_map_path, "main", fused_map_shader_, error) ||
          !compile(fused_map_path, "coordinate_main", coordinate_shader_, error) ||
          !compile(shader_path, "resolve_main", resolve_shader_, error) ||
          !compile(shader_path, "finalize_main", finalize_shader_, error)) {
        return initialize_result_e::failed;
      }

      D3D11_BUFFER_DESC constants_desc {};
      constants_desc.ByteWidth = 16u * sizeof(std::uint32_t);
      constants_desc.Usage = D3D11_USAGE_DEFAULT;
      constants_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &depth_constants_))) {
        error = "could not create depth constant buffer";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 20u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &detector_constants_))) {
        error = "could not create detector constant buffers";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 8u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &v2_constants_))) {
        error = "could not create V2 constant buffer";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 4u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &source_region_constants_))) {
        error = "could not create source-region constant buffer";
        return initialize_result_e::failed;
      }
      constants_desc.ByteWidth = 8u * sizeof(std::uint32_t);
      if (FAILED(device_->CreateBuffer(&constants_desc, nullptr, &text_mask_constants_))) {
        error = "could not create text mask finalizer constant buffer";
        return initialize_result_e::failed;
      }
      const auto create_fused_mode = [&] (
                                       const std::uint32_t enabled,
                                       ComPtr<ID3D11Buffer> &buffer
                                     ) {
        const std::array<std::uint32_t, 4u> constants {enabled, 0u, 0u, 0u};
        D3D11_BUFFER_DESC desc {};
        desc.ByteWidth = static_cast<UINT>(sizeof(constants));
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA data {constants.data(), 0u, 0u};
        return SUCCEEDED(device_->CreateBuffer(&desc, &data, &buffer));
      };
      if (!create_fused_mode(0u, fused_force_constants_) ||
          !create_fused_mode(1u, fused_compare_constants_)) {
        error = "could not create fused preprocess mode buffers";
        return initialize_result_e::failed;
      }
      if (!create_structured_output(
            tile_group_count,
            4u * sizeof(std::uint32_t),
            tile_buffer_,
            tile_srv_,
            tile_uav_
          ) ||
          !create_structured_output(
            static_cast<UINT>(models::near_identical_history_owner_word_count),
            sizeof(std::uint32_t),
            history_owner_buffer_,
            history_owner_srv_,
            history_owner_uav_
          )) {
        error = "could not create near-identical GPU buffers";
        return initialize_result_e::failed;
      }
      if (!create_raw_decision_buffer()) {
        error = "could not create near-identical GPU buffers";
        return initialize_result_e::failed;
      }
      if (!create_fused_map_resources(error)) {
        return initialize_result_e::failed;
      }
      D3D11_BUFFER_DESC staging_desc {};
      decision_buffer_->GetDesc(&staging_desc);
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      if (FAILED(device_->CreateBuffer(&staging_desc, nullptr, &decision_staging_))) {
        error = "could not create decision staging buffer";
        return initialize_result_e::failed;
      }
      return initialize_result_e::ready;
    }

    struct preprocess_result_t {
      std::vector<float> tensor;
      std::vector<std::uint32_t> exclusion;
      std::array<std::uint32_t, 8u> domain {};
      tile_records_t tiles {};
    };

    bool run_fused_map(
      const std::span<const float> raw,
      const std::span<const float> current_model_input,
      const std::span<const std::uint32_t> current_exclusion,
      const std::array<float, sbs_adaptive_state::word_count> &depth_health_state,
      const std::array<float, 4> &minmax_ema,
      const models::depth_coordinate_v2::state_words_t &mapping_state,
      const std::uint64_t frame_id,
      const std::uint64_t observation_timestamp_us,
      fused_map_result_t &result,
      std::string &error,
      const models::depth_tensor_content_rect_t tensor_content = content,
      const UINT dispatch_groups_x = tile_group_width,
      const UINT dispatch_groups_y = tile_group_height,
      const bool coordinate_only = false,
      const std::uint32_t stream_frame_delta = 0u,
      const std::uint32_t expected_work = 0u,
      const bool skip_input_history = false
    ) {
      if (raw.size() != field_texels || current_model_input.size() != 3u * field_texels ||
          current_exclusion.size() != field_texels ||
          !tensor_content.valid({field_width, field_height})) {
        error = "invalid fused map input shape";
        return false;
      }

      constexpr float held_float = -73.25f;
      constexpr std::uint32_t held_uint = 0xa5a5c3c3u;
      const std::vector<float> held_model(3u * field_texels, held_float);
      const std::vector<float> held_field(field_texels, held_float);
      std::array<std::uint32_t, models::near_identical_history_owner_word_count>
        held_owner {};
      held_owner.fill(held_uint);

      context_->UpdateSubresource(map_raw_buffer_.Get(), 0u, nullptr, raw.data(), 0u, 0u);
      context_->UpdateSubresource(
        map_state_buffer_.Get(), 0u, nullptr, mapping_state.data(), 0u, 0u
      );
      context_->UpdateSubresource(
        map_minmax_buffer_.Get(), 0u, nullptr, minmax_ema.data(), 0u, 0u
      );
      context_->UpdateSubresource(
        map_current_model_buffer_.Get(), 0u, nullptr, current_model_input.data(), 0u, 0u
      );
      context_->UpdateSubresource(
        map_health_buffer_.Get(), 0u, nullptr, depth_health_state.data(), 0u, 0u
      );
      context_->UpdateSubresource(
        map_exclusion_texture_.Get(), 0u, nullptr, current_exclusion.data(),
        field_width * sizeof(std::uint32_t), 0u
      );
      context_->UpdateSubresource(
        map_previous_model_buffer_.Get(), 0u, nullptr, held_model.data(), 0u, 0u
      );
      context_->UpdateSubresource(
        map_output_texture_.Get(), 0u, nullptr, held_field.data(),
        field_width * sizeof(float), 0u
      );
      context_->UpdateSubresource(
        history_owner_buffer_.Get(), 0u, nullptr, held_owner.data(), 0u, 0u
      );

      update_depth_constants(tensor_content);
      update_detector_constants(
        skip_input_history ? models::near_identical_map_skip_input_history : 0u,
        0u, 0u, frame_id, 0u, 0u, observation_timestamp_us,
        stream_frame_delta, reduction_group_count, expected_work
      );
      ID3D11Buffer *constants[3] = {
        depth_constants_.Get(), v2_constants_.Get(), detector_constants_.Get(),
      };
      ID3D11ShaderResourceView *inputs[6] = {
        map_raw_srv_.Get(),
        map_state_srv_.Get(),
        map_exclusion_srv_.Get(),
        map_minmax_srv_.Get(),
        map_current_model_srv_.Get(),
        map_health_srv_.Get(),
      };
      ID3D11UnorderedAccessView *outputs[3] = {
        map_output_uav_.Get(),
        map_previous_model_uav_.Get(),
        history_owner_uav_.Get(),
      };
      context_->CSSetShader(
        coordinate_only ? coordinate_shader_.Get() : fused_map_shader_.Get(), nullptr, 0u
      );
      context_->CSSetConstantBuffers(0u, coordinate_only ? 2u : 3u, constants);
      context_->CSSetShaderResources(0u, coordinate_only ? 3u : 6u, inputs);
      context_->CSSetUnorderedAccessViews(
        0u, coordinate_only ? 1u : 3u, outputs, nullptr
      );
      context_->Dispatch(dispatch_groups_x, dispatch_groups_y, 1u);
      unbind(coordinate_only ? 3u : 6u, coordinate_only ? 1u : 3u,
             coordinate_only ? 2u : 3u);

      return read_texture_float(map_output_texture_.Get(), result.output, error) &&
        read_buffer(
          map_previous_model_buffer_.Get(), result.previous_model_input,
          3u * field_texels, error
        ) &&
        read_buffer(history_owner_buffer_.Get(), result.owner, error);
    }

    bool run_preprocess_and_tile_evidence(
      const bool fused,
      const std::span<const std::array<float, 4>> source,
      const UINT source_width,
      const UINT source_height,
      const std::array<std::uint32_t, 4> source_region,
      const models::depth_tensor_content_rect_t tensor_content,
      const std::span<const float> previous,
      preprocess_result_t &result,
      std::string &error,
      const bool evidence_enabled = true,
      const bool tiled = false,
      const bool compact_domain = false,
      const bool zero_dispatch = false,
      const bool invalid_content_reserved = false
    ) {
      if (source.size() != static_cast<std::size_t>(source_width) * source_height ||
          previous.size() != 3u * field_texels || (compact_domain && !fused)) {
        error = "invalid preprocess parity input size";
        return false;
      }

      D3D11_TEXTURE2D_DESC input_desc {};
      input_desc.Width = source_width;
      input_desc.Height = source_height;
      input_desc.MipLevels = 1u;
      input_desc.ArraySize = 1u;
      input_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      input_desc.SampleDesc.Count = 1u;
      input_desc.Usage = D3D11_USAGE_IMMUTABLE;
      input_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      D3D11_SUBRESOURCE_DATA input_data {
        source.data(), source_width * static_cast<UINT>(sizeof(source.front())), 0u
      };
      ComPtr<ID3D11Texture2D> input_texture;
      ComPtr<ID3D11ShaderResourceView> input_srv;
      if (FAILED(device_->CreateTexture2D(&input_desc, &input_data, &input_texture)) ||
          FAILED(device_->CreateShaderResourceView(
            input_texture.Get(), nullptr, &input_srv
          ))) {
        error = "could not create preprocess parity source texture";
        return false;
      }

      ComPtr<ID3D11Buffer> tensor_buffer;
      ComPtr<ID3D11ShaderResourceView> tensor_srv;
      ComPtr<ID3D11UnorderedAccessView> tensor_uav;
      ComPtr<ID3D11Buffer> previous_buffer;
      ComPtr<ID3D11ShaderResourceView> previous_srv;
      if (!create_structured_output(
            3u * field_texels,
            sizeof(float),
            tensor_buffer,
            tensor_srv,
            tensor_uav
          ) ||
          !create_structured_srv(
            previous, sizeof(float), previous_buffer, previous_srv
          )) {
        error = "could not create preprocess parity structured buffers";
        return false;
      }

      D3D11_TEXTURE2D_DESC exclusion_desc {};
      exclusion_desc.Width = field_width;
      exclusion_desc.Height = field_height;
      exclusion_desc.MipLevels = 1u;
      exclusion_desc.ArraySize = 1u;
      exclusion_desc.Format = DXGI_FORMAT_R32_UINT;
      exclusion_desc.SampleDesc.Count = 1u;
      exclusion_desc.Usage = D3D11_USAGE_DEFAULT;
      exclusion_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      ComPtr<ID3D11Texture2D> exclusion_texture;
      ComPtr<ID3D11UnorderedAccessView> exclusion_uav;
      if (FAILED(device_->CreateTexture2D(
            &exclusion_desc, nullptr, &exclusion_texture
          )) ||
          FAILED(device_->CreateUnorderedAccessView(
            exclusion_texture.Get(), nullptr, &exclusion_uav
          ))) {
        error = "could not create preprocess parity exclusion texture";
        return false;
      }

      ComPtr<ID3D11Buffer> domain_buffer;
      ComPtr<ID3D11ShaderResourceView> domain_srv;
      ComPtr<ID3D11UnorderedAccessView> domain_uav;
      if (compact_domain) {
        if (!create_structured_output(1u, 8u * sizeof(UINT), domain_buffer, domain_srv, domain_uav)) {
          error = "could not create compact preprocessing domain";
          return false;
        }
        std::array<UINT, 8u> stale_domain;
        stale_domain.fill(0xa5a5a5a5u);
        context_->UpdateSubresource(domain_buffer.Get(), 0u, nullptr, stale_domain.data(), 0u, 0u);
      }
      if (zero_dispatch) {
        const UINT zeros[4] {};
        context_->ClearUnorderedAccessViewUint(tensor_uav.Get(), zeros);
      }
      update_depth_constants(tensor_content, field_width, field_height, invalid_content_reserved ? 1u : 0u);
      context_->UpdateSubresource(
        source_region_constants_.Get(), 0u, nullptr, source_region.data(), 0u, 0u
      );
      ID3D11Buffer *preprocess_constants[3] = {
        depth_constants_.Get(),
        fused ?
          (evidence_enabled ? fused_compare_constants_.Get() :
                              fused_force_constants_.Get()) :
          nullptr,
        source_region_constants_.Get(),
      };
      ID3D11ShaderResourceView *preprocess_inputs[2] = {
        input_srv.Get(), fused ? previous_srv.Get() : nullptr,
      };
      ID3D11UnorderedAccessView *preprocess_outputs[3] = {
        tensor_uav.Get(), compact_domain ? domain_uav.Get() : exclusion_uav.Get(),
        fused ? tile_uav_.Get() : nullptr,
      };
      if (fused && (!evidence_enabled || zero_dispatch)) {
        tile_records_t stale_tiles {};
        for (auto &tile : stale_tiles) {
          tile = {0xA5A5A5A5u, 0x5A5A5A5Au, 0xDEADBEEFu, 0xFFFFFFFFu};
        }
        context_->UpdateSubresource(
          tile_buffer_.Get(), 0u, nullptr, stale_tiles.data(), 0u, 0u
        );
      }
      context_->CSSetConstantBuffers(0u, 3u, preprocess_constants);
      context_->CSSetShaderResources(0u, 2u, preprocess_inputs);
      context_->CSSetUnorderedAccessViews(0u, 3u, preprocess_outputs, nullptr);
      constexpr models::depth_tensor_shape_t shape {field_width, field_height};
      const auto content_area = static_cast<std::uint64_t>(tensor_content.width()) *
                                tensor_content.height();
      const bool specialize_padding =
        !fused && tensor_content.valid(shape) && !tensor_content.full(shape) &&
        (static_cast<std::uint64_t>(field_texels) - content_area) * 8u >= field_texels;
      if (specialize_padding) {
        context_->CSSetShader(oracle_content_shader_.Get(), nullptr, 0u);
        context_->Dispatch(
          (tensor_content.width() + 15u) / 16u,
          (tensor_content.height() + 15u) / 16u,
          1u
        );
        context_->CSSetShader(oracle_pad_shader_.Get(), nullptr, 0u);
        context_->Dispatch(tile_group_width, tile_group_height, 1u);
      } else {
        auto *producer = fused ?
                           (compact_domain ? (tiled ? tiled_domain_preprocess_shader_.Get() : domain_preprocess_shader_.Get()) :
                            (tiled ? tiled_preprocess_shader_.Get() : fused_preprocess_shader_.Get())) :
                           preprocess_shader_.Get();
        context_->CSSetShader(
          producer, nullptr, 0u
        );
        context_->Dispatch(zero_dispatch ? 0u : tile_group_width, tile_group_height, 1u);
      }
      unbind(2u, 3u, 3u);

      if (!read_buffer(tensor_buffer.Get(), result.tensor, 3u * field_texels, error)) {
        return false;
      }
      if (compact_domain) {
        if (!read_buffer(domain_buffer.Get(), result.domain, error)) return false;
        const auto &d = result.domain;
        const bool valid = d[0u] == 1u && d[1u] == field_width && d[2u] == field_height && d[3u] == 0u &&
          d[4u] < d[6u] && d[5u] < d[7u] && d[6u] <= field_width && d[7u] <= field_height &&
          !invalid_content_reserved && d[4u] == tensor_content.left && d[5u] == tensor_content.top &&
          d[6u] == tensor_content.right && d[7u] == tensor_content.bottom;
        result.exclusion.resize(field_texels);
        for (UINT y = 0u; y < field_height; ++y)
          for (UINT x = 0u; x < field_width; ++x)
            result.exclusion[y * field_width + x] = valid && x >= d[4u] && y >= d[5u] && x < d[6u] && y < d[7u] ? 0u : 1u;
      } else if (!read_texture_u32(exclusion_texture.Get(), result.exclusion, error)) {
        return false;
      }
      if (fused) {
        if (!read_buffer(tile_buffer_.Get(), result.tiles, error)) {
          return false;
        }
      } else {
        result.tiles = classify_model_inputs(
          result.tensor, previous, tensor_content, result.exclusion
        );
      }
      return true;
    }

    bool run_detector(
      const std::vector<float> &current,
      const std::vector<float> &previous,
      const std::array<float, sbs_adaptive_state::word_count> &depth_health_state,
      decision_words_t &decision,
      std::string &error,
      const std::uint32_t reduce_groups = reduction_group_count,
      const std::uint32_t request_work = 0u,
      const std::uint64_t owner_frame_id = baseline_frame_id,
      const std::uint64_t owner_timestamp_us = owner_observation_timestamp_us,
      const std::uint64_t current_timestamp_us = current_observation_timestamp_us,
      const std::array<float, 4> &minmax_ema = valid_minmax_ema,
      const bool publish_owner = true,
      const std::uint64_t candidate_frame_id = current_frame_id,
      const std::uint64_t host_baseline_frame_id = baseline_frame_id
    ) {
      if (current.size() != 3u * field_texels || previous.size() != current.size()) {
        error = "invalid model input size";
        return false;
      }
      update_depth_constants();
      initialize_transaction(request_work);
      if (publish_owner) {
        const std::vector<float> raw(field_texels, 0.5f);
        const std::vector<std::uint32_t> exclusion(field_texels, 0u);
        fused_map_result_t ignored;
        if (!run_fused_map(
              raw,
              current,
              exclusion,
              depth_health_state,
              minmax_ema,
              authenticated_mapping_state(),
              owner_frame_id,
              owner_timestamp_us,
              ignored,
              error
            )) {
          return false;
        }
      }

      update_detector_constants(
        1u,
        tile_group_width,
        tile_group_height,
        candidate_frame_id,
        host_baseline_frame_id,
        request_token,
        current_timestamp_us,
        0u,
        reduce_groups,
        request_work
      );
      const auto tiles = classify_model_inputs(current, previous, content);
      context_->UpdateSubresource(
        tile_buffer_.Get(), 0u, nullptr, tiles.data(), 0u, 0u
      );

      ID3D11ShaderResourceView *resolve_inputs[4] = {
        nullptr, nullptr, tile_srv_.Get(), history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *resolve_outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      ID3D11Buffer *constants[2] = {depth_constants_.Get(), detector_constants_.Get()};
      context_->CSSetShader(resolve_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 4u, resolve_inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, resolve_outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 2u);
      return read_decision(decision, error);
    }

    bool resolve_seeded_tiles(
      const tile_records_t &tiles,
      decision_words_t &decision,
      std::string &error,
      const std::uint32_t reduce_groups = reduction_group_count,
      const std::uint32_t groups_x = tile_group_width,
      const std::uint32_t groups_y = tile_group_height,
      const std::uint32_t group_count = tile_group_count,
      const std::uint64_t candidate_frame_id = current_frame_id,
      const std::uint64_t observation_timestamp_us = current_observation_timestamp_us,
      const std::uint32_t request_work = 0u
    ) {
      context_->UpdateSubresource(
        tile_buffer_.Get(), 0u, nullptr, tiles.data(), 0u, 0u
      );
      initialize_transaction(request_work);
      update_detector_constants(
        1u,
        groups_x,
        groups_y,
        candidate_frame_id,
        baseline_frame_id,
        request_token,
        observation_timestamp_us,
        0u,
        reduce_groups,
        request_work,
        group_count
      );
      ID3D11Buffer *constants[2] = {depth_constants_.Get(), detector_constants_.Get()};
      ID3D11ShaderResourceView *resolve_inputs[4] = {
        nullptr, nullptr, tile_srv_.Get(), history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *resolve_outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      context_->CSSetShader(resolve_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 4u, resolve_inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, resolve_outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 2u);
      return read_decision(decision, error);
    }

    bool resolve_with_tile_buffer_layout(
      const UINT elements,
      const UINT stride,
      decision_words_t &decision,
      std::string &error
    ) {
      ComPtr<ID3D11Buffer> tile_buffer;
      ComPtr<ID3D11ShaderResourceView> tile_srv;
      ComPtr<ID3D11UnorderedAccessView> tile_uav;
      if (!create_structured_output(
            elements, stride, tile_buffer, tile_srv, tile_uav
          )) {
        error = "could not create alternate evidence-tile buffer";
        return false;
      }
      initialize_transaction();
      update_detector_constants(
        1u,
        tile_group_width,
        tile_group_height,
        current_frame_id,
        baseline_frame_id,
        request_token,
        current_observation_timestamp_us,
        0u,
        reduction_group_count,
        0u,
        tile_group_count
      );
      ID3D11Buffer *constants[2] = {
        depth_constants_.Get(), detector_constants_.Get(),
      };
      ID3D11ShaderResourceView *resolve_inputs[4] = {
        nullptr, nullptr, tile_srv.Get(), history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *resolve_outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      context_->CSSetShader(resolve_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 2u, constants);
      context_->CSSetShaderResources(0u, 4u, resolve_inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, resolve_outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 2u);
      return read_decision(decision, error);
    }

    bool publish_history_owner(
      const std::uint64_t frame_id,
      std::string &error,
      const std::uint64_t observation_timestamp_us = owner_observation_timestamp_us,
      const std::array<float, 4> &minmax_ema = valid_minmax_ema
    ) {
      const auto state = health_state();
      const std::vector<float> raw(field_texels, 0.5f);
      const std::vector<float> model_input(3u * field_texels, 0.25f);
      const std::vector<std::uint32_t> exclusion(field_texels, 0u);
      fused_map_result_t ignored;
      return run_fused_map(
        raw,
        model_input,
        exclusion,
        state,
        minmax_ema,
        authenticated_mapping_state(),
        frame_id,
        observation_timestamp_us,
        ignored,
        error
      );
    }

    bool read_history_owner(
      std::array<std::uint32_t, models::near_identical_history_owner_word_count> &owner,
      std::string &error
    ) {
      return read_buffer(history_owner_buffer_.Get(), owner, error);
    }

    bool finalize_depth_receipt(
      const models::near_identical_gpu_branch_e branch,
      const bool valid_receipt,
      decision_words_t &decision,
      std::string &error,
      const std::uint64_t constants_token = request_token,
      const std::uint32_t reduce_groups = reduction_group_count
    ) {
      if (!read_decision(decision, error)) return false;
      const auto resolved = static_cast<std::uint32_t>(branch);
      decision[word(models::near_identical_gpu_decision_word_e::decision)] = resolved;
      decision[word(models::near_identical_gpu_decision_word_e::decision_cookie)] =
        resolved ^ models::near_identical_decision_cookie;
      const auto low = static_cast<std::uint32_t>(request_token);
      const auto high = static_cast<std::uint32_t>(request_token >> 32u);
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low)] = low;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high)] = high;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_magic)] =
        valid_receipt ? models::near_identical_receipt_magic :
                        models::near_identical_proposal_magic;
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, decision.data(), 0u, 0u
      );
      update_depth_constants();
      update_text_mask_constants();
      update_detector_constants(
        1u,
        tile_group_width,
        tile_group_height,
        current_frame_id,
        baseline_frame_id,
        constants_token,
        current_observation_timestamp_us,
        1u,
        reduce_groups
      );
      ID3D11Buffer *constants[4] = {
        depth_constants_.Get(), detector_constants_.Get(), text_mask_constants_.Get(),
        depth_constants_.Get(),
      };
      ID3D11ShaderResourceView *inputs[4] = {
        nullptr, nullptr, nullptr, history_owner_srv_.Get(),
      };
      ID3D11UnorderedAccessView *outputs[6] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(), nullptr,
        nullptr,
      };
      context_->CSSetShader(finalize_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 4u, constants);
      context_->CSSetShaderResources(0u, 4u, inputs);
      context_->CSSetUnorderedAccessViews(0u, 6u, outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 6u, 4u);
      return read_decision(decision, error);
    }

    bool initialize_and_read_transaction(
      const std::uint32_t request_work,
      decision_words_t &decision,
      std::string &error
    ) {
      initialize_transaction(request_work);
      return read_decision(decision, error);
    }

    // Puts a value no pass may leave behind into the record's eight reserved words.
    bool poison_reserved_words(std::string &error) {
      decision_words_t decision {};
      if (!read_decision(decision, error)) {
        return false;
      }
      std::fill_n(
        decision.begin() + models::near_identical_gpu_reserved_byte_offset / sizeof(std::uint32_t),
        models::near_identical_gpu_reserved_word_count,
        0xa5a5a5a5u
      );
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, decision.data(), 0u, 0u
      );
      return true;
    }

    bool finalize_subtitle_receipt(
      const models::near_identical_gpu_branch_e branch,
      const bool valid_receipt,
      const bool optional_receipt,
      const bool force_infer,
      decision_words_t &decision,
      std::string &error,
      const std::uint64_t record_token = request_token,
      const std::uint64_t constants_token = request_token,
      const std::uint32_t request_work = models::near_identical_work_optional_text_mask,
      const bool bind_optional_cookie = true,
      const std::uint32_t expected_work = std::numeric_limits<std::uint32_t>::max(),
      const std::uint32_t reduce_groups = subtitle_reduction_group_count,
      const bool valid_text_mask_shape = true,
      const std::uint32_t completion_mode_override = 0u,
      const std::uint32_t receipt_magic_override = std::numeric_limits<std::uint32_t>::max()
    ) {
      if (!read_decision(decision, error)) {
        return false;
      }
      const auto resolved = static_cast<std::uint32_t>(branch);
      const auto optional_marker = optional_receipt ?
                                     models::near_identical_optional_receipt_magic :
                                     0u;
      decision[word(models::near_identical_gpu_decision_word_e::decision)] = resolved;
      decision[word(models::near_identical_gpu_decision_word_e::decision_cookie)] =
        resolved ^ models::near_identical_decision_cookie ^
        (bind_optional_cookie ? optional_marker : 0u);
      const auto low = static_cast<std::uint32_t>(record_token);
      const auto high = static_cast<std::uint32_t>(record_token >> 32u);
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low)] = low;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high)] = high;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::decision_magic)] =
        receipt_magic_override != std::numeric_limits<std::uint32_t>::max() ?
          receipt_magic_override :
        valid_receipt ? models::near_identical_receipt_magic :
                        models::near_identical_proposal_magic;
      decision[word(models::near_identical_gpu_decision_word_e::decision_reserved)] =
        optional_marker;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_low)] = low;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_high)] = high;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::request_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::request_magic)] =
        models::near_identical_request_magic;
      const auto work_flags = request_work;
      decision[word(models::near_identical_gpu_decision_word_e::request_work_flags)] =
        work_flags;
      decision[word(models::near_identical_gpu_decision_word_e::request_work_flags_cookie)] =
        work_flags == 0u ? 0u : work_flags ^ models::near_identical_work_flags_cookie;
      decision[word(models::near_identical_gpu_decision_word_e::request_reserved)] = 0u;
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, decision.data(), 0u, 0u
      );
      update_depth_constants(
        subtitle_content, subtitle_field_width, subtitle_field_height
      );
      update_text_mask_constants(valid_text_mask_shape);
      const std::array<std::uint32_t, models::near_identical_history_owner_word_count>
        owner {
          models::near_identical_history_owner_contract_tag,
          models::near_identical_history_owner_contract_schema,
          static_cast<std::uint32_t>(baseline_frame_id),
          static_cast<std::uint32_t>(baseline_frame_id >> 32u),
          static_cast<std::uint32_t>(domain_tag),
          static_cast<std::uint32_t>(domain_tag >> 32u),
          subtitle_field_width,
          subtitle_field_height,
          static_cast<std::uint32_t>(owner_observation_timestamp_us),
          static_cast<std::uint32_t>(owner_observation_timestamp_us >> 32u),
        };
      context_->UpdateSubresource(
        history_owner_buffer_.Get(),
        0u,
        nullptr,
        owner.data(),
        0u,
        0u
      );
      update_detector_constants(
        completion_mode_override != 0u ? completion_mode_override : force_infer ? 2u :
                                                                                  1u,
        subtitle_tile_group_width,
        subtitle_tile_group_height,
        current_frame_id,
        completion_mode_override == 4u ? 0u : baseline_frame_id,
        constants_token,
        current_observation_timestamp_us,
        1u,
        reduce_groups,
        expected_work == std::numeric_limits<std::uint32_t>::max() ?
          request_work :
          expected_work
      );
      ID3D11Buffer *constants[4] = {
        depth_constants_.Get(),
        detector_constants_.Get(),
        text_mask_constants_.Get(),
        depth_constants_.Get(),
      };
      ID3D11ShaderResourceView *inputs[4] = {
        nullptr, nullptr, nullptr, history_owner_srv_.Get(),
      };
      // The transaction at u3 is the finalizer's only output.
      ID3D11UnorderedAccessView *outputs[4] = {
        nullptr, nullptr, nullptr, decision_uav_.Get(),
      };
      context_->CSSetShader(finalize_shader_.Get(), nullptr, 0u);
      context_->CSSetConstantBuffers(0u, 4u, constants);
      context_->CSSetShaderResources(0u, 4u, inputs);
      context_->CSSetUnorderedAccessViews(0u, 4u, outputs, nullptr);
      context_->Dispatch(1u, 1u, 1u);
      unbind(4u, 4u, 4u);
      return read_decision(decision, error);
    }

  private:
    bool compile_specialized_oracle(std::string &error) {
      namespace cache = models::host_sbs_shader_cache;
      constexpr std::array oracle_specs {
        cache::shader_spec {
          "tests/fixtures/rgb_to_nchw_specialized_oracle_cs.hlsl",
          "oracle_content_main",
          "cs_5_0",
        },
        cache::shader_spec {
          "tests/fixtures/rgb_to_nchw_specialized_oracle_cs.hlsl",
          "oracle_pad_main",
          "cs_5_0",
        },
      };
      const auto sources = cache::snapshot_sources(
        std::filesystem::path {SUNSHINE_SOURCE_DIR}, oracle_specs
      );
      if (!sources) {
        error = "could not snapshot the retired preprocess test oracle";
        return false;
      }
      const auto content_bytecode = cache::get(sources, oracle_specs[0]);
      const auto pad_bytecode = cache::get(sources, oracle_specs[1]);
      if (!content_bytecode || !pad_bytecode) {
        error = "could not compile the retired preprocess test oracle";
        return false;
      }
      if (FAILED(device_->CreateComputeShader(
            content_bytecode->data(),
            content_bytecode->size(),
            nullptr,
            &oracle_content_shader_
          )) ||
          FAILED(device_->CreateComputeShader(
            pad_bytecode->data(),
            pad_bytecode->size(),
            nullptr,
            &oracle_pad_shader_
          ))) {
        error = "could not create the retired preprocess test-oracle shaders";
        return false;
      }
      return true;
    }

    bool compile(
      const std::filesystem::path &path,
      const char *entrypoint,
      ComPtr<ID3D11ComputeShader> &shader,
      std::string &error
    ) {
      ComPtr<ID3DBlob> bytecode;
      ComPtr<ID3DBlob> diagnostics;
      const auto status = D3DCompileFromFile(
        path.c_str(),
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        entrypoint,
        "cs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0u,
        &bytecode,
        &diagnostics
      );
      if (FAILED(status) || !bytecode) {
        error = diagnostics ?
          static_cast<const char *>(diagnostics->GetBufferPointer()) :
          "shader compilation failed without diagnostics";
        return false;
      }
      return SUCCEEDED(device_->CreateComputeShader(
        bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader
      ));
    }

    bool create_structured_output(
      const UINT elements,
      const UINT stride,
      ComPtr<ID3D11Buffer> &buffer,
      ComPtr<ID3D11ShaderResourceView> &srv,
      ComPtr<ID3D11UnorderedAccessView> &uav
    ) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = elements * stride;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = stride;
      return SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &buffer)) &&
             SUCCEEDED(device_->CreateShaderResourceView(buffer.Get(), nullptr, &srv)) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(buffer.Get(), nullptr, &uav));
    }

    bool create_map_texture(
      const DXGI_FORMAT format,
      ComPtr<ID3D11Texture2D> &texture,
      ComPtr<ID3D11ShaderResourceView> &srv,
      ComPtr<ID3D11UnorderedAccessView> &uav
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = field_width;
      desc.Height = field_height;
      desc.MipLevels = 1u;
      desc.ArraySize = 1u;
      desc.Format = format;
      desc.SampleDesc.Count = 1u;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &texture)) &&
             SUCCEEDED(device_->CreateShaderResourceView(texture.Get(), nullptr, &srv)) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(texture.Get(), nullptr, &uav));
    }

    bool create_fused_map_resources(std::string &error) {
      if (!create_structured_output(
            field_texels, sizeof(float), map_raw_buffer_, map_raw_srv_, map_raw_uav_
          ) ||
          !create_structured_output(
            models::depth_coordinate_v2::state_vector_count,
            4u * sizeof(float), map_state_buffer_, map_state_srv_, map_state_uav_
          ) ||
          !create_structured_output(
            1u, 4u * sizeof(float), map_minmax_buffer_, map_minmax_srv_, map_minmax_uav_
          ) ||
          !create_structured_output(
            3u * field_texels, sizeof(float), map_current_model_buffer_,
            map_current_model_srv_, map_current_model_uav_
          ) ||
          !create_structured_output(
            sbs_adaptive_state::vector_count, 4u * sizeof(float), map_health_buffer_,
            map_health_srv_, map_health_uav_
          ) ||
          !create_structured_output(
            3u * field_texels, sizeof(float), map_previous_model_buffer_,
            map_previous_model_srv_, map_previous_model_uav_
          ) ||
          !create_map_texture(
            DXGI_FORMAT_R32_UINT, map_exclusion_texture_, map_exclusion_srv_,
            map_exclusion_uav_
          ) ||
          !create_map_texture(
            DXGI_FORMAT_R32_FLOAT, map_output_texture_, map_output_srv_, map_output_uav_
          )) {
        error = "could not create fused map/history resources";
        return false;
      }
      namespace v2 = models::depth_coordinate_v2;
      const v2::constants_t constants {
        v2::model_calibrations.front().raw_coordinate_scale,
        v2::collapse_abs_epsilon,
        0.0f,
        0.0f,
        v2::requested_gain_for_config(v2::reference_pop_strength),
        v2::max_horizontal_slope,
        v2::direct_container_limit,
        v2::convergence_curve_default,
        v2::adaptive_policy_id,
      };
      context_->UpdateSubresource(
        v2_constants_.Get(), 0u, nullptr, &constants, 0u, 0u
      );
      return true;
    }

    bool create_raw_decision_buffer() {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(models::near_identical_gpu_decision_byte_count);
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS |
                       D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &decision_buffer_))) return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc {};
      srv_desc.Format = DXGI_FORMAT_R32_TYPELESS;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
      srv_desc.BufferEx.NumElements =
        static_cast<UINT>(models::near_identical_gpu_decision_word_count);
      srv_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc {};
      uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
      uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      uav_desc.Buffer.NumElements =
        static_cast<UINT>(models::near_identical_gpu_decision_word_count);
      uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      return SUCCEEDED(device_->CreateShaderResourceView(
               decision_buffer_.Get(), &srv_desc, &decision_srv_
             )) &&
             SUCCEEDED(device_->CreateUnorderedAccessView(
               decision_buffer_.Get(), &uav_desc, &decision_uav_
             ));
    }

    template<typename T>
    bool create_structured_srv(
      const std::span<const T> values,
      const UINT stride,
      ComPtr<ID3D11Buffer> &buffer,
      ComPtr<ID3D11ShaderResourceView> &srv
    ) {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(values.size_bytes());
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = stride;
      D3D11_SUBRESOURCE_DATA initial {values.data(), 0u, 0u};
      return SUCCEEDED(device_->CreateBuffer(&desc, &initial, &buffer)) &&
             SUCCEEDED(device_->CreateShaderResourceView(buffer.Get(), nullptr, &srv));
    }

    void update_depth_constants(
      const models::depth_tensor_content_rect_t tensor_content = content,
      const UINT width = field_width,
      const UINT height = field_height,
      const UINT reserved = 0u
    ) {
      std::array<std::uint32_t, 16> constants {};
      constants[0] = width;
      constants[1] = height;
      constants[9] = tensor_content.left;
      constants[10] = tensor_content.top;
      constants[11] = tensor_content.right;
      constants[12] = tensor_content.bottom;
      constants[13] = reserved;
      context_->UpdateSubresource(
        depth_constants_.Get(), 0u, nullptr, constants.data(), 0u, 0u
      );
    }

    // The finalizer's b2: the field's extent, two zero words, and the picture's cells in it.
    void update_text_mask_constants(const bool valid_shape = true) {
      const std::array<std::uint32_t, 8u> constants {
        valid_shape ? subtitle_field_width : subtitle_field_width + 1u,
        subtitle_field_height,
        0u,
        0u,
        subtitle_content.left,
        subtitle_content.top,
        subtitle_content.right,
        subtitle_content.bottom,
      };
      context_->UpdateSubresource(
        text_mask_constants_.Get(), 0u, nullptr, constants.data(), 0u, 0u
      );
    }

    template<typename T>
    bool read_buffer(
      ID3D11Buffer *source,
      T &output,
      std::string &error
    ) {
      D3D11_BUFFER_DESC desc {};
      source->GetDesc(&desc);
      D3D11_BUFFER_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      staging_desc.StructureByteStride = 0u;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device_->CreateBuffer(&staging_desc, nullptr, &staging))) {
        error = "could not create preprocess parity staging buffer";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read preprocess parity buffer";
        return false;
      }
      static_assert(std::is_trivially_copyable_v<T>);
      if (sizeof(output) > desc.ByteWidth) {
        context_->Unmap(staging.Get(), 0u);
        error = "preprocess parity output is larger than its buffer";
        return false;
      }
      std::memcpy(std::addressof(output), mapped.pData, sizeof(output));
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    bool read_texture_u32(
      ID3D11Texture2D *source,
      std::vector<std::uint32_t> &output,
      std::string &error
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      source->GetDesc(&desc);
      D3D11_TEXTURE2D_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device_->CreateTexture2D(&staging_desc, nullptr, &staging))) {
        error = "could not create preprocess parity texture staging";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read preprocess parity texture";
        return false;
      }
      output.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
      for (UINT y = 0u; y < desc.Height; ++y) {
        std::memcpy(
          output.data() + static_cast<std::size_t>(y) * desc.Width,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          static_cast<std::size_t>(desc.Width) * sizeof(std::uint32_t)
        );
      }
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    bool read_texture_float(
      ID3D11Texture2D *source,
      std::vector<float> &output,
      std::string &error
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      source->GetDesc(&desc);
      if (desc.Format != DXGI_FORMAT_R32_FLOAT) {
        error = "fused map float texture has the wrong format";
        return false;
      }
      D3D11_TEXTURE2D_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device_->CreateTexture2D(&staging_desc, nullptr, &staging))) {
        error = "could not create fused map float staging texture";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read fused map float texture";
        return false;
      }
      output.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
      for (UINT y = 0u; y < desc.Height; ++y) {
        std::memcpy(
          output.data() + static_cast<std::size_t>(y) * desc.Width,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          static_cast<std::size_t>(desc.Width) * sizeof(float)
        );
      }
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    bool read_buffer(
      ID3D11Buffer *source,
      std::vector<float> &output,
      const std::size_t count,
      std::string &error
    ) {
      D3D11_BUFFER_DESC desc {};
      source->GetDesc(&desc);
      if (desc.ByteWidth < count * sizeof(float)) {
        error = "preprocess parity buffer is undersized";
        return false;
      }
      output.resize(count);
      D3D11_BUFFER_DESC staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0u;
      staging_desc.StructureByteStride = 0u;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device_->CreateBuffer(&staging_desc, nullptr, &staging))) {
        error = "could not create preprocess parity staging buffer";
        return false;
      }
      context_->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read preprocess parity buffer";
        return false;
      }
      std::memcpy(output.data(), mapped.pData, count * sizeof(float));
      context_->Unmap(staging.Get(), 0u);
      return true;
    }

    void update_detector_constants(
      const std::uint32_t flags,
      const std::uint32_t groups_x,
      const std::uint32_t groups_y,
      const std::uint64_t current,
      const std::uint64_t baseline,
      const std::uint64_t token,
      const std::uint64_t observation_timestamp_us,
      const std::uint32_t stream_frame_delta = 0u,
      const std::uint32_t reduce_groups = reduction_group_count,
      const std::uint32_t expected_work = 0u,
      const std::uint32_t group_count = std::numeric_limits<std::uint32_t>::max()
    ) {
      const std::array<std::uint32_t, 20> constants {
        flags,
        groups_x,
        groups_y,
        group_count == std::numeric_limits<std::uint32_t>::max() ?
          groups_x * groups_y : group_count,
        static_cast<std::uint32_t>(current),
        static_cast<std::uint32_t>(current >> 32u),
        static_cast<std::uint32_t>(baseline),
        static_cast<std::uint32_t>(baseline >> 32u),
        static_cast<std::uint32_t>(domain_tag),
        static_cast<std::uint32_t>(domain_tag >> 32u),
        static_cast<std::uint32_t>(token),
        static_cast<std::uint32_t>(token >> 32u),
        reduce_groups,
        stream_frame_delta,
        expected_work,
        expected_work == 0u ?
          0u : expected_work ^ models::near_identical_work_flags_cookie,
        static_cast<std::uint32_t>(observation_timestamp_us),
        static_cast<std::uint32_t>(observation_timestamp_us >> 32u),
        0u,
        0u,
      };
      context_->UpdateSubresource(
        detector_constants_.Get(), 0u, nullptr, constants.data(), 0u, 0u
      );
    }

    void initialize_transaction(const std::uint32_t work_flags = 0u) {
      decision_words_t initial {};
      initial[word(models::near_identical_gpu_decision_word_e::decision)] =
        static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer);
      const auto low = static_cast<std::uint32_t>(request_token);
      const auto high = static_cast<std::uint32_t>(request_token >> 32u);
      initial[word(models::near_identical_gpu_decision_word_e::request_token_low)] = low;
      initial[word(models::near_identical_gpu_decision_word_e::request_token_high)] = high;
      initial[word(models::near_identical_gpu_decision_word_e::request_token_low_cookie)] =
        low ^ models::near_identical_token_low_cookie;
      initial[word(models::near_identical_gpu_decision_word_e::request_token_high_cookie)] =
        high ^ models::near_identical_token_high_cookie;
      initial[word(models::near_identical_gpu_decision_word_e::request_magic)] =
        models::near_identical_request_magic;
      initial[word(models::near_identical_gpu_decision_word_e::request_work_flags)] =
        work_flags;
      initial[word(models::near_identical_gpu_decision_word_e::request_work_flags_cookie)] =
        work_flags == 0u ? 0u : work_flags ^ models::near_identical_work_flags_cookie;
      context_->UpdateSubresource(
        decision_buffer_.Get(), 0u, nullptr, initial.data(), 0u, 0u
      );
    }

    bool read_decision(decision_words_t &words, std::string &error) {
      context_->CopyResource(decision_staging_.Get(), decision_buffer_.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context_->Map(
            decision_staging_.Get(), 0u, D3D11_MAP_READ, 0u, &mapped
          )) || !mapped.pData) {
        error = "could not read decision buffer";
        return false;
      }
      std::memcpy(words.data(), mapped.pData, sizeof(words));
      context_->Unmap(decision_staging_.Get(), 0u);
      return true;
    }

    void unbind(const UINT srv_count, const UINT uav_count, const UINT cbuffer_count) {
      std::array<ID3D11ShaderResourceView *, 8> null_srvs {};
      std::array<ID3D11UnorderedAccessView *, 6> null_uavs {};
      std::array<ID3D11Buffer *, 4> null_constants {};
      if (srv_count != 0u) {
        context_->CSSetShaderResources(0u, srv_count, null_srvs.data());
      }
      if (uav_count != 0u) {
        context_->CSSetUnorderedAccessViews(0u, uav_count, null_uavs.data(), nullptr);
      }
      if (cbuffer_count != 0u) {
        context_->CSSetConstantBuffers(0u, cbuffer_count, null_constants.data());
      }
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11ComputeShader> preprocess_shader_;
    ComPtr<ID3D11ComputeShader> oracle_content_shader_;
    ComPtr<ID3D11ComputeShader> oracle_pad_shader_;
    ComPtr<ID3D11ComputeShader> fused_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> tiled_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> domain_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> tiled_domain_preprocess_shader_;
    ComPtr<ID3D11ComputeShader> fused_map_shader_;
    ComPtr<ID3D11ComputeShader> coordinate_shader_;
    ComPtr<ID3D11ComputeShader> resolve_shader_;
    ComPtr<ID3D11ComputeShader> finalize_shader_;
    ComPtr<ID3D11Buffer> depth_constants_;
    ComPtr<ID3D11Buffer> detector_constants_;
    ComPtr<ID3D11Buffer> v2_constants_;
    ComPtr<ID3D11Buffer> text_mask_constants_;
    ComPtr<ID3D11Buffer> source_region_constants_;
    ComPtr<ID3D11Buffer> fused_force_constants_;
    ComPtr<ID3D11Buffer> fused_compare_constants_;
    ComPtr<ID3D11Buffer> tile_buffer_;
    ComPtr<ID3D11ShaderResourceView> tile_srv_;
    ComPtr<ID3D11UnorderedAccessView> tile_uav_;
    ComPtr<ID3D11Buffer> history_owner_buffer_;
    ComPtr<ID3D11ShaderResourceView> history_owner_srv_;
    ComPtr<ID3D11UnorderedAccessView> history_owner_uav_;
    ComPtr<ID3D11Buffer> decision_buffer_;
    ComPtr<ID3D11ShaderResourceView> decision_srv_;
    ComPtr<ID3D11UnorderedAccessView> decision_uav_;
    ComPtr<ID3D11Buffer> decision_staging_;
    ComPtr<ID3D11Buffer> map_raw_buffer_;
    ComPtr<ID3D11ShaderResourceView> map_raw_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_raw_uav_;
    ComPtr<ID3D11Buffer> map_state_buffer_;
    ComPtr<ID3D11ShaderResourceView> map_state_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_state_uav_;
    ComPtr<ID3D11Buffer> map_minmax_buffer_;
    ComPtr<ID3D11ShaderResourceView> map_minmax_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_minmax_uav_;
    ComPtr<ID3D11Buffer> map_current_model_buffer_;
    ComPtr<ID3D11ShaderResourceView> map_current_model_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_current_model_uav_;
    ComPtr<ID3D11Buffer> map_health_buffer_;
    ComPtr<ID3D11ShaderResourceView> map_health_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_health_uav_;
    ComPtr<ID3D11Buffer> map_previous_model_buffer_;
    ComPtr<ID3D11ShaderResourceView> map_previous_model_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_previous_model_uav_;
    ComPtr<ID3D11Texture2D> map_exclusion_texture_;
    ComPtr<ID3D11ShaderResourceView> map_exclusion_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_exclusion_uav_;
    ComPtr<ID3D11Texture2D> map_output_texture_;
    ComPtr<ID3D11ShaderResourceView> map_output_srv_;
    ComPtr<ID3D11UnorderedAccessView> map_output_uav_;
  };

  std::vector<float> uniform_model_input(const float pixel = 0.5f) {
    constexpr std::array mean {0.485f, 0.456f, 0.406f};
    constexpr std::array stddev {0.229f, 0.224f, 0.225f};
    std::vector<float> input(3u * field_texels);
    for (UINT channel = 0u; channel < 3u; ++channel) {
      const float normalized = (pixel - mean[channel]) / stddev[channel];
      std::fill_n(
        input.begin() + static_cast<std::size_t>(channel) * field_texels,
        field_texels,
        normalized
      );
    }
    return input;
  }

  struct fused_map_inputs_t {
    std::vector<float> raw;
    std::vector<float> model_input;
    std::vector<float> depth;
    std::vector<std::uint32_t> exclusion;
  };

  fused_map_inputs_t patterned_fused_map_inputs() {
    fused_map_inputs_t inputs {
      std::vector<float>(field_texels),
      std::vector<float>(3u * field_texels),
      std::vector<float>(field_texels),
      std::vector<std::uint32_t>(field_texels),
    };
    for (UINT index = 0u; index < field_texels; ++index) {
      inputs.raw[index] = -0.5f + static_cast<float>(index % 101u) / 100.0f;
      inputs.depth[index] = 2000.5f + static_cast<float>(index);
      for (UINT plane = 0u; plane < 3u; ++plane) {
        inputs.model_input[index + plane * field_texels] =
          static_cast<float>((plane + 1u) * 100000u + index) + 0.125f;
      }
    }
    return inputs;
  }

  void add_red_pixel_delta(
    std::vector<float> &input,
    const UINT x,
    const UINT y,
    const float model_rgb_delta
  ) {
    input[y * field_width + x] += model_rgb_delta / 0.229f;
  }

  void add_first_content_pixel_deltas(
    std::vector<float> &input,
    const UINT count,
    const float model_rgb_delta
  ) {
    UINT changed = 0u;
    for (UINT y = content.top; y < content.bottom && changed < count; ++y) {
      for (UINT x = content.left; x < content.right && changed < count; ++x) {
        add_red_pixel_delta(input, x, y, model_rgb_delta);
        ++changed;
      }
    }
    ASSERT_EQ(changed, count);
  }

  tile_records_t quiet_tile_records() {
    tile_records_t records {};
    for (UINT group_y = 0u; group_y < tile_group_height; ++group_y) {
      for (UINT group_x = 0u; group_x < tile_group_width; ++group_x) {
        const UINT left = std::max(content.left, group_x * 16u);
        const UINT top = std::max(content.top, group_y * 16u);
        const UINT right = std::min(content.right, (group_x + 1u) * 16u);
        const UINT bottom = std::min(content.bottom, (group_y + 1u) * 16u);
        records[group_y * tile_group_width + group_x][0] =
          right > left && bottom > top ? (right - left) * (bottom - top) : 0u;
      }
    }
    return records;
  }

  near_identical_gpu_fixture_t::initialize_result_e initialize_fixture(
    near_identical_gpu_fixture_t &fixture,
    std::string &error
  ) {
    return fixture.initialize(error);
  }

  // Bytes 176..207 of the record are reserved and zero.
  void expect_reserved_words_zero(const decision_words_t &decision) {
    const auto begin = models::near_identical_gpu_reserved_byte_offset / sizeof(std::uint32_t);
    for (std::size_t index = begin;
         index < begin + models::near_identical_gpu_reserved_word_count;
         ++index) {
      EXPECT_EQ(decision[index], 0u) << "reserved word " << index;
    }
  }
}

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
  for (std::size_t index = word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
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

TEST(HostSbsNearIdenticalDetectorGpuTest, ReductionGroupCountMustMatchTensorShape) {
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
    input,
    input,
    health_state(),
    decision,
    error,
    reduction_group_count + 1u
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );

  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer,
    true,
    decision,
    error,
    request_token,
    reduction_group_count + 1u
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_reduce_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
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
    reduction_group_count,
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
      reduction_group_count, retired_work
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
    reduction_group_count,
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
    reduction_group_count,
    true
  )) << error;
  ASSERT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
  // A proposal prepares no band cut, whichever branch it names. The host dispatches that itself,
  // for a forced root and for one the GPU decides alike.
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision_magic)],
    models::near_identical_proposal_magic
  );
  expect_reserved_words_zero(decision);

  ASSERT_TRUE(fixture.run_detector(
    changed,
    previous,
    health_state(),
    decision,
    error,
    reduction_group_count + 1u,
    true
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
    reduction_group_count,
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
    reduction_group_count,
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
    reduction_group_count,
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
    input, input, health_state(), decision, error, reduction_group_count, 0u,
    1u, owner_observation_timestamp_us,
    owner_observation_timestamp_us + (std::uint64_t {1} << 32u) + 17u
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::decision)],
            static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse));

  // An owner at/after the current frame is never a valid comparison baseline.
  for (const auto invalid_owner : {std::uint64_t {0u}, current_frame_id, current_frame_id + 1u}) {
    ASSERT_TRUE(fixture.run_detector(
      input, input, health_state(), decision, error, reduction_group_count, 0u,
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
    reduction_group_count,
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
    reduction_group_count,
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
  const std::vector<float> raw(field_texels, 0.5f);
  fused_map_result_t owner;
  ASSERT_TRUE(fixture.run_fused_map(
    raw, owner_input.tensor, owner_input.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(),
    baseline_frame_id, owner_observation_timestamp_us, owner, error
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
             candidate.tiles, decision, error, reduction_group_count,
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

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedMapAdvancesCompleteTupleAndOwnerForValidDepth) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto inputs = patterned_fused_map_inputs();
  {
    fused_map_result_t result;
    ASSERT_TRUE(fixture.run_fused_map(
      inputs.raw,
      inputs.model_input,
      inputs.exclusion,
      health_state(),
      valid_minmax_ema,
      authenticated_mapping_state(),
      baseline_frame_id,
      owner_observation_timestamp_us,
      result,
      error,
      content,
      tile_group_width,
      tile_group_height,
      false,
      0u,
      models::near_identical_work_optional_text_mask
    )) << error;
    EXPECT_EQ(result.previous_model_input, inputs.model_input);
    ASSERT_EQ(result.owner.size(), models::near_identical_history_owner_word_count);
    EXPECT_EQ(result.owner[0], models::near_identical_history_owner_contract_tag);
    EXPECT_EQ(result.owner[1], models::near_identical_history_owner_contract_schema);
    EXPECT_EQ(result.owner[2], static_cast<std::uint32_t>(baseline_frame_id));
    EXPECT_EQ(result.owner[3], static_cast<std::uint32_t>(baseline_frame_id >> 32u));
    EXPECT_EQ(result.owner[4], static_cast<std::uint32_t>(domain_tag));
    EXPECT_EQ(result.owner[5], static_cast<std::uint32_t>(domain_tag >> 32u));
    EXPECT_EQ(result.owner[6], field_width);
    EXPECT_EQ(result.owner[7], field_height);
    EXPECT_EQ(result.owner[8], static_cast<std::uint32_t>(owner_observation_timestamp_us));
    EXPECT_EQ(
      result.owner[9], static_cast<std::uint32_t>(owner_observation_timestamp_us >> 32u)
    );
    // The last texel lives in the final partial dispatch group and proves that completion, not
    // thread (0,0)'s tag store, is the observable tuple/owner publication boundary.
    EXPECT_EQ(result.previous_model_input.back(), inputs.model_input.back());

    fused_map_result_t suppressed;
    ASSERT_TRUE(fixture.run_fused_map(
      inputs.raw, inputs.model_input, inputs.exclusion,
      health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
      owner_observation_timestamp_us, suppressed, error, content, tile_group_width,
      tile_group_height, false, 0u, 0u, true
    )) << error;
    EXPECT_EQ(suppressed.output, result.output);
    EXPECT_EQ(suppressed.owner, result.owner);
    EXPECT_EQ(suppressed.previous_model_input, std::vector<float>(inputs.model_input.size(), -73.25f));
  }
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedMapHoldsTupleAndClearsOwnerForInvalidDepth) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto inputs = patterned_fused_map_inputs();
  constexpr float held_float = -73.25f;

  const auto expect_held = [&](const std::array<float, 4> &minmax) {
    SCOPED_TRACE(::testing::Message() << "validity " << minmax[3]);
    fused_map_result_t result;
    ASSERT_TRUE(fixture.run_fused_map(
      inputs.raw, inputs.model_input, inputs.exclusion,
      health_state(), minmax, authenticated_mapping_state(), baseline_frame_id,
      owner_observation_timestamp_us, result, error
    )) << error;
    EXPECT_TRUE(std::all_of(
      result.previous_model_input.begin(), result.previous_model_input.end(),
      [held_float](const float value) { return value == held_float; }
    ));
    EXPECT_EQ(result.owner[0], 0u);
    EXPECT_EQ(result.owner[1], models::near_identical_history_owner_contract_schema);
    EXPECT_EQ(result.owner[2], static_cast<std::uint32_t>(baseline_frame_id));
  };
  expect_held(invalid_minmax_ema);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, FusedMapHistoryPrecedesCandidateValidationAndPaddingClamp) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  auto inputs = patterned_fused_map_inputs();
  inputs.raw[0] = std::numeric_limits<float>::quiet_NaN();
  auto invalid_mapping = authenticated_mapping_state();
  invalid_mapping[models::depth_coordinate_v2::renderer_authorization_bits] = 0u;
  auto invalid_tag_state = health_state();
  invalid_tag_state[sbs_adaptive_state::index(
    sbs_adaptive_state::word_e::contract_tag_bits
  )] = std::bit_cast<float>(sbs_adaptive_state::contract_tag ^ 1u);

  fused_map_result_t invalid_result;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    invalid_tag_state, valid_minmax_ema, invalid_mapping, baseline_frame_id,
    owner_observation_timestamp_us, invalid_result, error
  )) << error;
  EXPECT_EQ(invalid_result.previous_model_input, inputs.model_input);
  EXPECT_EQ(invalid_result.owner[0], 0u);
  EXPECT_TRUE(std::all_of(
    invalid_result.output.begin(), invalid_result.output.end(),
    [](const float value) { return value == 0.0f; }
  ));

  constexpr models::depth_tensor_content_rect_t padded_content {8u, 4u, 97u, 81u};
  for (UINT y = 0u; y < field_height; ++y) {
    for (UINT x = 0u; x < field_width; ++x) {
      const bool outside = x < padded_content.left || x >= padded_content.right ||
                           y < padded_content.top || y >= padded_content.bottom;
      inputs.exclusion[static_cast<std::size_t>(y) * field_width + x] = outside ? 1u : 0u;
    }
  }
  inputs.raw[0] = -0.25f;
  const std::size_t clamped_index =
    static_cast<std::size_t>(padded_content.top) * field_width + padded_content.left;
  inputs.raw[clamped_index] = 0.375f;
  fused_map_result_t padded_result;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
    owner_observation_timestamp_us, padded_result, error, padded_content
  )) << error;
  EXPECT_FLOAT_EQ(padded_result.output[0], padded_result.output[clamped_index]);
  EXPECT_FLOAT_EQ(padded_result.previous_model_input[0], inputs.model_input[0]);
  EXPECT_NE(padded_result.previous_model_input[0], inputs.model_input[clamped_index]);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, CoordinateAndZeroGroupDispatchDoNotMutateHistoryOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;
  const auto inputs = patterned_fused_map_inputs();
  constexpr float held_float = -73.25f;
  constexpr std::uint32_t held_uint = 0xa5a5c3c3u;

  const auto expect_untouched = [held_float, held_uint](const fused_map_result_t &result) {
    EXPECT_TRUE(std::all_of(
      result.previous_model_input.begin(), result.previous_model_input.end(),
      [held_float](const float value) { return value == held_float; }
    ));
    EXPECT_TRUE(std::all_of(
      result.owner.begin(), result.owner.end(),
      [held_uint](const std::uint32_t value) { return value == held_uint; }
    ));
  };

  fused_map_result_t coordinate;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
    owner_observation_timestamp_us, coordinate, error, content, tile_group_width,
    tile_group_height, true
  )) << error;
  expect_untouched(coordinate);

  fused_map_result_t zero_group;
  ASSERT_TRUE(fixture.run_fused_map(
    inputs.raw, inputs.model_input, inputs.exclusion,
    health_state(), valid_minmax_ema, authenticated_mapping_state(), baseline_frame_id,
    owner_observation_timestamp_us, zero_group, error, content, 0u, 0u, false
  )) << error;
  expect_untouched(zero_group);
  EXPECT_TRUE(std::all_of(
    zero_group.output.begin(), zero_group.output.end(),
    [held_float](const float value) { return value == held_float; }
  ));
}

TEST(HostSbsNearIdenticalDetectorGpuTest, HistoryOwnerUsesExactValidHistoryPredicate) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  const auto quiet = quiet_tile_records();
  decision_words_t decision {};
  const auto expect_owner = [&fixture, &quiet, &decision, &error](
    const std::array<float, 4> &minmax_ema,
    const models::near_identical_gpu_branch_e expected_branch
  ) {
    SCOPED_TRACE(::testing::Message()
                 << "minmax_validity=" << minmax_ema[3]);
    ASSERT_TRUE(fixture.publish_history_owner(
      baseline_frame_id,
      error,
      owner_observation_timestamp_us,
      minmax_ema
    )) << error;
    ASSERT_TRUE(fixture.resolve_seeded_tiles(quiet, decision, error)) << error;
    EXPECT_EQ(
      decision[word(models::near_identical_gpu_decision_word_e::decision)],
      static_cast<std::uint32_t>(expected_branch)
    );
  };

  expect_owner(valid_minmax_ema, models::near_identical_gpu_branch_e::reuse);
  expect_owner(invalid_minmax_ema, models::near_identical_gpu_branch_e::infer);
}

TEST(HostSbsNearIdenticalDetectorGpuTest, InvalidSuccessorClearsPreviouslyValidOwner) {
  near_identical_gpu_fixture_t fixture;
  std::string error;
  const auto initialized = initialize_fixture(fixture, error);
  if (initialized == near_identical_gpu_fixture_t::initialize_result_e::d3d_unavailable) {
    GTEST_SKIP() << error;
  }
  ASSERT_EQ(initialized, near_identical_gpu_fixture_t::initialize_result_e::ready) << error;

  // A is a valid copied owner. B has invalid depth, holds the tuple and must invalidate that
  // owner instead of leaving A authenticated under the newer tuple metadata.
  ASSERT_TRUE(fixture.publish_history_owner(
    baseline_frame_id - 1u,
    error,
    owner_observation_timestamp_us,
    valid_minmax_ema
  )) << error;
  ASSERT_TRUE(fixture.publish_history_owner(
    baseline_frame_id,
    error,
    owner_observation_timestamp_us + 1u,
    invalid_minmax_ema
  )) << error;

  // C has pixels identical to A, but B invalidated the owner proof. Skip C owner publication to
  // model the detector consuming exactly the A/B history state left by those two publications.
  const auto input_a = uniform_model_input();
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    input_a,
    input_a,
    health_state(),
    decision,
    error,
    reduction_group_count,
    0u,
    baseline_frame_id,
    owner_observation_timestamp_us,
    current_observation_timestamp_us,
    valid_minmax_ema,
    false
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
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

  // The three proof records, and the reserved words every finalizer run publishes as zero.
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

  // An inferred root: the finalizer overwrites whatever the reserved words held.
  ASSERT_TRUE(fixture.poison_reserved_words(error)) << error;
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
  ASSERT_TRUE(fixture.poison_reserved_words(error)) << error;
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

  // A malformed reuse receipt of the same request observes nothing. It holds the previous depth
  // through the same depth records as the valid reuse: the two differ in the proof records only.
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
         word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index <= word(models::near_identical_gpu_decision_word_e::reuse_grid16_padding);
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

  // A forced root has them zeroed as well.
  ASSERT_TRUE(fixture.poison_reserved_words(error)) << error;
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
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 0u);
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
         word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index <= word(models::near_identical_gpu_decision_word_e::reuse_grid16_padding);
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

  // A kept depth does not hold back the text. An authenticated reuse copies the previous depth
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
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );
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
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );

  // A stale token rejects both domains: no observation, no abstention, and the depth is held.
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
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );

  // Malformed depth authority cannot advance either half of the joint cached result.
  // The retained-field copy and frozen subtitle tuple remain coherent.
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
    reduction_group_count + 1u
  )) << error;
  expect_observation(0u, 0u, 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)],
    subtitle_tile_group_width
  );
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
      subtitle_reduction_group_count,
      true,
      mode,
      models::near_identical_receipt_magic
    )) << error;
    for (const auto field : {
           models::near_identical_gpu_decision_word_e::infer_one_x,
           models::near_identical_gpu_decision_word_e::infer_reduce_x,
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
      subtitle_reduction_group_count, false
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
  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;

  auto tiles = quiet_tile_records();
  constexpr UINT supported_tile = 0u;
  // Keep the frame-wide contrast test quiet on both sides of the 75% tile limit.
  tiles[1] = {256u, 256u, 0u, 0u};
  tiles[2] = {256u, 256u, 0u, 0u};
  tiles[supported_tile] = {256u, 192u, 192u, 0u};
  ASSERT_TRUE(fixture.resolve_seeded_tiles(tiles, decision, error)) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  tiles[supported_tile] = {256u, 193u, 193u, 0u};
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

  auto current = previous;
  add_first_content_pixel_deltas(current, 785u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  current = previous;
  add_first_content_pixel_deltas(current, 786u, 0.02f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );

  current = previous;
  // Include medium-only changes so the independent contrast limit is not the deciding one.
  add_first_content_pixel_deltas(current, 785u, 0.02f);
  add_first_content_pixel_deltas(current, 196u, 0.21f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );

  current = previous;
  add_first_content_pixel_deltas(current, 785u, 0.02f);
  add_first_content_pixel_deltas(current, 197u, 0.21f);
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
      reduction_group_count,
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
  for (UINT index = 0u; index < 192u; ++index) {
    add_red_pixel_delta(current, index % 16u, index / 16u, 0.21f);
  }
  // Keep both global limits and the contrast limit quiet to isolate the supported tile veto.
  for (UINT y = 0u; y < 16u; ++y) {
    for (UINT x = 16u; x < 48u; ++x) {
      add_red_pixel_delta(current, x, y, 0.02f);
    }
  }
  // The final content tile contains exactly one admitted texel. Its 1/1 ratio outranks 193/256,
  // but it has no local-veto authority and must not hide the supported tile.
  add_red_pixel_delta(current, 96u, 80u, 0.21f);
  decision_words_t decision {};
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::reuse)
  );
  add_red_pixel_delta(current, 0u, 12u, 0.21f);
  ASSERT_TRUE(fixture.run_detector(
    current, previous, health_state(), decision, error
  )) << error;
  EXPECT_EQ(
    decision[word(models::near_identical_gpu_decision_word_e::decision)],
    static_cast<std::uint32_t>(models::near_identical_gpu_branch_e::infer)
  );
}

TEST(HostSbsNearIdenticalDetectorGpuTest, ReceiptWritesExactIndirectShapes) {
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
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer, true, decision, error
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_reduce_x)], 42u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 1u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_grid16_y)], 6u);
  // Each limiter group owns eight adjacent columns (112) or rows (96).
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_columns_x)], 14u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_rows_x)], 12u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 0u);

  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::reuse, true, decision, error
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
  // This request asked for no text work, so a valid reuse and a malformed root agree in every
  // record: the observation records of a reuse are written only for a request that asks.
  const auto expect_no_observation = [&decision]() {
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_without_optional_one_x)], 0u);
    EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::observation_one_x)], 0u);
  };
  expect_no_observation();
  const auto valid_reuse = decision;

  ASSERT_TRUE(fixture.run_detector(input, input, health_state(), decision, error)) << error;
  ASSERT_TRUE(fixture.finalize_depth_receipt(
    models::near_identical_gpu_branch_e::infer, false, decision, error
  )) << error;
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
  expect_no_observation();
  for (std::size_t index =
         word(models::near_identical_gpu_decision_word_e::infer_reduce_x);
       index <= word(models::near_identical_gpu_decision_word_e::reuse_grid16_padding);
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
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::infer_one_x)], 0u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_x)], 7u);
  EXPECT_EQ(decision[word(models::near_identical_gpu_decision_word_e::reuse_grid16_y)], 6u);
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
  constexpr std::array<std::uint32_t, 8> expected_domain {
    1u, field_width, field_height, 0u,
    tensor_content.left, tensor_content.top, tensor_content.right, tensor_content.bottom,
  };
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
    EXPECT_EQ(direct.domain, expected_domain);
    EXPECT_EQ(tiled.domain, expected_domain);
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

  ASSERT_TRUE(fixture.publish_history_owner(
    baseline_frame_id, error, owner_observation_timestamp_us
  )) << error;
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
        << "compact-domain NCHW words changed";
      EXPECT_EQ(reference.exclusion, compact.exclusion) << "expanded compact domain changed canonical exclusion";
      EXPECT_EQ(reference.tiles, compact.tiles) << "same-dispatch compact evidence changed";
      const auto &region = test_case.source_region;
      constexpr models::depth_tensor_shape_t shape {field_width, field_height};
      const bool domain_valid = region[0u] < region[2u] && region[1u] < region[3u] &&
        region[2u] <= source_width && region[3u] <= source_height && test_case.tensor_content.valid(shape);
      const std::array<std::uint32_t, 8u> expected_domain {
        domain_valid ? 1u : 0u, field_width, field_height, 0u,
        domain_valid ? test_case.tensor_content.left : 0u, domain_valid ? test_case.tensor_content.top : 0u,
        domain_valid ? test_case.tensor_content.right : 0u, domain_valid ? test_case.tensor_content.bottom : 0u,
      };
      EXPECT_EQ(compact.domain, expected_domain) << "producer must overwrite every descriptor word, including invalid domains";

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
        reduction_group_count,
        tile_group_width,
        tile_group_height,
        tile_group_count - 1u
      )) << error;
      ASSERT_TRUE(fixture.resolve_seeded_tiles(
        fused.tiles,
        fused_malformed,
        error,
        reduction_group_count,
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

TEST(HostSbsNearIdenticalDetectorGpuTest, CompactPreprocessDomainPreservesForceReservedFaultAndZeroDispatch) {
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
  // This padded source spans many groups. Poison the output descriptor before every
  // dispatch; comparison must use each producer lane's result, not another group's store.
  for (const bool tiled : {false, true}) {
    for (const bool evidence : {false, true}) {
      for (const bool reserved_fault : {false, true}) {
        SCOPED_TRACE(tiled);
        SCOPED_TRACE(evidence);
        SCOPED_TRACE(reserved_fault);
        near_identical_gpu_fixture_t::preprocess_result_t legacy, compact;
        ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
          true, source, source_width, source_height, region, padded, previous,
          legacy, error, evidence, tiled, false, false, reserved_fault
        )) << error;
        ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
          true, source, source_width, source_height, region, padded, previous,
          compact, error, evidence, tiled, true, false, reserved_fault
        )) << error;
        ASSERT_EQ(legacy.tensor.size(), compact.tensor.size());
        EXPECT_EQ(std::memcmp(legacy.tensor.data(), compact.tensor.data(), legacy.tensor.size() * sizeof(float)), 0);
        EXPECT_EQ(legacy.exclusion, compact.exclusion);
        EXPECT_EQ(legacy.tiles, compact.tiles);
        const std::array<std::uint32_t, 8u> expected_domain {
          reserved_fault ? 0u : 1u, field_width, field_height, 0u,
          reserved_fault ? 0u : padded.left, reserved_fault ? 0u : padded.top,
          reserved_fault ? 0u : padded.right, reserved_fault ? 0u : padded.bottom,
        };
        EXPECT_EQ(compact.domain, expected_domain);
      }
    }
    near_identical_gpu_fixture_t::preprocess_result_t held;
    ASSERT_TRUE(fixture.run_preprocess_and_tile_evidence(
      true, source, source_width, source_height, region, padded, previous,
      held, error, true, tiled, true, true
    )) << error;
    std::array<std::uint32_t, 8u> poison;
    poison.fill(0xa5a5a5a5u);
    EXPECT_EQ(held.domain, poison) << "Zero groups cannot manufacture a fresh domain publication";
    EXPECT_TRUE(std::ranges::all_of(held.tensor, [](float value) { return std::bit_cast<std::uint32_t>(value) == 0u; }));
    for (const auto &tile : held.tiles)
      EXPECT_EQ(tile, (tile_evidence_t {0xa5a5a5a5u, 0x5a5a5a5au, 0xdeadbeefu, 0xffffffffu}));
  }
}
