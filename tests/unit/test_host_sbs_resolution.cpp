/**
 * @file tests/unit/test_host_sbs_resolution.cpp
 * @brief Fast, CPU-only checks for Host SBS V2 resolution preflight.
 */
#include "../tests_common.h"

#include <array>
#include <cstdint>
#include <limits>
#include <src/host_sbs/resolution.h>

TEST(HostSbsResolutionTest, EveryStandardMoonlight3dChoiceMapsToAuthenticatedShape) {
  struct resolution_case_t {
    std::uint32_t source_width;
    std::uint32_t source_height;
    int depth_width;
    int depth_height;
  };
  constexpr std::array cases {
    resolution_case_t {1920u, 1080u, 770, 434},
    resolution_case_t {2560u, 1440u, 770, 434},
    resolution_case_t {3840u, 2160u, 770, 434},
    resolution_case_t {2560u, 1080u, 1022, 434},
    resolution_case_t {3440u, 1440u, 1036, 434},
    resolution_case_t {5120u, 2160u, 1022, 434},
    resolution_case_t {1080u, 1920u, 434, 770},
    resolution_case_t {1440u, 2560u, 434, 770},
    resolution_case_t {2160u, 3840u, 434, 770},
    resolution_case_t {1080u, 2560u, 434, 1022},
    resolution_case_t {1440u, 3440u, 434, 1036},
    resolution_case_t {2160u, 5120u, 434, 1022},
    resolution_case_t {2160u, 1080u, 868, 434},
    resolution_case_t {2340u, 1080u, 938, 434},
    resolution_case_t {2400u, 1080u, 966, 434},
    resolution_case_t {2424u, 1080u, 980, 434},
    resolution_case_t {1920u, 1200u, 700, 434},
    resolution_case_t {2560u, 1600u, 700, 434},
    resolution_case_t {2048u, 1536u, 574, 434},
    resolution_case_t {2732u, 2048u, 574, 434},
    resolution_case_t {2160u, 1440u, 658, 434},
    resolution_case_t {2360u, 1640u, 630, 434},
    resolution_case_t {2388u, 1668u, 616, 434},
    resolution_case_t {2420u, 1668u, 630, 434},
    resolution_case_t {1080u, 2160u, 434, 868},
    resolution_case_t {1080u, 2340u, 434, 938},
    resolution_case_t {1080u, 2400u, 434, 966},
    resolution_case_t {1080u, 2424u, 434, 980},
    resolution_case_t {1200u, 1920u, 434, 700},
    resolution_case_t {1600u, 2560u, 434, 700},
    resolution_case_t {1536u, 2048u, 434, 574},
    resolution_case_t {2048u, 2732u, 434, 574},
    resolution_case_t {1440u, 2160u, 434, 658},
    resolution_case_t {1640u, 2360u, 434, 630},
    resolution_case_t {1668u, 2388u, 434, 616},
    resolution_case_t {1668u, 2420u, 434, 630},
    resolution_case_t {1080u, 1080u, 434, 434},
  };
  static_assert(cases.size() == 37u);

  for (const auto &test_case : cases) {
    SCOPED_TRACE(
      std::to_string(test_case.source_width) + "x" +
      std::to_string(test_case.source_height)
    );
    const auto fitted = models::fit_host_sbs_v2_depth_tensor_shape(
      test_case.source_width,
      test_case.source_height
    );
    EXPECT_EQ(fitted.width, test_case.depth_width);
    EXPECT_EQ(fitted.height, test_case.depth_height);
    EXPECT_TRUE(models::host_sbs_v2_depth_shape_is_authenticated(fitted));
    EXPECT_TRUE(models::host_sbs_v2_source_resolution_is_supported(
      test_case.source_width,
      test_case.source_height
    ));
    EXPECT_TRUE(models::host_sbs_v2_source_resolution_rejection_reason(
      test_case.source_width,
      test_case.source_height
    ).empty());
  }
}

TEST(HostSbsResolutionTest, AdmitsEveryAuthenticatedCoarseSubtitleField) {
  struct geometry_case_t {
    std::uint32_t source_width;
    std::uint32_t source_height;
    int field_width;
    int field_height;
  };
  constexpr std::array cases {
    geometry_case_t {1920u, 1080u, 770, 434},
    geometry_case_t {2560u, 1440u, 770, 434},
    geometry_case_t {3840u, 2160u, 770, 434},
    geometry_case_t {2560u, 1080u, 1022, 434},
    geometry_case_t {3440u, 1440u, 1036, 434},
    geometry_case_t {5120u, 2160u, 1022, 434},
    geometry_case_t {1080u, 1920u, 434, 770},
    geometry_case_t {1440u, 2560u, 434, 770},
    geometry_case_t {2160u, 3840u, 434, 770},
    geometry_case_t {1080u, 2560u, 434, 1022},
    geometry_case_t {1440u, 3440u, 434, 1036},
    geometry_case_t {2160u, 5120u, 434, 1022},
    geometry_case_t {1080u, 1080u, 434, 434},
  };
  const auto whole = [](const int width, const int height) {
    return models::depth_tensor_content_rect_t {
      0u, 0u, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
    };
  };

  for (const auto &test_case : cases) {
    SCOPED_TRACE(
      std::to_string(test_case.source_width) + "x" +
      std::to_string(test_case.source_height)
    );
    EXPECT_TRUE(models::subtitle_analysis_field_valid(
      test_case.source_width,
      test_case.source_height,
      {test_case.field_width, test_case.field_height},
      whole(test_case.field_width, test_case.field_height)
    ));
    // Every admitted source has the whole picture as the mask's band.
    EXPECT_EQ(
      models::text_mask_source_crop_height(test_case.source_width, test_case.source_height),
      test_case.source_height
    );
  }

  EXPECT_FALSE(models::subtitle_analysis_field_valid(1920u, 1080u, {1008, 434}, whole(1008, 434)));
  EXPECT_FALSE(models::subtitle_analysis_field_valid(0u, 1080u, {770, 434}, whole(770, 434)));
  EXPECT_FALSE(models::subtitle_analysis_field_valid(1920u, 0u, {770, 434}, whole(770, 434)));
}

TEST(HostSbsResolutionTest, AdmitsAllExactConvex2xSubtitleFields) {
  struct geometry_case_t {
    std::uint32_t source_width;
    std::uint32_t source_height;
    int field_width;
    int field_height;
  };
  constexpr std::array cases {
    geometry_case_t {1920u, 1080u, 1540, 868},
    geometry_case_t {2560u, 1080u, 2044, 868},
    geometry_case_t {3440u, 1440u, 2072, 868},
    geometry_case_t {1080u, 1920u, 868, 1540},
    geometry_case_t {1080u, 2560u, 868, 2044},
    geometry_case_t {1440u, 3440u, 868, 2072},
    geometry_case_t {2048u, 1536u, 1148, 868},
    geometry_case_t {2388u, 1668u, 1232, 868},
    geometry_case_t {2360u, 1640u, 1260, 868},
    geometry_case_t {2160u, 1440u, 1316, 868},
    geometry_case_t {1920u, 1200u, 1400, 868},
    geometry_case_t {2160u, 1080u, 1736, 868},
    geometry_case_t {2340u, 1080u, 1876, 868},
    geometry_case_t {2400u, 1080u, 1932, 868},
    geometry_case_t {2424u, 1080u, 1960, 868},
    geometry_case_t {1536u, 2048u, 868, 1148},
    geometry_case_t {1668u, 2388u, 868, 1232},
    geometry_case_t {1640u, 2360u, 868, 1260},
    geometry_case_t {1440u, 2160u, 868, 1316},
    geometry_case_t {1200u, 1920u, 868, 1400},
    geometry_case_t {1080u, 2160u, 868, 1736},
    geometry_case_t {1080u, 2340u, 868, 1876},
    geometry_case_t {1080u, 2400u, 868, 1932},
    geometry_case_t {1080u, 2424u, 868, 1960},
    geometry_case_t {1080u, 1080u, 868, 868},
  };
  static_assert(cases.size() == 25u);
  for (const auto &test_case : cases) {
    const models::depth_tensor_shape_t field {
      test_case.field_width, test_case.field_height,
    };
    const models::depth_tensor_content_rect_t content {
      0u,
      0u,
      static_cast<std::uint32_t>(test_case.field_width),
      static_cast<std::uint32_t>(test_case.field_height),
    };
    EXPECT_TRUE(models::subtitle_analysis_field_valid(
      test_case.source_width, test_case.source_height, field, content
    )) << test_case.field_width << "x" << test_case.field_height;
  }

  EXPECT_FALSE(models::subtitle_analysis_field_valid(
    1920u, 1080u, {1542, 868}, {0u, 0u, 1542u, 868u}
  )) << "the live-field allowlist must not become a generic 2x shape predicate";
}

TEST(HostSbsResolutionTest, UsesTensorAuthenticationInsteadOfAStreamSizeAllowlist) {
  // A smaller 16:9 custom stream is safe because it produces the same authenticated 770x434
  // tensor as the standard 1080p/1440p/4K choices.
  EXPECT_EQ(
    models::fit_host_sbs_v2_depth_tensor_shape(1280u, 720u),
    (models::depth_tensor_shape_t {770, 434})
  );
  EXPECT_TRUE(models::host_sbs_v2_source_resolution_is_supported(1280u, 720u));
  EXPECT_TRUE(models::host_sbs_v2_source_resolution_is_supported(1280u, 800u));
  EXPECT_TRUE(models::host_sbs_v2_source_resolution_is_supported(800u, 1280u));

  // These valid stream rasters fit uncalibrated tensor shapes and must therefore be rejected
  // before Host SBS creates an estimator or silently settles on terminal-flat output.
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(1920u, 1536u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(3840u, 1080u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(640u, 360u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(0u, 2160u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(3840u, 0u));

  // A huge raster can fit the same calibrated tensor aspect, but exact-area preprocessing scales
  // with source pixels. Keep live work bounded to the largest shipped 5K ultrawide choice.
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(7680u, 4320u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(5121u, 2160u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(2160u, 5121u));
  EXPECT_TRUE(models::host_sbs_v2_source_resolution_is_supported(3325u, 3325u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(3326u, 3326u));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(4096u, 4096u));

  EXPECT_EQ(
    models::host_sbs_v2_source_resolution_rejection_reason(7680u, 4320u),
    "source raster exceeds the exact-area preprocessing budget"
  );
  EXPECT_EQ(
    models::host_sbs_v2_source_resolution_rejection_reason(1920u, 1536u),
    "fitted depth tensor is not authenticated"
  );
  EXPECT_EQ(
    models::host_sbs_v2_source_resolution_rejection_reason(0u, 2160u),
    "source extent is empty"
  );
}

TEST(HostSbsResolutionTest, DatasetBoundaryRastersUseNativePatchRounding) {
  // At these half-patch boundaries a double-precision fit chooses another profile.
  EXPECT_EQ(models::fit_host_sbs_v2_depth_tensor_shape(992u, 1776u), (models::depth_tensor_shape_t {434, 770}));
  EXPECT_EQ(models::fit_host_sbs_v2_depth_tensor_shape(2224u, 992u), (models::depth_tensor_shape_t {980, 434}));
  EXPECT_EQ(models::fit_host_sbs_v2_depth_tensor_shape(992u, 1744u), (models::depth_tensor_shape_t {434, 756}));
  EXPECT_FALSE(models::host_sbs_v2_source_resolution_is_supported(992u, 1744u));
}

TEST(HostSbsResolutionTest, LetterboxesMeasuredWindowWithoutCroppingIt) {
  const models::depth_source_rect_t video {820u, 510u, 2471u, 1439u};
  const auto plan = models::plan_host_sbs_v2_video_region(
    video,
    3840u,
    2160u,
    {770, 434}
  );
  ASSERT_TRUE(plan);
  EXPECT_EQ(plan->tensor_shape, (models::depth_tensor_shape_t {770, 434}));
  EXPECT_EQ(plan->source_rect, video);
  EXPECT_GT(plan->padded_area_fraction, 0.0f);
  EXPECT_TRUE(plan->tensor_content.valid(plan->tensor_shape));
  EXPECT_TRUE(
    plan->tensor_content.left > 0u || plan->tensor_content.top > 0u ||
    plan->tensor_content.right < plan->tensor_shape.width ||
    plan->tensor_content.bottom < plan->tensor_shape.height
  );
}

TEST(HostSbsResolutionTest, KeepsAnExactTensorAspectRectangle) {
  const models::depth_source_rect_t video {100u, 200u, 1640u, 1068u};
  const auto plan = models::plan_host_sbs_v2_video_region(
    video,
    3840u,
    2160u,
    {770, 434}
  );
  ASSERT_TRUE(plan);
  EXPECT_EQ(plan->source_rect, video);
  EXPECT_TRUE(plan->tensor_content.full(plan->tensor_shape));
  EXPECT_FLOAT_EQ(plan->padded_area_fraction, 0.0f);
}

TEST(HostSbsResolutionTest, KeepsAFullCaptureVideoOnTheOrdinaryFullFrameRoute) {
  EXPECT_FALSE(models::plan_host_sbs_v2_video_region(
    {0u, 0u, 3840u, 2160u},
    3840u,
    2160u,
    {770, 434}
  ));
  EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region(
    {0u, 0u, 3840u, 2160u}, 3840u, 2160u
  ));
  EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region(
    {0u, 0u, 1080u, 1080u}, 1080u, 1080u
  ));
}

TEST(HostSbsResolutionTest, ChecksTheFusedPictureSizeBeforeSelectingARegion) {
  // At a 1920-pixel span, the widest profile fits 15 coarse rows at 29 pixels
  // and 16 at 30. Only the latter reaches the solver's 32-cell minimum.
  for (const bool portrait : {false, true}) {
    const auto capture_width = portrait ? 1080u : 1920u;
    const auto capture_height = portrait ? 1920u : 1080u;
    const auto strip = [portrait](std::uint32_t extent) {
      return portrait ? models::depth_source_rect_t {17u, 0u, 17u + extent, 1920u} :
                        models::depth_source_rect_t {0u, 17u, 1920u, 17u + extent};
    };
    const auto boundary = models::plan_host_sbs_v2_adaptive_video_region(
      strip(30u), capture_width, capture_height
    );
    ASSERT_TRUE(boundary);
    EXPECT_EQ(boundary->source_rect, strip(30u));
    const auto picture = models::host_sbs_convex2x_content_rect(boundary->tensor_content, boundary->tensor_shape);
    ASSERT_TRUE(picture);
    EXPECT_EQ(portrait ? picture->width() : picture->height(), 32u);
    EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region(strip(29u), capture_width, capture_height));
    EXPECT_FALSE(models::plan_host_sbs_v2_video_region(strip(29u), capture_width, capture_height, boundary->tensor_shape));
  }

  // The limit is on active cells, not source pixels.
  EXPECT_TRUE(models::plan_host_sbs_v2_adaptive_video_region({0u, 0u, 12u, 12u}, 1920u, 1080u));
}

TEST(HostSbsResolutionTest, EveryCalibratedProfileCanBeSelectedWithinOneCapture) {
  const auto &profiles = models::depth_coordinate_v2::model_calibrated_shapes;
  ASSERT_EQ(profiles.size(), 25u);
  for (const auto &profile : profiles) {
    const models::depth_tensor_shape_t expected {
      static_cast<int>(profile.width), static_cast<int>(profile.height),
    };
    const models::depth_source_rect_t rect {29u, 15u, 29u + profile.width, 15u + profile.height};
    const auto plan = models::plan_host_sbs_v2_adaptive_video_region(rect, 1920u, 1080u);
    ASSERT_TRUE(plan) << profile.width << 'x' << profile.height;
    EXPECT_EQ(plan->tensor_shape, expected);
    EXPECT_EQ(plan->source_rect, rect);
    EXPECT_TRUE(plan->tensor_content.full(expected));
    EXPECT_EQ(plan->padded_area_fraction, 0.0f);
  }
}

TEST(HostSbsResolutionTest, AdaptiveChoiceUsesRealIntegerFillAndStableTies) {
  using models::depth_tensor_shape_t;
  using models::select_host_sbs_v2_region_shape;
  // The continuous aspect ratio favors 574x434. Integer fitting leaves 418/434 rows
  // there, less than the 594/616 columns usable on 616x434.
  EXPECT_EQ(select_host_sbs_v2_region_shape(137u, 100u, {574, 434}), (depth_tensor_shape_t {616, 434}));
  EXPECT_EQ(select_host_sbs_v2_region_shape(100u, 137u, {434, 574}), (depth_tensor_shape_t {434, 616}));

  // Both widest profiles fit exactly 72 rows here. Prefer the capture profile when
  // it is one of them, otherwise use the first matching profile in calibration order.
  EXPECT_EQ(select_host_sbs_v2_region_shape(1774u, 125u, {1036, 434}), (depth_tensor_shape_t {1036, 434}));
  EXPECT_EQ(select_host_sbs_v2_region_shape(1774u, 125u, {770, 434}), (depth_tensor_shape_t {1022, 434}));
  constexpr auto largest = std::numeric_limits<std::uint32_t>::max();
  EXPECT_EQ(select_host_sbs_v2_region_shape(largest, largest, {770, 434}), (depth_tensor_shape_t {434, 434}));
  EXPECT_EQ(select_host_sbs_v2_region_shape(largest, 1u, {770, 434}), (depth_tensor_shape_t {770, 434}));
}

TEST(HostSbsResolutionTest, AdaptivePlanRetainsEverySourcePixelAndDoublesTheCoarseFitExactly) {
  const models::depth_source_rect_t portrait {101u, 57u, 641u, 1017u};
  const auto fixed = models::plan_host_sbs_v2_video_region(portrait, 1920u, 1080u, {770, 434});
  const auto plan = models::plan_host_sbs_v2_adaptive_video_region(portrait, 1920u, 1080u);
  ASSERT_TRUE(fixed);
  ASSERT_TRUE(plan);
  EXPECT_EQ(fixed->tensor_shape, (models::depth_tensor_shape_t {770, 434}));
  EXPECT_EQ(plan->tensor_shape, (models::depth_tensor_shape_t {434, 770}));
  EXPECT_EQ(plan->source_rect, portrait);
  EXPECT_GT(fixed->padded_area_fraction, 0.68f);
  EXPECT_LT(plan->padded_area_fraction, 0.003f);
  EXPECT_EQ(plan->tensor_content, (models::depth_tensor_content_rect_t {0u, 0u, 433u, 770u}));
  const auto doubled = models::host_sbs_convex2x_content_rect(plan->tensor_content, plan->tensor_shape);
  ASSERT_TRUE(doubled);
  EXPECT_EQ(*doubled, (models::depth_tensor_content_rect_t {0u, 0u, 866u, 1540u}));

  const auto wide = models::plan_host_sbs_v2_adaptive_video_region(
    {37u, 41u, 1317u, 577u}, 1920u, 1080u
  );
  ASSERT_TRUE(wide);
  EXPECT_EQ(wide->tensor_shape, (models::depth_tensor_shape_t {1036, 434}));
  EXPECT_EQ(wide->tensor_content, (models::depth_tensor_content_rect_t {0u, 0u, 1036u, 433u}));
}

TEST(HostSbsResolutionTest, AdaptiveChoiceCannotAuthorizeAnInvalidWindowOrCapture) {
  EXPECT_FALSE(models::select_host_sbs_v2_region_shape(0u, 100u, {770, 434}).valid());
  EXPECT_FALSE(models::select_host_sbs_v2_region_shape(100u, 100u, {1008, 434}).valid());
  EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region({8u, 7u, 8u, 12u}, 1920u, 1080u));
  EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region({0u, 0u, 541u, 1081u}, 1920u, 1080u));
  EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region({0u, 0u, 540u, 960u}, 1920u, 1536u));
  EXPECT_FALSE(models::plan_host_sbs_v2_adaptive_video_region({0u, 0u, 540u, 960u}, 7680u, 4320u));
}

TEST(HostSbsResolutionTest, SupportsArbitraryWindowAspectsAndSmallWindows) {
  struct case_t {
    models::depth_source_rect_t rect;
    bool pillarbox;
  };
  constexpr std::array cases {
    case_t {{100u, 100u, 1700u, 1300u}, true},   // 4:3
    case_t {{100u, 100u, 1000u, 1000u}, true},   // square
    case_t {{100u, 100u, 700u, 1100u}, true},    // portrait
    case_t {{100u, 100u, 2500u, 1000u}, false},  // ultrawide
    case_t {{0u, 0u, 640u, 360u}, false},        // exact-aspect upscale
  };
  for (const auto &test_case : cases) {
    const auto plan = models::plan_host_sbs_v2_video_region(
      test_case.rect, 3840u, 2160u, {770, 434}
    );
    ASSERT_TRUE(plan);
    EXPECT_EQ(plan->source_rect, test_case.rect);
    EXPECT_TRUE(plan->tensor_content.valid(plan->tensor_shape));
    if (test_case.pillarbox) {
      EXPECT_GT(plan->tensor_content.left, 0u);
      EXPECT_EQ(plan->tensor_content.top, 0u);
      EXPECT_EQ(plan->tensor_content.bottom, 434u);
    } else if (!plan->tensor_content.full(plan->tensor_shape)) {
      EXPECT_EQ(plan->tensor_content.left, 0u);
      EXPECT_EQ(plan->tensor_content.right, 770u);
      EXPECT_LT(plan->tensor_content.bottom - plan->tensor_content.top, 434u);
    }
  }
}

TEST(HostSbsResolutionTest, ContentRectUsesDeterministicContainFitAndTrailingOddPad) {
  const auto square = models::plan_host_sbs_v2_video_region(
    {100u, 100u, 1000u, 1000u}, 3840u, 2160u, {770, 434}
  );
  ASSERT_TRUE(square);
  EXPECT_EQ(
    square->tensor_content,
    (models::depth_tensor_content_rect_t {168u, 0u, 602u, 434u})
  );
  const auto native_square = models::plan_host_sbs_v2_adaptive_video_region(
    square->source_rect, 3840u, 2160u
  );
  ASSERT_TRUE(native_square);
  EXPECT_EQ(native_square->tensor_shape, (models::depth_tensor_shape_t {434, 434}));
  EXPECT_TRUE(native_square->tensor_content.full(native_square->tensor_shape));
  EXPECT_EQ(native_square->padded_area_fraction, 0.0f);

  // 640x360 differs from the authenticated 770x434 aspect by less than one tensor row. The
  // integer contain fit keeps every source pixel and assigns the odd one-row pad to the trailing
  // edge, so all components reproduce the same half-open rectangle without float rounding.
  const auto almost_exact = models::plan_host_sbs_v2_video_region(
    {0u, 0u, 640u, 360u}, 3840u, 2160u, {770, 434}
  );
  ASSERT_TRUE(almost_exact);
  EXPECT_EQ(
    almost_exact->tensor_content,
    (models::depth_tensor_content_rect_t {0u, 0u, 770u, 433u})
  );
}

TEST(HostSbsResolutionTest, SubtitleFieldAcceptsPaddedContentAndRefusesContentOutsideIt) {
  // The picture's cells may be padded on the sides or below.
  static_assert(models::subtitle_analysis_field_valid(900u, 900u, {770, 434}, {168u, 0u, 602u, 434u}));
  static_assert(models::subtitle_analysis_field_valid(2536u, 1427u, {770, 434}, {0u, 0u, 770u, 433u}));
  // They cannot be empty or reach outside the field.
  EXPECT_FALSE(models::subtitle_analysis_field_valid(1920u, 1080u, {770, 434}, {}));
  EXPECT_FALSE(models::subtitle_analysis_field_valid(1920u, 1080u, {770, 434}, {10u, 0u, 10u, 434u}));
  EXPECT_FALSE(models::subtitle_analysis_field_valid(1920u, 1080u, {770, 434}, {0u, 0u, 771u, 434u}));
  EXPECT_FALSE(models::subtitle_analysis_field_valid(1920u, 1080u, {770, 434}, {0u, 0u, 770u, 435u}));
}

TEST(HostSbsResolutionTest, TheMaskReadsTheWholePicture) {
  static_assert(models::depth_coordinate_v2::text_mask_crop_whole_picture);
  // Every row, whatever the picture's shape: wide, 16:9, narrower and portrait.
  static_assert(models::text_mask_source_crop_height(2560u, 1080u) == 1080u);
  static_assert(models::text_mask_source_crop_height(1920u, 1080u) == 1080u);
  static_assert(models::text_mask_source_crop_height(3840u, 2160u) == 2160u);
  static_assert(models::text_mask_source_crop_height(1280u, 720u) == 720u);
  static_assert(models::text_mask_source_crop_height(1440u, 1080u) == 1080u);
  static_assert(models::text_mask_source_crop_height(1080u, 1080u) == 1080u);
  static_assert(models::text_mask_source_crop_height(1080u, 1920u) == 1920u);
  static_assert(models::text_mask_source_crop_height(1u, 1080u) == 1080u);
  static_assert(models::text_mask_source_crop_height(1u, 1u) == 1u);
  static_assert(models::text_mask_source_crop_height(1920u, 1u) == 1u);
  // An empty picture has no band.
  static_assert(models::text_mask_source_crop_height(0u, 1080u) == 0u);
  static_assert(models::text_mask_source_crop_height(1920u, 0u) == 0u);
}

TEST(HostSbsResolutionTest, RejectsInvalidGeometryAndUnauthenticatedTensorOnly) {
  EXPECT_FALSE(models::plan_host_sbs_v2_video_region(
    {0u, 0u, 4000u, 2160u}, 3840u, 2160u, {770, 434}
  ));
  EXPECT_FALSE(models::plan_host_sbs_v2_video_region(
    {0u, 0u, 1920u, 1080u}, 3840u, 2160u, {1008, 434}
  ));
}

