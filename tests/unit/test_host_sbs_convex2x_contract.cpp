/**
 * @file tests/unit/test_host_sbs_convex2x_contract.cpp
 * @brief Pure shape and named-I/O tests for the frozen convex-2x integration boundary.
 */

#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/resolution.h>
#include <src/model_manager.h>
#include <src/prod_zipdepth_convex2x.h>
#include <src/video_depth_estimator.h>

#include <array>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>

namespace {

  TEST(HostSbsConvex2xContract, DoublesEveryAuthenticatedProductionShape) {
    using models::depth_tensor_shape_t;
    constexpr std::array coarse_shapes {
      depth_tensor_shape_t {770, 434},
      depth_tensor_shape_t {1022, 434},
      depth_tensor_shape_t {1036, 434},
      depth_tensor_shape_t {434, 770},
      depth_tensor_shape_t {434, 1022},
      depth_tensor_shape_t {434, 1036},
      depth_tensor_shape_t {574, 434},
      depth_tensor_shape_t {616, 434},
      depth_tensor_shape_t {630, 434},
      depth_tensor_shape_t {658, 434},
      depth_tensor_shape_t {700, 434},
      depth_tensor_shape_t {868, 434},
      depth_tensor_shape_t {938, 434},
      depth_tensor_shape_t {966, 434},
      depth_tensor_shape_t {980, 434},
      depth_tensor_shape_t {434, 574},
      depth_tensor_shape_t {434, 616},
      depth_tensor_shape_t {434, 630},
      depth_tensor_shape_t {434, 658},
      depth_tensor_shape_t {434, 700},
      depth_tensor_shape_t {434, 868},
      depth_tensor_shape_t {434, 938},
      depth_tensor_shape_t {434, 966},
      depth_tensor_shape_t {434, 980},
      depth_tensor_shape_t {434, 434},
    };
    for (const auto coarse : coarse_shapes) {
      const auto refined = models::host_sbs_convex2x_field_shape(coarse);
      ASSERT_TRUE(refined.has_value());
      EXPECT_EQ(refined->width, 2 * coarse.width);
      EXPECT_EQ(refined->height, 2 * coarse.height);
      EXPECT_TRUE(
        models::prod_zipdepth_convex2x::live_geometry_shape_relation(
          static_cast<std::uint32_t>(coarse.width),
          static_cast<std::uint32_t>(coarse.height),
          static_cast<std::uint32_t>(refined->width),
          static_cast<std::uint32_t>(refined->height)
        )
      );
    }
  }

  TEST(HostSbsConvex2xContract, RejectsUnauthenticatedShapesAndRelations) {
    EXPECT_FALSE(models::host_sbs_convex2x_field_shape({1008, 434}));
    EXPECT_FALSE(models::host_sbs_convex2x_field_shape({0, 434}));
    EXPECT_NE(
      models::host_sbs_convex2x_field_shape({770, 434}),
      (models::depth_tensor_shape_t {1540, 867})
    );
  }

  TEST(HostSbsConvex2xContract, DoublesOddContentEdgesWithoutRefitting) {
    constexpr models::depth_tensor_shape_t coarse_shape {770, 434};
    constexpr models::depth_tensor_content_rect_t coarse {17u, 9u, 752u, 421u};
    const auto refined = models::host_sbs_convex2x_content_rect(
      coarse, coarse_shape
    );
    ASSERT_TRUE(refined.has_value());
    EXPECT_EQ(
      *refined,
      (models::depth_tensor_content_rect_t {34u, 18u, 1504u, 842u})
    );
    const auto refined_shape = models::host_sbs_convex2x_field_shape(coarse_shape);
    ASSERT_TRUE(refined_shape.has_value());
    EXPECT_TRUE(refined->valid(*refined_shape));
    EXPECT_EQ(
      static_cast<std::uint64_t>(coarse.left) * refined_shape->width,
      static_cast<std::uint64_t>(refined->left) * coarse_shape.width
    );
    EXPECT_EQ(
      static_cast<std::uint64_t>(coarse.bottom) * refined_shape->height,
      static_cast<std::uint64_t>(refined->bottom) * coarse_shape.height
    );
  }

  TEST(HostSbsConvex2xContract, RejectsInvalidContent) {
    EXPECT_FALSE(models::host_sbs_convex2x_content_rect(
      {0u, 0u, 771u, 434u}, {770, 434}
    ));
    EXPECT_FALSE(models::host_sbs_convex2x_content_rect(
      {0u, 0u, 770u, 434u}, {1008, 434}
    ));
  }

  TEST(HostSbsConvex2xContract, RefinedRealizationDoesNotChangeAnalysisDomain) {
    models::depth_input_region_t first {
      .source_width = 3840u,
      .source_height = 2160u,
      .left = 101u,
      .top = 77u,
      .right = 2021u,
      .bottom = 1157u,
      .tensor_content = {0u, 0u, 770u, 433u},
      .analysis_generation = 9u,
      .authority = models::depth_analysis_authority_e::foreground_client,
    };
    const auto refined = models::host_sbs_convex2x_content_rect(
      first.tensor_content, {770, 434}
    );
    ASSERT_TRUE(refined.has_value());
    const auto second = first;
    EXPECT_TRUE(first.same_analysis_domain(second));
    EXPECT_EQ(*refined, (models::depth_tensor_content_rect_t {0u, 0u, 1540u, 866u}));
  }

  TEST(HostSbsConvex2xContract, ClassifiesOnlyExactNamedIoSets) {
    using enum models::prod_zipdepth_convex2x::engine_io_e;
    using models::prod_zipdepth_convex2x::classify_named_io;
    EXPECT_EQ(
      classify_named_io(2u, true, true),
      production_dav2_zipdepth_convex2x
    );
    EXPECT_EQ(classify_named_io(3u, true, true), invalid);
    EXPECT_EQ(classify_named_io(2u, true, false), invalid);
    EXPECT_EQ(classify_named_io(2u, false, true), invalid);
  }

  TEST(HostSbsConvex2xContract, FreezesOneHighPointProfilePerProductionShape) {
    using namespace models::prod_zipdepth_convex2x;
    static_assert(fixed_profile_shapes.size() == 25u);
    constexpr std::array expected {
      high_shape_t {1540u, 868u},
      high_shape_t {2044u, 868u},
      high_shape_t {2072u, 868u},
      high_shape_t {868u, 1540u},
      high_shape_t {868u, 2044u},
      high_shape_t {868u, 2072u},
      high_shape_t {1148u, 868u},
      high_shape_t {1232u, 868u},
      high_shape_t {1260u, 868u},
      high_shape_t {1316u, 868u},
      high_shape_t {1400u, 868u},
      high_shape_t {1736u, 868u},
      high_shape_t {1876u, 868u},
      high_shape_t {1932u, 868u},
      high_shape_t {1960u, 868u},
      high_shape_t {868u, 1148u},
      high_shape_t {868u, 1232u},
      high_shape_t {868u, 1260u},
      high_shape_t {868u, 1316u},
      high_shape_t {868u, 1400u},
      high_shape_t {868u, 1736u},
      high_shape_t {868u, 1876u},
      high_shape_t {868u, 1932u},
      high_shape_t {868u, 1960u},
      high_shape_t {868u, 868u},
    };
    EXPECT_EQ(fixed_profile_shapes, expected);
    for (std::uint32_t index = 0u; index < fixed_profile_shapes.size(); ++index) {
      const auto shape = fixed_profile_shapes[index];
      EXPECT_EQ(fixed_profile_index(shape.width, shape.height), index);
    }
    EXPECT_FALSE(fixed_profile_index(434u, 434u));
    EXPECT_EQ(fixed_profile_index(868u, 868u), 24u);
    EXPECT_FALSE(fixed_profile_index(1540u, 870u));
  }

  TEST(HostSbsConvex2xContract, EveryProfileFitsCheckedHighGridCapacities) {
    using namespace models::prod_zipdepth_convex2x;
    constexpr std::array expected_tile_counts {
      5335u, 7040u, 7150u, 5335u, 7040u, 7150u,
      3960u, 4235u, 4345u, 4565u, 4840u, 5995u, 6490u, 6655u, 6765u,
      3960u, 4235u, 4345u, 4565u, 4840u, 5995u, 6490u, 6655u, 6765u,
      3025u,
    };
    static_assert(expected_tile_counts.size() == fixed_profile_shapes.size());
    std::uint32_t observed_maximum = 0u;
    for (std::size_t index = 0u; index < fixed_profile_shapes.size(); ++index) {
      const auto shape = fixed_profile_shapes[index];
      const auto layout = models::detail::checked_near_identical_tile_layout(
        shape.width, shape.height
      );
      ASSERT_TRUE(layout);
      EXPECT_EQ(layout->group_count, expected_tile_counts[index]);
      EXPECT_EQ(layout->group_count, near_identical_tile_group_count(shape));
      EXPECT_EQ(layout->word_count, 4u * layout->group_count);
      EXPECT_EQ(layout->byte_count, 16u * layout->group_count);
      EXPECT_LE(layout->group_width, 65535u);
      EXPECT_LE(layout->group_height, 65535u);
      EXPECT_LE(shape.width, 65535u);
      EXPECT_LE(shape.height, 65535u);
      observed_maximum = std::max(observed_maximum, layout->group_count);
    }
    EXPECT_EQ(observed_maximum, near_identical_max_tile_group_count);
    EXPECT_EQ(observed_maximum, 7150u);
    EXPECT_TRUE(models::fused_depth_profile_contracts_match);
    EXPECT_FALSE(models::detail::checked_near_identical_tile_layout(0u, 868u));
    EXPECT_FALSE(models::detail::checked_near_identical_tile_layout(
      std::numeric_limits<std::uint32_t>::max(),
      std::numeric_limits<std::uint32_t>::max()
    ));
  }

  TEST(HostSbsConvex2xContract, FreezesCompositeAndEmbeddedModelIdentity) {
    using namespace models::prod_zipdepth_convex2x;
    EXPECT_EQ(contract_schema, 2u);
    EXPECT_EQ(
      logical_model,
      "prod_dav2_zipdepth_c2x_high_opset18"
    );
    EXPECT_EQ(
      engine_recipe,
      "trt-25high-point-l5-v4"
    );
    EXPECT_EQ(
      dav2_onnx_sha256,
      "2df6223f206b5164e21f664ace61dabeb9bb6a49b8b5a3e00510b4807d0f5b04"
    );
    EXPECT_EQ(
      fused_onnx_sha256,
      "158b03d59f055c2d5e1d8ab3e2956aa53280e4986b8ce1d08d0b551dc7079f91"
    );
  }

  TEST(HostSbsConvex2xContract, LocalCompositeIsMandatoryAndAuthenticated) {
    using models::detail::composite_depth_asset_is_authenticated;

    EXPECT_FALSE(composite_depth_asset_is_authenticated(false, false, false));
    EXPECT_TRUE(composite_depth_asset_is_authenticated(true, true, true));
    EXPECT_FALSE(composite_depth_asset_is_authenticated(true, true, false));
    EXPECT_FALSE(composite_depth_asset_is_authenticated(true, false, false));
    EXPECT_FALSE(composite_depth_asset_is_authenticated(true, false, true));
  }

  TEST(HostSbsConvex2xContract, PadsOnlyTensorRtOutputStorageTo512Bytes) {
    using models::detail::checked_tensorrt_output_allocation_bytes;
    EXPECT_EQ(models::detail::tensorrt_output_allocation_alignment, 512u);

    constexpr std::size_t coarse_logical = 770u * 434u * sizeof(float);
    constexpr std::size_t refined_logical = 1540u * 868u * sizeof(float);
    const auto coarse = checked_tensorrt_output_allocation_bytes(coarse_logical);
    const auto refined = checked_tensorrt_output_allocation_bytes(refined_logical);
    ASSERT_TRUE(coarse);
    ASSERT_TRUE(refined);
    EXPECT_EQ(coarse_logical, 1'336'720u);
    EXPECT_EQ(*coarse, 1'336'832u);
    EXPECT_EQ(refined_logical, 5'346'880u);
    EXPECT_EQ(*refined, 5'347'328u);
    const auto already_aligned =
      checked_tensorrt_output_allocation_bytes(1024u);
    ASSERT_TRUE(already_aligned);
    EXPECT_EQ(*already_aligned, 1024u);
    EXPECT_FALSE(checked_tensorrt_output_allocation_bytes(
      std::numeric_limits<std::size_t>::max()
    ));
  }

  TEST(DepthCoordinateV2ShapeTest, StandardSourceAspectsFitEveryAuthenticatedTensorShape) {
    namespace v2 = models::depth_coordinate_v2;
    const auto &calibration = v2::model_calibrations.front();
    struct shape_case_t {
      std::uint32_t source_width;
      std::uint32_t source_height;
      int tensor_width;
      int tensor_height;
    };
    constexpr std::array cases {
      shape_case_t {3840u, 2160u, 770, 434},
      shape_case_t {5120u, 2160u, 1022, 434},
      shape_case_t {3840u, 1600u, 1036, 434},
      shape_case_t {2160u, 3840u, 434, 770},
      shape_case_t {2160u, 5120u, 434, 1022},
      shape_case_t {1600u, 3840u, 434, 1036},
      shape_case_t {2048u, 1536u, 574, 434},
      shape_case_t {2388u, 1668u, 616, 434},
      shape_case_t {2360u, 1640u, 630, 434},
      shape_case_t {2160u, 1440u, 658, 434},
      shape_case_t {1920u, 1200u, 700, 434},
      shape_case_t {2160u, 1080u, 868, 434},
      shape_case_t {2340u, 1080u, 938, 434},
      shape_case_t {2400u, 1080u, 966, 434},
      shape_case_t {2424u, 1080u, 980, 434},
      shape_case_t {1536u, 2048u, 434, 574},
      shape_case_t {1668u, 2388u, 434, 616},
      shape_case_t {1640u, 2360u, 434, 630},
      shape_case_t {1440u, 2160u, 434, 658},
      shape_case_t {1200u, 1920u, 434, 700},
      shape_case_t {1080u, 2160u, 434, 868},
      shape_case_t {1080u, 2340u, 434, 938},
      shape_case_t {1080u, 2400u, 434, 966},
      shape_case_t {1080u, 2424u, 434, 980},
      shape_case_t {1080u, 1080u, 434, 434},
    };
    static_assert(cases.size() == 25u);

    for (const auto &test_case : cases) {
      SCOPED_TRACE(
        std::to_string(test_case.source_width) + "x" +
        std::to_string(test_case.source_height)
      );
      const auto fitted = models::fit_depth_tensor_shape(
        test_case.source_width,
        test_case.source_height,
        432,
        4.0f
      );
      EXPECT_EQ(fitted.width, test_case.tensor_width);
      EXPECT_EQ(fitted.height, test_case.tensor_height);
      EXPECT_TRUE(v2::model_calibration_supports_shape(
        calibration,
        static_cast<std::uint32_t>(fitted.width),
        static_cast<std::uint32_t>(fitted.height)
      ));
    }

    EXPECT_EQ(
      models::fit_depth_tensor_shape(0u, 2160u, 432, 4.0f),
      models::depth_tensor_shape_t {}
    );
    EXPECT_EQ(
      models::fit_depth_tensor_shape(3840u, 0u, 432, 4.0f),
      models::depth_tensor_shape_t {}
    );
  }

}  // namespace
