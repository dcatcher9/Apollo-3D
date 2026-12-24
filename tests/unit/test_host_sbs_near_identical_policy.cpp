/**
 * @file tests/unit/test_host_sbs_near_identical_policy.cpp
 * @brief The near-identical detector contracts read from the sources as text.
 */
#include <gtest/gtest.h>

#include "test_estimator_sources.h"

#include <src/cuda_conditional_graph.h>
#include <src/host_sbs/shader_cache.h>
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
  auto estimator = read_video_depth_estimator_sources();
  const auto cache = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/host_sbs/shader_cache.cpp"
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
  std::string estimator = read_video_depth_estimator_sources();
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
  std::string estimator = read_video_depth_estimator_sources();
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
  auto estimator = read_video_depth_estimator_sources();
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
    std::pair {std::string_view {"depth_coordinate_v2_pad"},
               std::string_view {"depth_coordinate_v2_pad_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_map"},
               std::string_view {"depth_coordinate_v2_map_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_map_compact"},
               std::string_view {"depth_coordinate_v2_map_compact_cs"}},
    std::pair {std::string_view {"depth_coordinate_v2_relief"},
               std::string_view {"depth_coordinate_v2_relief_cs"}},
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
    std::pair {std::string_view {"host_sbs_text_identity"},
               std::string_view {"text_identity_cs"}},
    std::pair {std::string_view {"host_sbs_text_mask_resolve"},
               std::string_view {"text_mask_cs"}},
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
    } else if (spec == "depth_coordinate_v2_relief") {
      output_token = "\n        volume ? " + output_address + " : nullptr,";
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
  auto estimator = read_video_depth_estimator_sources();
  const auto executor = read(
    std::string {SUNSHINE_SOURCE_DIR} + "/src/host_sbs/v2_gpu_executor.cpp"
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
  EXPECT_NE(estimator.find("near_identical_transaction.dispatch"), std::string::npos);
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
  const std::string_view refresh_assignment = "gpu_undecided_requires_force_infer_refresh = true;";
  std::size_t refresh_assignments = 0u;
  for (auto at = estimator.find(refresh_assignment); at != std::string::npos; at = estimator.find(refresh_assignment, at + 1u)) {
    ++refresh_assignments;
  }
  EXPECT_EQ(refresh_assignments, 4u)
    << "Repair only a rejected current remap, pad protocol switch, window multiplier change or CUDA signature change";
  // Entering or leaving independent Volume changes the coordinate floor.
  // Moving the slider within that protocol must stay eligible for raw reuse.
  const auto protocol = estimator.find("if (independent != (parallax_v2_pop.volume_percent() >= 0)) {");
  ASSERT_NE(protocol, std::string::npos);
  EXPECT_LT(estimator.find(refresh_assignment, protocol), estimator.find('}', protocol));
  const auto pad_change = estimator.find("if (pad_changed) {", protocol);
  ASSERT_NE(pad_change, std::string::npos);
  EXPECT_GT(estimator.find(refresh_assignment, pad_change), estimator.find('}', pad_change));
  const auto rejected = estimator.find("remap_prior_gain != 0.f && publication_is_current(result.rejected[i])");
  ASSERT_NE(rejected, std::string::npos);
  EXPECT_LT(estimator.find(refresh_assignment, rejected), estimator.find("invalidate_publication();", rejected));
  EXPECT_NE(estimator.find("pad_remap_pending = true;"), std::string::npos);
  EXPECT_NE(estimator.find("pad_remap_pending && accepted_submission_class == submission_class_e::gpu_undecided"),
            std::string::npos);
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
  EXPECT_NE(trace_body.find("context->CSSetShaderResources(0u, 2u, null_inputs);", trace_dispatch),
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
  // The extra u0 is strictly D3D-only. CUDA's original transaction stays at u3.
  EXPECT_NE(
    finalizer_body.find(
      "ID3D11UnorderedAccessView *outputs[4] = {\n"
      "        pad_dispatch_uav.Get(),\n"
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
  EXPECT_EQ(fused_map.find("register(t6)"), std::string::npos);
  EXPECT_EQ(executor.find("command.volume_coefficients,"), std::string::npos);
  EXPECT_NE(executor.find("CSSetShaderResources(0u, 6u, map_inputs)"), std::string::npos);
  EXPECT_NE(fused_map.find("ReliefGuide : register(u3)"), std::string::npos);
  EXPECT_NE(executor.find("CSSetUnorderedAccessViews(0u, 4u, map_outputs"), std::string::npos);
  EXPECT_NE(executor.find("relief ? command.vertical_conditioned_output : command.candidate_output"), std::string::npos);
  EXPECT_NE(executor.find("auto dispatch = command.map_dispatch;"), std::string::npos);
  EXPECT_NE(executor.find("record_validated_dispatch(context, dispatch);"), std::string::npos);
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
