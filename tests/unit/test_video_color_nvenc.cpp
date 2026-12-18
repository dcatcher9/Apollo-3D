/**
 * @file tests/unit/test_video_color_nvenc.cpp
 * @brief Color transfer and vectors, HDR negotiation and metadata, and the NVENC configuration, events and bitrate changes.
 */
#include "test_video_support.h"

namespace {

  float apply_color_vector(const float (&color_vector)[4], float red, float green, float blue) {
    return color_vector[0] * red + color_vector[1] * green + color_vector[2] * blue + color_vector[3];
  }

  float reference_srgb_code_to_bt709_code(float value) {
    const auto x = std::clamp(value, 0.0f, 1.0f);
    const auto linear = x <= 0.04045f ?
                          x / 12.92f :
                          std::pow((x + 0.055f) / 1.055f, 2.4f);
    return linear < 0.018f ?
             4.5f * linear :
             1.099f * std::pow(linear, 0.45f) - 0.099f;
  }

}  // namespace

TEST(ColorTransferTest, CompositeSrgbToBt709MatchesReferencePipeline) {
  // Exercise every 16-bit input code. This catches both transfer knees and validates the bounded
  // no-pow shader approximation against an explicit sRGB decode plus BT.709 encode. Its maximum
  // error is less than 0.01 of one 8-bit code step.
  for (unsigned code = 0; code <= 65535; ++code) {
    const auto input = static_cast<float>(code) / 65535.0f;
    EXPECT_NEAR(
      video::srgb_code_to_bt709_code(input),
      reference_srgb_code_to_bt709_code(input),
      3.8e-5f
    ) << "code="
      << code;
  }
}

TEST(ColorTransferTest, CompositeSrgbToBt709ClampsToCodeRange) {
  EXPECT_FLOAT_EQ(video::srgb_code_to_bt709_code(-1.0f), 0.0f);
  EXPECT_FLOAT_EQ(video::srgb_code_to_bt709_code(2.0f), 1.0f);
}

TEST(ColorTransferTest, HdrToSdrToneMapRequiresLinearHdrInputAndSdrTarget) {
  EXPECT_TRUE(video::hdr_to_sdr_tonemap_required(false, true, true));
  EXPECT_FALSE(video::hdr_to_sdr_tonemap_required(false, true, false));
  EXPECT_FALSE(video::hdr_to_sdr_tonemap_required(false, false, true));
  EXPECT_FALSE(video::hdr_to_sdr_tonemap_required(true, true, true));
}

TEST(HdrNegotiationTest, RequiresHttpAndRtspToSelectTheSameDynamicRange) {
  EXPECT_FALSE(video::hdr_stream_negotiation_is_coherent(true, 0));
  EXPECT_TRUE(video::hdr_stream_negotiation_is_coherent(true, 1));
  EXPECT_TRUE(video::hdr_stream_negotiation_is_coherent(false, 0));
  EXPECT_FALSE(video::hdr_stream_negotiation_is_coherent(false, 1));
}

TEST(NvencHdrMetadataTest, MapsHevcMasteringDisplayAndContentLightUnits) {
  SS_HDR_METADATA source {};
  source.displayPrimaries[0] = {34000, 16000};
  source.displayPrimaries[1] = {13250, 34500};
  source.displayPrimaries[2] = {7500, 3000};
  source.whitePoint = {15635, 16450};
  source.maxDisplayLuminance = 1000;
  source.minDisplayLuminance = 500;
  source.maxContentLightLevel = 1200;
  source.maxFrameAverageLightLevel = 400;

  const auto mapped = nvenc::hdr_metadata_from_sunshine(source, 1);
  ASSERT_TRUE(mapped.mastering_display);
  EXPECT_EQ(mapped.mastering_display->r.x, 34000);
  EXPECT_EQ(mapped.mastering_display->g.x, 13250);
  EXPECT_EQ(mapped.mastering_display->b.x, 7500);
  EXPECT_EQ(mapped.mastering_display->whitePoint.y, 16450);
  EXPECT_EQ(mapped.mastering_display->maxLuma, 10000000u);
  EXPECT_EQ(mapped.mastering_display->minLuma, 500u);
  ASSERT_TRUE(mapped.content_light_level);
  EXPECT_EQ(mapped.content_light_level->maxContentLightLevel, 1200);
  EXPECT_EQ(mapped.content_light_level->maxPicAverageLightLevel, 400);
}

TEST(NvencHdrMetadataTest, MapsAv1MasteringDisplayDenominators) {
  SS_HDR_METADATA source {};
  source.displayPrimaries[0] = {34000, 16000};
  source.displayPrimaries[1] = {13250, 34500};
  source.displayPrimaries[2] = {7500, 3000};
  source.whitePoint = {15635, 16450};
  source.maxDisplayLuminance = 1000;
  source.minDisplayLuminance = 500;

  const auto mapped = nvenc::hdr_metadata_from_sunshine(source, 2);
  ASSERT_TRUE(mapped.mastering_display);
  EXPECT_EQ(mapped.mastering_display->r.x, 44564);
  EXPECT_EQ(mapped.mastering_display->g.y, 45220);
  EXPECT_EQ(mapped.mastering_display->b.x, 9830);
  EXPECT_EQ(mapped.mastering_display->whitePoint.x, 20493);
  EXPECT_EQ(mapped.mastering_display->maxLuma, 256000u);
  EXPECT_EQ(mapped.mastering_display->minLuma, 819u);
  EXPECT_FALSE(mapped.content_light_level);
}

TEST(NvencHdrMetadataTest, OmitsMetadataForH264OrMissingSource) {
  SS_HDR_METADATA source {};
  EXPECT_FALSE(nvenc::hdr_metadata_from_sunshine(source, 0).mastering_display);
  EXPECT_FALSE(
    nvenc::hdr_metadata_from_sunshine(std::nullopt, 1).mastering_display
  );
}

TEST(ColorVectorsTest, LimitedRangeUnormUsesTargetBitDepth) {
  for (const auto bit_depth : {8u, 10u}) {
    const auto *vectors = video::color_vectors_from_colorspace(
      {video::colorspace_e::rec709, false, bit_depth},
      true
    );
    ASSERT_NE(vectors, nullptr);

    const auto max_value = static_cast<float>((1u << bit_depth) - 1u);
    const auto scale = static_cast<float>(1u << (bit_depth - 8u));
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_y, 0.0f, 0.0f, 0.0f), 16.0f * scale / max_value, 1e-6f);
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_y, 1.0f, 1.0f, 1.0f), 235.0f * scale / max_value, 1e-6f);
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_u, 0.0f, 0.0f, 0.0f), 128.0f * scale / max_value, 1e-6f);
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_v, 1.0f, 1.0f, 1.0f), 128.0f * scale / max_value, 1e-6f);
  }
}

TEST(ColorVectorsTest, FullRangeUnormUsesTargetBitDepth) {
  for (const auto bit_depth : {8u, 10u}) {
    const auto *vectors = video::color_vectors_from_colorspace(
      {video::colorspace_e::rec709, true, bit_depth},
      true
    );
    ASSERT_NE(vectors, nullptr);

    const auto max_value = static_cast<float>((1u << bit_depth) - 1u);
    const auto neutral_chroma = static_cast<float>(1u << (bit_depth - 1u)) / max_value;
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_y, 0.0f, 0.0f, 0.0f), 0.0f, 1e-6f);
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_y, 1.0f, 1.0f, 1.0f), 1.0f, 1e-6f);
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_u, 0.0f, 0.0f, 0.0f), neutral_chroma, 1e-6f);
    EXPECT_NEAR(apply_color_vector(vectors->color_vec_v, 1.0f, 1.0f, 1.0f), neutral_chroma, 1e-6f);
  }
}

TEST(ColorVectorsTest, UintOutputRoundsBt2020LimitedValues) {
  const auto *vectors = video::color_vectors_from_colorspace(
    {video::colorspace_e::bt2020, false, 10},
    false
  );
  ASSERT_NE(vectors, nullptr);

  EXPECT_EQ(static_cast<unsigned>(apply_color_vector(vectors->color_vec_y, 0.0f, 0.0f, 0.0f)), 64u);
  EXPECT_EQ(static_cast<unsigned>(apply_color_vector(vectors->color_vec_y, 1.0f, 1.0f, 1.0f)), 940u);
  EXPECT_EQ(static_cast<unsigned>(apply_color_vector(vectors->color_vec_u, 0.0f, 0.0f, 0.0f)), 512u);
  EXPECT_EQ(static_cast<unsigned>(apply_color_vector(vectors->color_vec_v, 1.0f, 0.0f, 0.0f)), 960u);
}

TEST(NvencConfigTest, UsesVerifiedStreamingDefaults) {
  nvenc::nvenc_config config;

  EXPECT_EQ(config.vbv_percentage_increase, 100);
  EXPECT_TRUE(config.hevc_unidirectional_b);
  EXPECT_TRUE(config.split_encode);
}

TEST(NvencConfigTest, GatesHevcUnidirectionalBFrames) {
  nvenc::nvenc_config config;

  config.hevc_unidirectional_b = false;
  EXPECT_FALSE(nvenc::should_enable_hevc_unidirectional_b(config, 1, true));

  config.hevc_unidirectional_b = true;
  EXPECT_FALSE(nvenc::should_enable_hevc_unidirectional_b(config, 0, true));
  EXPECT_FALSE(nvenc::should_enable_hevc_unidirectional_b(config, 2, true));
  EXPECT_FALSE(nvenc::should_enable_hevc_unidirectional_b(config, 1, false));
  EXPECT_TRUE(nvenc::should_enable_hevc_unidirectional_b(config, 1, true));
}

TEST(NvencConfigTest, ForcesSplitEncodingOnlyForWideModernCodecs) {
  nvenc::nvenc_config config;
  EXPECT_FALSE(nvenc::should_force_split_frame_encoding(config, false, 1, 7680, 2));
  EXPECT_FALSE(nvenc::should_force_split_frame_encoding(config, true, 0, 7680, 2));
  EXPECT_FALSE(nvenc::should_force_split_frame_encoding(config, true, 1, 4096, 2));
  EXPECT_FALSE(nvenc::should_force_split_frame_encoding(config, true, 1, 7680, 1));
  EXPECT_FALSE(nvenc::should_force_split_frame_encoding(config, true, 3, 7680, 2));
  EXPECT_TRUE(nvenc::should_force_split_frame_encoding(config, true, 1, 7680, 2));
  EXPECT_TRUE(nvenc::should_force_split_frame_encoding(config, true, 2, 8192, 3));
  config.split_encode = false;
  EXPECT_FALSE(nvenc::should_force_split_frame_encoding(config, true, 1, 7680, 2));
}

TEST(NvencConfigTest, DerivesIdenticalCreateAndReconfigureRateControl) {
  const auto values = nvenc::nvenc_rate_control_values(50'000, 60, 100, true);
  ASSERT_TRUE(values);
  EXPECT_EQ(values->average_bitrate, 50'000'000u);
  ASSERT_TRUE(values->vbv_buffer_size);
  EXPECT_EQ(*values->vbv_buffer_size, 1'666'666u);

  const auto without_custom_vbv =
    nvenc::nvenc_rate_control_values(50'000, 60, 100, false);
  ASSERT_TRUE(without_custom_vbv);
  EXPECT_EQ(without_custom_vbv->average_bitrate, 50'000'000u);
  EXPECT_FALSE(without_custom_vbv->vbv_buffer_size);
}

TEST(NvencConfigTest, RejectsInvalidOrOverflowingRateControl) {
  EXPECT_FALSE(nvenc::nvenc_rate_control_values(0, 60, 100, true));
  EXPECT_FALSE(nvenc::nvenc_rate_control_values(50'000, 0, 100, true));
  EXPECT_FALSE(nvenc::nvenc_rate_control_values(
    std::numeric_limits<int>::max(),
    60,
    100,
    true
  ));
}

namespace {

  class nvenc_d3d11_async_event_probe final: public nvenc::nvenc_d3d11 {
  public:
    nvenc_d3d11_async_event_probe() = default;

    ID3D11Texture2D *get_input_texture() override {
      return nullptr;
    }

    void apply_mock_async_capability(int capability) {
      apply_async_encode_capability(capability);
    }

    HANDLE event_handle() const {
      return async_event_handle;
    }

    nvenc::nvenc_event_wait_result wait_picture(uint32_t timeout_ms = 0) {
      return wait_for_async_event(async_event_handle, timeout_ms);
    }

    HANDLE make_flush_event() {
      return create_flush_event();
    }

    nvenc::nvenc_event_wait_result wait_flush(uint32_t timeout_ms = 0) {
      return wait_for_flush_event(timeout_ms);
    }

  protected:
    bool create_and_register_input_buffer() override {
      return false;
    }
  };

  bool is_live_process_handle(HANDLE handle) {
    DWORD flags = 0;
    return handle && GetHandleInformation(handle, &flags) != FALSE;
  }

}  // namespace

TEST(NvencAsyncEventLifetimeTest, CapabilityZeroClosesAndClearsEventImmediately) {
  HANDLE event = nullptr;
  {
    nvenc_d3d11_async_event_probe encoder;
    event = encoder.event_handle();
    ASSERT_TRUE(is_live_process_handle(event));

    encoder.apply_mock_async_capability(0);

    EXPECT_EQ(encoder.event_handle(), nullptr);
    EXPECT_FALSE(is_live_process_handle(event));
  }

  EXPECT_FALSE(is_live_process_handle(event));
}

TEST(NvencAsyncEventLifetimeTest, CapabilityOneKeepsEventUntilOwnerDestruction) {
  HANDLE event = nullptr;
  {
    nvenc_d3d11_async_event_probe encoder;
    event = encoder.event_handle();
    ASSERT_TRUE(is_live_process_handle(event));

    encoder.apply_mock_async_capability(1);

    EXPECT_EQ(encoder.event_handle(), event);
    EXPECT_TRUE(is_live_process_handle(event));
  }

  EXPECT_FALSE(is_live_process_handle(event));
}

TEST(NvencAsyncEventWaitTest, ReadyConsumesAnAutoResetPictureEventOnlyOnce) {
  nvenc_d3d11_async_event_probe encoder;
  ASSERT_TRUE(is_live_process_handle(encoder.event_handle()));
  ASSERT_NE(SetEvent(encoder.event_handle()), FALSE);

  const auto ready = encoder.wait_picture();
  EXPECT_EQ(ready.status, nvenc::nvenc_event_wait_status::ready);
  EXPECT_EQ(ready.native_wait_result, WAIT_OBJECT_0);
  EXPECT_EQ(ready.native_error, ERROR_SUCCESS);
  EXPECT_FALSE(ready.device_removed_reason);

  const auto consumed = encoder.wait_picture();
  EXPECT_EQ(consumed.status, nvenc::nvenc_event_wait_status::timeout);
  EXPECT_EQ(consumed.native_wait_result, WAIT_TIMEOUT);
}

TEST(NvencAsyncEventWaitTest, PictureTimeoutDoesNotReportAStaleLastError) {
  nvenc_d3d11_async_event_probe encoder;
  ASSERT_TRUE(is_live_process_handle(encoder.event_handle()));
  SetLastError(ERROR_ACCESS_DENIED);

  const auto timeout = encoder.wait_picture();
  EXPECT_EQ(timeout.status, nvenc::nvenc_event_wait_status::timeout);
  EXPECT_EQ(timeout.native_wait_result, WAIT_TIMEOUT);
  EXPECT_EQ(timeout.native_error, ERROR_SUCCESS);
  EXPECT_FALSE(timeout.device_removed_reason);
}

TEST(NvencAsyncEventWaitTest, MissingPictureEventReportsTheNativeWaitFailure) {
  nvenc_d3d11_async_event_probe encoder;
  // Let the existing owner close the event and clear its pointer; never close an owned handle
  // behind its back merely to inject WAIT_FAILED.
  encoder.apply_mock_async_capability(0);
  ASSERT_EQ(encoder.event_handle(), nullptr);
  SetLastError(ERROR_ACCESS_DENIED);

  const auto failure = encoder.wait_picture();
  EXPECT_EQ(failure.status, nvenc::nvenc_event_wait_status::failed);
  EXPECT_EQ(failure.native_wait_result, WAIT_FAILED);
  EXPECT_EQ(failure.native_error, ERROR_INVALID_HANDLE);
  EXPECT_FALSE(failure.device_removed_reason);
}

TEST(NvencAsyncEventWaitTest, FlushUsesTheSameFailureTimeoutAndAutoResetClassification) {
  nvenc_d3d11_async_event_probe encoder;
  const auto missing = encoder.wait_flush();
  EXPECT_EQ(missing.status, nvenc::nvenc_event_wait_status::failed);
  EXPECT_EQ(missing.native_wait_result, WAIT_FAILED);
  EXPECT_EQ(missing.native_error, ERROR_INVALID_HANDLE);

  const auto event = encoder.make_flush_event();
  ASSERT_TRUE(is_live_process_handle(event));
  SetLastError(ERROR_ACCESS_DENIED);
  const auto timeout = encoder.wait_flush();
  EXPECT_EQ(timeout.status, nvenc::nvenc_event_wait_status::timeout);
  EXPECT_EQ(timeout.native_wait_result, WAIT_TIMEOUT);
  EXPECT_EQ(timeout.native_error, ERROR_SUCCESS);

  ASSERT_NE(SetEvent(event), FALSE);
  const auto ready = encoder.wait_flush();
  EXPECT_EQ(ready.status, nvenc::nvenc_event_wait_status::ready);
  EXPECT_EQ(ready.native_wait_result, WAIT_OBJECT_0);
  EXPECT_EQ(ready.native_error, ERROR_SUCCESS);
  EXPECT_EQ(encoder.wait_flush().status, nvenc::nvenc_event_wait_status::timeout);
}

TEST(NvencBitrateReconfigureTest, AdmitsOnlyExactGeometryAndCadence) {
  const video::video_mode_change_t active {
    3840,
    2160,
    60,
    5994,
    59'940,
    50'000,
    0,
    0,
  };
  auto requested = active;
  requested.bitrate = 75'000;
  requested.request_id = 9;
  requested.transaction_id = 44;

  EXPECT_TRUE(video::detail::is_nvenc_bitrate_only_reconfigure_candidate(
    active,
    requested
  ));

  const auto expect_rebuild = [&](auto mutate) {
    auto changed = requested;
    mutate(changed);
    EXPECT_FALSE(video::detail::is_nvenc_bitrate_only_reconfigure_candidate(
      active,
      changed
    ));
  };
  expect_rebuild([](auto &mode) { mode.width += 2; });
  expect_rebuild([](auto &mode) { mode.height += 2; });
  expect_rebuild([](auto &mode) { ++mode.framerate; });
  expect_rebuild([](auto &mode) { ++mode.framerateX100; });
  expect_rebuild([](auto &mode) { ++mode.encodingFramerate; });
  expect_rebuild([](auto &mode) { mode.bitrate = 0; });

  auto atomic_same_mode = requested;
  atomic_same_mode.requested_sbs_mode = video::SBS_OFF;
  EXPECT_TRUE(video::detail::is_nvenc_bitrate_only_reconfigure_candidate(
    active,
    atomic_same_mode
  ));
  atomic_same_mode.requested_sbs_mode = video::SBS_AI;
  EXPECT_FALSE(video::detail::is_nvenc_bitrate_only_reconfigure_candidate(
    active,
    atomic_same_mode
  ));
}

TEST(NvencBitrateReconfigureTest, FailureKeepsRequestOnExistingRebuildPath) {
  const auto video_source = read_source_file(SUNSHINE_SOURCE_DIR "/src/video.cpp");
  ASSERT_FALSE(video_source.empty());

  const auto guard = video_source.find("auto restore_for_rebuild = util::fail_guard");
  const auto restore = video_source.find(
    "video_mode_event->raise(std::move(*requested));",
    guard
  );
  const auto driver_call = video_source.find(
    "if ((pipeline && !pipeline->drain()) || !session->reconfigure_bitrate(requested->bitrate))",
    restore
  );
  const auto successful_ack = video_source.find(
    "config.atomic_presentation->complete(video_mode_applied_t",
    driver_call
  );
  const auto commit = video_source.find("restore_for_rebuild.disable();", successful_ack);

  ASSERT_NE(guard, std::string::npos);
  ASSERT_NE(restore, std::string::npos);
  ASSERT_NE(driver_call, std::string::npos);
  ASSERT_NE(successful_ack, std::string::npos);
  ASSERT_NE(commit, std::string::npos);
  EXPECT_LT(guard, driver_call);
  EXPECT_LT(driver_call, successful_ack);
  EXPECT_LT(successful_ack, commit);
}

TEST(NvencFrameStatsTest, UsesLockBitstreamStatsWithoutEnablingDetailedRcStats) {
  const auto source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/nvenc/nvenc_base.cpp"
  );
  ASSERT_FALSE(source.empty());

  EXPECT_NE(
    source.find("const auto frame_average_qp = lock_bitstream.frameAvgQP;"),
    std::string::npos
  );
  EXPECT_NE(
    source.find("const auto frame_satd = lock_bitstream.frameSatd;"),
    std::string::npos
  );
  EXPECT_NE(
    source.find("encoder_state.frame_qp_logger.collect_and_log(frame_average_qp);"),
    std::string::npos
  );
  EXPECT_NE(
    source.find("encoder_state.frame_satd_logger.collect_and_log(frame_satd);"),
    std::string::npos
  );
  EXPECT_EQ(source.find("lock_bitstream.getRCStats ="), std::string::npos);
}

TEST(NvencBitrateReconfigureTest, PreservesRateControlStateAndDoesNotForceIdr) {
  const auto source = read_source_file(
    SUNSHINE_SOURCE_DIR "/src/nvenc/nvenc_base.cpp"
  );
  ASSERT_FALSE(source.empty());

  const auto method = source.find("bool nvenc_base::reconfigure_bitrate");
  const auto driver_call = source.find("nvEncReconfigureEncoder", method);
  const auto cached_commit = source.find(
    "encoder_state.encode_config = candidate_config;",
    driver_call
  );
  ASSERT_NE(method, std::string::npos);
  ASSERT_NE(driver_call, std::string::npos);
  ASSERT_NE(cached_commit, std::string::npos);
  EXPECT_NE(
    source.find("reconfigure_params.resetEncoder = 0;", method),
    std::string::npos
  );
  EXPECT_NE(
    source.find("reconfigure_params.forceIDR = 0;", method),
    std::string::npos
  );
  EXPECT_LT(driver_call, cached_commit);
}
