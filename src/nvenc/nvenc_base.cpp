/**
 * @file src/nvenc/nvenc_base.cpp
 * @brief Definitions for abstract platform-agnostic base of standalone NVENC encoder.
 */
// this include
#include "nvenc_base.h"

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <future>
#include <mutex>
#include <string_view>
#include <thread>

// local includes
#include "src/logging.h"
#include "src/utility.h"

#define MAKE_NVENC_VER(major, minor) ((major) | ((minor) << 24))

// Make sure we audit the encoder integration when bumping the Video Codec SDK version.
// Things to look out for:
// - NV_ENC_*_VER definitions where the value inside NVENCAPI_STRUCT_VERSION() was increased
// - Incompatible struct changes in nvEncodeAPI.h (fields removed, semantics changed, etc.)
// - Test every supported codec and bit depth on the minimum supported driver
#if NVENCAPI_VERSION != MAKE_NVENC_VER(13U, 1U)
  #error Check and update NVENC code for the new API contract!
#endif

namespace {

  std::array<std::atomic<int>, 3> observed_codec_max_widths {};
  std::array<std::atomic<int>, 3> observed_codec_max_heights {};
  // Only cold creation and failed teardown use these. A failed picture never permits a
  // reconnect loop to accumulate new GPU owners while the original resources are retained.
  std::mutex encoder_creation_mutex;
  std::atomic<unsigned> blocked_encoder_cleanups {0};

  bool device_removed(const nvenc::nvenc_event_wait_result &result) {
    return result.device_removed_reason && *result.device_removed_reason < 0;
  }

  std::string event_wait_diagnostics(const nvenc::nvenc_event_wait_result &result) {
    return std::format(
      "native_wait=0x{:08X}, native_error=0x{:08X}, device_removed_reason={}",
      result.native_wait_result,
      result.native_error,
      result.device_removed_reason ?
        std::format("0x{:08X}", static_cast<std::uint32_t>(*result.device_removed_reason)) :
        "unavailable"
    );
  }

  // Where a slow picture waited. A producer still pending at a check means the GPU had not
  // finished writing the input surface, so the encoder was waiting on upstream work. One already
  // finished at the first check (which comes only after the 100 ms wait) finished at an unknown
  // time before it: the delay may be upstream or inside the encoder.
  struct input_producer_progress_t {
    nvenc::input_producer_state state = nvenc::input_producer_state::unknown;
    long long first_observed_ms = -1;
    long long completed_ms = -1;

    void observe(nvenc::input_producer_state current, long long elapsed_ms) {
      if (state == nvenc::input_producer_state::complete) {
        return;
      }
      if (first_observed_ms < 0) {
        first_observed_ms = elapsed_ms;
      }
      state = current;
      if (current == nvenc::input_producer_state::complete) {
        completed_ms = elapsed_ms;
      }
    }

    std::string describe(long long elapsed_ms) const {
      switch (state) {
        case nvenc::input_producer_state::complete:
          return completed_ms == first_observed_ms ?
                   std::format("input_producer=done_by_{}ms (finished before the first check; encoder or upstream)", completed_ms) :
                   std::format("input_producer=done_at_{}ms (upstream GPU delay)", completed_ms);
        case nvenc::input_producer_state::pending:
          return std::format("input_producer=pending_at_{}ms (upstream GPU delay)", elapsed_ms);
        default:
          return "input_producer=unknown";
      }
    }
  };

  [[noreturn]] void retain_failed_encoder_until_exit() {
    BOOST_LOG(error) << "NvEnc: bounded cleanup retries exhausted; retaining the failed session "
                        "without further driver calls. Restart the host to recover.";
    // No API cancellation proves that the driver released this memory. Keep the full owning
    // destructor on its tracked worker; shutdown's watchdog terminates a permanently stuck host.
    std::promise<void> retained_owner;
    retained_owner.get_future().wait();
    std::terminate();
  }

  struct quality_preset_t {
    const GUID *guid;
    std::string_view name;
  };

  const std::array quality_presets {
    quality_preset_t {&NV_ENC_PRESET_P1_GUID, "P1"},
    quality_preset_t {&NV_ENC_PRESET_P2_GUID, "P2"},
    quality_preset_t {&NV_ENC_PRESET_P3_GUID, "P3"},
    quality_preset_t {&NV_ENC_PRESET_P4_GUID, "P4"},
    quality_preset_t {&NV_ENC_PRESET_P5_GUID, "P5"},
    quality_preset_t {&NV_ENC_PRESET_P6_GUID, "P6"},
    quality_preset_t {&NV_ENC_PRESET_P7_GUID, "P7"},
  };

  GUID quality_preset_guid_from_number(unsigned number) {
    number = std::clamp(number, 1u, static_cast<unsigned>(quality_presets.size()));
    return *quality_presets[number - 1].guid;
  }

  bool equal_guids(const GUID &guid1, const GUID &guid2) {
    return std::memcmp(&guid1, &guid2, sizeof(GUID)) == 0;
  }

  std::string_view quality_preset_string_from_guid(const GUID &guid) {
    for (const auto &preset : quality_presets) {
      if (equal_guids(guid, *preset.guid)) {
        return preset.name;
      }
    }
    return "Unknown";
  }

}  // namespace

namespace nvenc {

  thread_local std::string nvenc_base::last_nvenc_error_string;

  std::optional<int> max_encode_width_for_codec(int video_format) {
    if (video_format < 0 || video_format >= static_cast<int>(observed_codec_max_widths.size())) {
      return std::nullopt;
    }
    const int width = observed_codec_max_widths[video_format].load(std::memory_order_relaxed);
    return width > 0 ? std::optional<int> {width} : std::nullopt;
  }

  std::optional<int> max_encode_height_for_codec(int video_format) {
    if (video_format < 0 || video_format >= static_cast<int>(observed_codec_max_heights.size())) {
      return std::nullopt;
    }
    const int height = observed_codec_max_heights[video_format].load(std::memory_order_relaxed);
    return height > 0 ? std::optional<int> {height} : std::nullopt;
  }

  nvenc_hdr_metadata_t hdr_metadata_from_sunshine(
    const std::optional<SS_HDR_METADATA> &metadata,
    int video_format
  ) {
    nvenc_hdr_metadata_t result;
    if (!metadata || (video_format != video::video_format_hevc && video_format != video::video_format_av1)) {
      return result;
    }

    const auto rescale = [](std::uint32_t value, std::uint32_t numerator, std::uint32_t denominator) {
      return static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(value) * numerator + denominator / 2) / denominator
      );
    };

    const std::uint32_t chroma_denominator = video_format == video::video_format_av1 ? 65536u : 50000u;
    const auto chroma = [&](const auto &point) {
      return CHROMA_POINTS {
        static_cast<std::uint16_t>(std::min(rescale(point.x, chroma_denominator, 50000u), 65535u)),
        static_cast<std::uint16_t>(std::min(rescale(point.y, chroma_denominator, 50000u), 65535u)),
      };
    };

    MASTERING_DISPLAY_INFO mastering_display {};
    // Sunshine stores primaries in RGB order; NVENC's structure is ordered G, B, R.
    mastering_display.r = chroma(metadata->displayPrimaries[0]);
    mastering_display.g = chroma(metadata->displayPrimaries[1]);
    mastering_display.b = chroma(metadata->displayPrimaries[2]);
    mastering_display.whitePoint = chroma(metadata->whitePoint);
    if (video_format == video::video_format_av1) {
      // AV1 mastering-display metadata uses 1/256 nit maximum and 1/16384 nit minimum.
      mastering_display.maxLuma =
        static_cast<std::uint32_t>(metadata->maxDisplayLuminance) * 256u;
      mastering_display.minLuma =
        rescale(metadata->minDisplayLuminance, 16384u, 10000u);
    } else {
      // HEVC mastering-display colour volume SEI uses 1/10000 nit for both luminances.
      mastering_display.maxLuma =
        static_cast<std::uint32_t>(metadata->maxDisplayLuminance) * 10000u;
      mastering_display.minLuma = metadata->minDisplayLuminance;
    }
    result.mastering_display = mastering_display;

    if (metadata->maxContentLightLevel || metadata->maxFrameAverageLightLevel) {
      result.content_light_level = CONTENT_LIGHT_LEVEL {
        metadata->maxContentLightLevel,
        metadata->maxFrameAverageLightLevel,
      };
    }
    return result;
  }

  nvenc_base::nvenc_base(NV_ENC_DEVICE_TYPE device_type):
      device_type(device_type),
      stage_diagnostics(video::detail::make_diagnostic_state<stage_diagnostics_t>(config::sunshine.diagnostics_enabled)) {
  }

  nvenc_base::~nvenc_base() {
    // Use destroy_encoder() instead
  }

  void nvenc_base::apply_async_encode_capability(int capability) {
    if (!async_event_handle || capability != 0) {
      return;
    }

    BOOST_LOG(warning) << "NvEnc: gpu doesn't support async encode";
    release_async_event();
  }

  bool nvenc_base::create_encoder(
    const nvenc_config &config,
    const video::config_t &client_config,
    const nvenc_colorspace_t &colorspace,
    NV_ENC_BUFFER_FORMAT buffer_format,
    const std::optional<SS_HDR_METADATA> &hdr_metadata
  ) {
    if (cleanup_blocked.load(std::memory_order_acquire) || blocked_encoder_cleanups.load(std::memory_order_acquire)) {
      BOOST_LOG(error) << "NvEnc: encoder cleanup is still pending; refusing a replacement session";
      return false;
    }
    std::unique_lock creation_lock(encoder_creation_mutex, std::try_to_lock);
    if (!creation_lock.owns_lock()) {
      BOOST_LOG(error) << "NvEnc: another encoder initialization is in progress";
      return false;
    }
    if (blocked_encoder_cleanups.load(std::memory_order_acquire)) {
      return false;
    }
    if (!nvenc && !init_library()) {
      return false;
    }

    if (encoder) {
      destroy_encoder();
    }
    auto fail_guard = util::fail_guard([this] {
      // Initialization submitted no pictures. Try cleanup once; failed handles remain owned
      // for the caller's tracked teardown rather than parking the startup/capture thread here.
      (void) release_encoder_resources();
    });

    encoder_params.width = client_config.width;
    encoder_params.height = client_config.height;
    encoder_params.buffer_format = buffer_format;
    encoder_params.rfi = true;
    encoder_params.video_format = client_config.videoFormat;
    this->hdr_metadata = hdr_metadata_from_sunshine(hdr_metadata, client_config.videoFormat);

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS session_params = {NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
    session_params.device = device;
    session_params.deviceType = device_type;
    session_params.apiVersion = NVENCAPI_VERSION;
    if (nvenc_failed(nvenc->nvEncOpenEncodeSessionEx(&session_params, &encoder))) {
      BOOST_LOG(error) << "NvEnc: NvEncOpenEncodeSessionEx() failed: " << last_nvenc_error_string;
      return false;
    }

    uint32_t encode_guid_count = 0;
    if (nvenc_failed(nvenc->nvEncGetEncodeGUIDCount(encoder, &encode_guid_count))) {
      BOOST_LOG(error) << "NvEnc: NvEncGetEncodeGUIDCount() failed: " << last_nvenc_error_string;
      return false;
    };

    std::vector<GUID> encode_guids(encode_guid_count);
    if (nvenc_failed(nvenc->nvEncGetEncodeGUIDs(encoder, encode_guids.data(), encode_guids.size(), &encode_guid_count))) {
      BOOST_LOG(error) << "NvEnc: NvEncGetEncodeGUIDs() failed: " << last_nvenc_error_string;
      return false;
    }

    NV_ENC_INITIALIZE_PARAMS init_params = {NV_ENC_INITIALIZE_PARAMS_VER};

    switch (client_config.videoFormat) {
      case video::video_format_h264:
        // H.264
        init_params.encodeGUID = NV_ENC_CODEC_H264_GUID;
        break;

      case video::video_format_hevc:
        // HEVC
        init_params.encodeGUID = NV_ENC_CODEC_HEVC_GUID;
        break;

      case video::video_format_av1:
        // AV1
        init_params.encodeGUID = NV_ENC_CODEC_AV1_GUID;
        break;

      default:
        BOOST_LOG(error) << "NvEnc: unknown video format " << client_config.videoFormat;
        return false;
    }

    {
      auto search_predicate = [&](const GUID &guid) {
        return equal_guids(init_params.encodeGUID, guid);
      };
      if (std::find_if(encode_guids.begin(), encode_guids.end(), search_predicate) == encode_guids.end()) {
        BOOST_LOG(error) << "NvEnc: encoding format is not supported by the gpu";
        return false;
      }
    }

    auto get_encoder_cap = [&](NV_ENC_CAPS cap) {
      NV_ENC_CAPS_PARAM param = {NV_ENC_CAPS_PARAM_VER};
      param.capsToQuery = cap;
      int value = 0;
      if (nvenc->nvEncGetEncodeCaps(encoder, init_params.encodeGUID, &param, &value) == NV_ENC_SUCCESS) {
        return value;
      }
      return 0;
    };

    auto buffer_is_10bit = [&]() {
      return buffer_format == NV_ENC_BUFFER_FORMAT_YUV420_10BIT;
    };

    {
      auto supported_width = get_encoder_cap(NV_ENC_CAPS_WIDTH_MAX);
      auto supported_height = get_encoder_cap(NV_ENC_CAPS_HEIGHT_MAX);
      if (supported_width > 0 && supported_height > 0 && client_config.videoFormat >= 0 && client_config.videoFormat < static_cast<int>(observed_codec_max_widths.size())) {
        const int previous_width = observed_codec_max_widths[client_config.videoFormat].exchange(
          supported_width,
          std::memory_order_relaxed
        );
        const int previous_height = observed_codec_max_heights[client_config.videoFormat].exchange(
          supported_height,
          std::memory_order_relaxed
        );
        if (previous_width != supported_width || previous_height != supported_height) {
          BOOST_LOG(info) << "NvEnc: codec " << client_config.videoFormat
                          << " maximum encode dimensions " << supported_width << 'x'
                          << supported_height;
        }
      }
      if (encoder_params.width > supported_width || encoder_params.height > supported_height) {
        BOOST_LOG(error) << "NvEnc: gpu max encode resolution " << supported_width << "x" << supported_height << ", requested " << encoder_params.width << "x" << encoder_params.height;
        return false;
      }
    }

    if (buffer_is_10bit() && !get_encoder_cap(NV_ENC_CAPS_SUPPORT_10BIT_ENCODE)) {
      BOOST_LOG(error) << "NvEnc: gpu doesn't support 10-bit encode";
      return false;
    }

    if (async_event_handle) {
      apply_async_encode_capability(
        get_encoder_cap(NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT)
      );
    }

    encoder_params.rfi = get_encoder_cap(NV_ENC_CAPS_SUPPORT_REF_PIC_INVALIDATION);

    init_params.presetGUID = quality_preset_guid_from_number(config.quality_preset);
    init_params.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    init_params.enablePTD = 1;
    init_params.enableEncodeAsync = async_event_handle ? 1 : 0;
    const bool hevc_unidirectional_b_supported =
      client_config.videoFormat == video::video_format_hevc && get_encoder_cap(NV_ENC_CAPS_SUPPORT_UNIDIRECTIONAL_B);
    if (should_enable_hevc_unidirectional_b(config, client_config.videoFormat, hevc_unidirectional_b_supported)) {
      init_params.enableUniDirectionalB = 1;
    } else if (config.hevc_unidirectional_b && client_config.videoFormat == video::video_format_hevc) {
      if (!hevc_unidirectional_b_supported) {
        BOOST_LOG(warning) << "NvEnc: HEVC unidirectional B-frames requested but not supported by the GPU";
      }
    }

    init_params.encodeWidth = encoder_params.width;
    init_params.darWidth = encoder_params.width;
    init_params.encodeHeight = encoder_params.height;
    init_params.darHeight = encoder_params.height;
    init_params.frameRateNum = client_config.framerate;
    init_params.frameRateDen = 1;
    if (client_config.framerateX100 > 0) {
      const auto framerate = video::framerate_x100_to_rational(client_config.framerateX100);
      init_params.frameRateNum = framerate.num;
      init_params.frameRateDen = framerate.den;
    }

    const int encoder_engine_count = client_config.videoFormat > 0 ?
                                       get_encoder_cap(NV_ENC_CAPS_NUM_ENCODER_ENGINES) :
                                       0;
    const bool split_frame_encoding = should_force_split_frame_encoding(
      config,
      video::is_packed_mode(client_config.sbs_mode),
      client_config.videoFormat,
      encoder_params.width,
      encoder_engine_count
    );

    // Packed Host SBS is wider than 4K and can saturate one NVENC engine before reaching the
    // requested cadence. Let the driver split that workload across its available engines,
    // while preserving the single-engine bitstream for ordinary HEVC/AV1 streams.
    if (client_config.videoFormat > 0) {
      init_params.splitEncodeMode = split_frame_encoding ?
                                      NV_ENC_SPLIT_AUTO_FORCED_MODE :
                                      NV_ENC_SPLIT_DISABLE_MODE;
    }

    NV_ENC_PRESET_CONFIG preset_config = {};
    preset_config.version = NV_ENC_PRESET_CONFIG_VER;
    preset_config.presetCfg.version = NV_ENC_CONFIG_VER;
    if (nvenc_failed(nvenc->nvEncGetEncodePresetConfigEx(encoder, init_params.encodeGUID, init_params.presetGUID, init_params.tuningInfo, &preset_config))) {
      BOOST_LOG(error) << "NvEnc: NvEncGetEncodePresetConfigEx() failed: " << last_nvenc_error_string;
      return false;
    }

    NV_ENC_CONFIG enc_config = preset_config.presetCfg;
    enc_config.profileGUID = NV_ENC_CODEC_PROFILE_AUTOSELECT_GUID;
    enc_config.gopLength = NVENC_INFINITE_GOPLENGTH;
    enc_config.frameIntervalP = 1;
    enc_config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    enc_config.rcParams.zeroReorderDelay = 1;
    enc_config.rcParams.enableLookahead = 0;
    enc_config.rcParams.lowDelayKeyFrameScale = 1;
    enc_config.rcParams.multiPass = config.two_pass == nvenc_two_pass::quarter_resolution ? NV_ENC_TWO_PASS_QUARTER_RESOLUTION :
                                    config.two_pass == nvenc_two_pass::full_resolution    ? NV_ENC_TWO_PASS_FULL_RESOLUTION :
                                                                                            NV_ENC_MULTI_PASS_DISABLED;

    enc_config.rcParams.enableAQ = config.adaptive_quantization;
    const bool custom_vbv_supported =
      get_encoder_cap(NV_ENC_CAPS_SUPPORT_CUSTOM_VBV_BUF_SIZE) != 0;
    const auto rate_control = nvenc_rate_control_values(
      client_config.bitrate,
      client_config.framerate,
      config.vbv_percentage_increase,
      custom_vbv_supported
    );
    if (!rate_control) {
      BOOST_LOG(error) << "NvEnc: invalid bitrate/cadence for rate control";
      return false;
    }
    enc_config.rcParams.averageBitRate = rate_control->average_bitrate;
    if (rate_control->vbv_buffer_size) {
      enc_config.rcParams.vbvBufferSize = *rate_control->vbv_buffer_size;
    }

    auto set_h264_hevc_common_format_config = [&](auto &format_config) {
      format_config.repeatSPSPPS = 1;
      format_config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
      format_config.sliceMode = 3;
      format_config.sliceModeData = client_config.slicesPerFrame;
    };

    auto set_ref_frames = [&](uint32_t &ref_frames_option, NV_ENC_NUM_REF_FRAMES &L0_option, uint32_t ref_frames_default) {
      if (client_config.numRefFrames > 0) {
        ref_frames_option = client_config.numRefFrames;
      } else {
        ref_frames_option = ref_frames_default;
      }
      if (ref_frames_option > 0 && !get_encoder_cap(NV_ENC_CAPS_SUPPORT_MULTIPLE_REF_FRAMES)) {
        ref_frames_option = 1;
        encoder_params.rfi = false;
      }
      encoder_params.ref_frames_in_dpb = ref_frames_option;
      // This limits ref frames any frame can use to 1, but allows larger buffer size for fallback if some frames are invalidated through rfi
      L0_option = NV_ENC_NUM_REF_FRAMES_1;
    };

    auto fill_h264_hevc_vui = [&](auto &vui_config) {
      vui_config.videoSignalTypePresentFlag = 1;
      vui_config.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
      vui_config.videoFullRangeFlag = colorspace.full_range;
      vui_config.colourDescriptionPresentFlag = 1;
      vui_config.colourPrimaries = colorspace.primaries;
      vui_config.transferCharacteristics = colorspace.transfer_function;
      vui_config.colourMatrix = colorspace.matrix;
      vui_config.chromaSampleLocationFlag = 1;
      vui_config.chromaSampleLocationTop = 0;
      vui_config.chromaSampleLocationBot = 0;

      // This is critical for low decoding latency on certain devices.
      vui_config.bitstreamRestrictionFlag = 1;
    };

    switch (client_config.videoFormat) {
      case video::video_format_h264:
        {
          // H.264
          enc_config.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
          auto &format_config = enc_config.encodeCodecConfig.h264Config;
          set_h264_hevc_common_format_config(format_config);
          if (!get_encoder_cap(NV_ENC_CAPS_SUPPORT_CABAC)) {
            format_config.entropyCodingMode = NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC;
          } else {
            format_config.entropyCodingMode = NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
          }
          set_ref_frames(format_config.maxNumRefFrames, format_config.numRefL0, 5);
          fill_h264_hevc_vui(format_config.h264VUIParameters);
          break;
        }

      case video::video_format_hevc:
        {
          // HEVC
          auto &format_config = enc_config.encodeCodecConfig.hevcConfig;
          set_h264_hevc_common_format_config(format_config);
          if (buffer_is_10bit()) {
            format_config.inputBitDepth = NV_ENC_BIT_DEPTH_10;
            format_config.outputBitDepth = NV_ENC_BIT_DEPTH_10;
          }
          set_ref_frames(format_config.maxNumRefFramesInDPB, format_config.numRefL0, 5);
          if (init_params.enableUniDirectionalB) {
            format_config.numRefL1 = NV_ENC_NUM_REF_FRAMES_1;
          }
          fill_h264_hevc_vui(format_config.hevcVUIParameters);
          format_config.outputMasteringDisplay = this->hdr_metadata.mastering_display.has_value();
          format_config.outputMaxCll = this->hdr_metadata.content_light_level.has_value();
          break;
        }

      case video::video_format_av1:
        {
          // AV1
          auto &format_config = enc_config.encodeCodecConfig.av1Config;
          format_config.repeatSeqHdr = 1;
          format_config.idrPeriod = NVENC_INFINITE_GOPLENGTH;
          if (buffer_is_10bit()) {
            format_config.inputBitDepth = NV_ENC_BIT_DEPTH_10;
            format_config.outputBitDepth = NV_ENC_BIT_DEPTH_10;
          }
          format_config.colorPrimaries = colorspace.primaries;
          format_config.transferCharacteristics = colorspace.transfer_function;
          format_config.matrixCoefficients = colorspace.matrix;
          format_config.colorRange = colorspace.full_range;
          format_config.chromaSamplePosition = 1;
          format_config.outputMasteringDisplay = this->hdr_metadata.mastering_display.has_value();
          format_config.outputMaxCll = this->hdr_metadata.content_light_level.has_value();
          set_ref_frames(format_config.maxNumRefFramesInDPB, format_config.numFwdRefs, 8);
          if (client_config.slicesPerFrame > 1) {
            // NVENC only supports slice counts that are powers of two, so we'll pick powers of two
            // with bias to rows due to hopefully more similar macroblocks with a row vs a column.
            format_config.numTileRows = std::pow(2, std::ceil(std::log2(client_config.slicesPerFrame) / 2));
            format_config.numTileColumns = std::pow(2, std::floor(std::log2(client_config.slicesPerFrame) / 2));
          }
          break;
        }
    }

    init_params.encodeConfig = &enc_config;

    if (nvenc_failed(nvenc->nvEncInitializeEncoder(encoder, &init_params))) {
      BOOST_LOG(error) << "NvEnc: NvEncInitializeEncoder() failed: " << last_nvenc_error_string;
      return false;
    }

    // Each picture in flight needs its own input surface, bitstream and completion event; NVENC
    // signals the events in submission order. Without asynchronous encoding there is one.
    pipeline_depth_ = 1;
    slots[0].completion_event = async_event_handle;
    if (async_event_handle) {
      const auto requested_depth = std::clamp(video::nvenc_pipeline_depth(client_config), 1u, max_pipeline_depth);
      while (pipeline_depth_ < requested_depth) {
        slots[pipeline_depth_].completion_event = create_completion_event(pipeline_depth_);
        if (!slots[pipeline_depth_].completion_event) {
          break;
        }
        ++pipeline_depth_;
      }
      if (pipeline_depth_ < requested_depth) {
        BOOST_LOG(warning) << "NvEnc: cannot create a completion event for every picture in flight; encoding "
                           << pipeline_depth_ << " at a time";
      }
    }

    for (unsigned slot = 0; slot < pipeline_depth_ && async_event_handle; ++slot) {
      NV_ENC_EVENT_PARAMS event_params = {NV_ENC_EVENT_PARAMS_VER};
      event_params.completionEvent = slots[slot].completion_event;
      if (nvenc_failed(nvenc->nvEncRegisterAsyncEvent(encoder, &event_params))) {
        BOOST_LOG(error) << "NvEnc: NvEncRegisterAsyncEvent() failed: " << last_nvenc_error_string;
        return false;
      }
      slots[slot].event_registered = true;
    }

    for (unsigned slot = 0; slot < pipeline_depth_; ++slot) {
      NV_ENC_CREATE_BITSTREAM_BUFFER create_bitstream_buffer = {NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
      if (nvenc_failed(nvenc->nvEncCreateBitstreamBuffer(encoder, &create_bitstream_buffer))) {
        BOOST_LOG(error) << "NvEnc: NvEncCreateBitstreamBuffer() failed: " << last_nvenc_error_string;
        return false;
      }
      slots[slot].output_bitstream = create_bitstream_buffer.bitstreamBuffer;
    }

    if (!create_and_register_input_buffer()) {
      if (pipeline_depth_ == 1) {
        return false;
      }
      // Each picture in flight needs a full-size input of its own. When video memory runs short
      // (Host SBS beside a GPU-bound game), encode one picture at a time from the conversion target,
      // as without a completion event for every picture, instead of failing the stream. The unused
      // events and bitstreams of the other slots are released with the encoder.
      for (auto &registered_input : registered_input_buffers) {
        if (registered_input) {
          if (nvenc_failed(nvenc->nvEncUnregisterResource(encoder, registered_input))) {
            BOOST_LOG(error) << "NvEnc: NvEncUnregisterResource() failed: " << last_nvenc_error_string;
            return false;
          }
          registered_input = nullptr;
        }
      }
      pipeline_depth_ = 1;
      BOOST_LOG(warning) << "NvEnc: cannot create an input for every picture in flight; encoding 1 at a time";
      if (!create_and_register_input_buffer()) {
        return false;
      }
    }

    BOOST_LOG(debug) << "NvEnc: requested encoded frame size " << stat_trackers::two_digits_after_decimal() % (client_config.bitrate / 8. / client_config.framerate) << " kB";

    {
      auto video_format_string = client_config.videoFormat == video::video_format_h264 ? "H.264 " :
                                 client_config.videoFormat == video::video_format_hevc ? "HEVC " :
                                 client_config.videoFormat == video::video_format_av1 ? "AV1 " :
                                                                  " ";
      std::string extra;
      if (init_params.enableEncodeAsync) {
        extra += " async";
      }
      if (buffer_is_10bit()) {
        extra += " 10-bit";
      }
      if (enc_config.rcParams.multiPass != NV_ENC_MULTI_PASS_DISABLED) {
        extra += " two-pass";
      }
      if (config.vbv_percentage_increase > 0 && custom_vbv_supported) {
        extra += std::format(" vbv+{}", config.vbv_percentage_increase);
      }
      if (encoder_params.rfi) {
        extra += " rfi";
      }
      if (init_params.enableUniDirectionalB) {
        extra += " hevc-unidirectional-b";
      }
      if (split_frame_encoding) {
        extra += std::format(" split-encode auto-forced ({} engines available)", encoder_engine_count);
      } else if (!config.split_encode && should_force_split_frame_encoding(nvenc_config {}, video::is_packed_mode(client_config.sbs_mode), client_config.videoFormat, encoder_params.width, encoder_engine_count)) {
        // Only when the option prevented a split this session would otherwise use.
        extra += " split-encode disabled by nvenc_split_encode";
      }
      if (enc_config.rcParams.enableAQ) {
        extra += " spatial-aq";
      }
      if (pipeline_depth_ > 1) {
        extra += std::format(" {} pictures in flight", pipeline_depth_);
      }

      BOOST_LOG(info) << "NvEnc: created encoder " << video_format_string << quality_preset_string_from_guid(init_params.presetGUID) << extra;
    }

    encoder_state = {};
    encoder_state.bitrate_reconfiguration_supported =
      get_encoder_cap(NV_ENC_CAPS_SUPPORT_DYN_BITRATE_CHANGE) != 0;
    encoder_state.custom_vbv_supported = custom_vbv_supported;
    encoder_state.framerate = client_config.framerate;
    encoder_state.vbv_percentage_increase = config.vbv_percentage_increase;
    encoder_state.initialize_params = init_params;
    // Never retain a pointer to create_encoder()'s stack-local configuration. Reconfiguration
    // installs a pointer to its own candidate copy for the duration of the driver call.
    encoder_state.initialize_params.encodeConfig = nullptr;
    encoder_state.encode_config = enc_config;
    // A previously admitted encoder can fail while this cold driver initialization runs.
    // Do not publish another usable session after that failure closes admission.
    if (blocked_encoder_cleanups.load(std::memory_order_acquire)) {
      return false;
    }
    fail_guard.disable();
    return true;
  }

  void nvenc_base::block_new_encoders() {
    if (!cleanup_blocked.exchange(true, std::memory_order_acq_rel)) {
      blocked_encoder_cleanups.fetch_add(1, std::memory_order_acq_rel);
      // Admission reopens once this session's teardown drains the submitted picture (normally
      // well under a second); retain_failed_encoder_until_exit() reports the terminal case.
      BOOST_LOG(error) << "NvEnc: retaining unfinished encoder resources until safe teardown; "
                          "new encoders wait until it drains the submitted picture.";
    }
  }

  bool nvenc_base::cleanup_succeeded(NVENCSTATUS status, const char *operation) {
    if (status == NV_ENC_SUCCESS) {
      return true;
    }
    if (!cleanup_blocked.load(std::memory_order_acquire)) {
      nvenc_failed(status);
      BOOST_LOG(error) << "NvEnc: " << operation << " failed: " << last_nvenc_error_string;
    }
    block_new_encoders();
    return false;
  }

  bool nvenc_base::unlock_slot(picture_slot_t &slot) {
    if (slot.phase.load(std::memory_order_acquire) != input_phase_t::locked) {
      return true;
    }
    if (stage_diagnostics) {
      stage_diagnostics->bitstream_unlock.first_point_now();
    }
    const auto status = nvenc->nvEncUnlockBitstream(encoder, slot.output_bitstream);
    if (stage_diagnostics) {
      stage_diagnostics->bitstream_unlock.second_point_now_and_log();
    }
    if (!cleanup_succeeded(status, "NvEncUnlockBitstream()")) {
      return false;
    }
    // Hands a retrieved picture's slot back to the submitting thread, which unmaps it on reuse.
    slot.phase.store(input_phase_t::mapped, std::memory_order_release);
    return true;
  }

  bool nvenc_base::input_registration_is_mapped(NV_ENC_REGISTERED_PTR registration) const noexcept {
    return registration && std::any_of(slots.begin(), slots.end(), [registration](const auto &slot) {
      return slot.mapped_registration == registration;
    });
  }

  bool nvenc_base::input_registration_in_flight(NV_ENC_REGISTERED_PTR registration) const noexcept {
    return registration && std::any_of(slots.begin(), slots.end(), [registration](const auto &slot) {
      if (slot.mapped_registration != registration) {
        return false;
      }
      const auto phase = slot.phase.load(std::memory_order_acquire);
      return phase == input_phase_t::submitted || phase == input_phase_t::completion_seen ||
             phase == input_phase_t::locked;
    });
  }

  bool nvenc_base::release_input_registration(NV_ENC_REGISTERED_PTR registration) {
    if (!registration || input_registration_in_flight(registration)) {
      return false;
    }
    for (auto &slot : slots) {
      if (slot.mapped_registration == registration && !unmap_slot(slot)) {
        return false;
      }
    }
    return true;
  }

#ifdef SUNSHINE_TESTS
  NV_ENC_REGISTERED_PTR nvenc_base::mapped_input_registration_for_test(unsigned slot) const noexcept {
    return slot < slots.size() ? slots[slot].mapped_registration : nullptr;
  }
#endif

  bool nvenc_base::unmap_slot(picture_slot_t &slot) {
    if (slot.phase.load(std::memory_order_acquire) != input_phase_t::mapped) {
      return slot.phase.load(std::memory_order_acquire) == input_phase_t::unmapped;
    }
    if (stage_diagnostics) {
      stage_diagnostics->input_unmap.first_point_now();
    }
    const auto status = nvenc->nvEncUnmapInputResource(encoder, slot.mapped_input);
    if (status == NV_ENC_SUCCESS) {
      slot.mapped_input = nullptr;
      slot.mapped_registration = nullptr;
      slot.phase.store(input_phase_t::unmapped, std::memory_order_release);
    }
    if (stage_diagnostics) {
      stage_diagnostics->input_unmap.second_point_now_and_log();
    }
    return cleanup_succeeded(status, "NvEncUnmapInputResource()");
  }

  bool nvenc_base::release_completed_input(picture_slot_t &slot) {
    return unlock_slot(slot) && unmap_slot(slot);
  }

  bool nvenc_base::submit_flush() {
    if (!encoder_used || flush_submitted) {
      return true;
    }
    if (async_event_handle && !flush_event_registered) {
      flush_event_handle = create_flush_event();
      if (!flush_event_handle) {
        return false;
      }
      NV_ENC_EVENT_PARAMS event {NV_ENC_EVENT_PARAMS_VER};
      event.completionEvent = flush_event_handle;
      if (!cleanup_succeeded(nvenc->nvEncRegisterAsyncEvent(encoder, &event), "flush event registration")) {
        return false;
      }
      flush_event_registered = true;
    }
    NV_ENC_PIC_PARAMS eos {NV_ENC_PIC_PARAMS_VER};
    eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
    eos.completionEvent = flush_event_handle;
    if (!cleanup_succeeded(nvenc->nvEncEncodePicture(encoder, &eos), "EOS submission")) {
      return false;
    }
    flush_submitted = true;
    flush_completed = !async_event_handle;
    return true;
  }

  bool nvenc_base::drain_slot(picture_slot_t &slot) {
    if (slot.phase.load(std::memory_order_acquire) == input_phase_t::submitted) {
      if (async_event_handle && !teardown_wait_ready(wait_for_async_event(slot.completion_event, 100), "picture completion")) {
        return false;
      }
      slot.phase.store(input_phase_t::completion_seen, std::memory_order_release);
    }
    if (slot.phase.load(std::memory_order_acquire) == input_phase_t::completion_seen) {
      NV_ENC_LOCK_BITSTREAM bitstream {NV_ENC_LOCK_BITSTREAM_VER};
      bitstream.outputBitstream = slot.output_bitstream;
      bitstream.doNotWait = 1;
      if (!cleanup_succeeded(nvenc->nvEncLockBitstream(encoder, &bitstream), "teardown bitstream lock")) {
        return false;
      }
      // Teardown discards this failed frame; a successful lock is still required before unmap.
      slot.phase.store(input_phase_t::locked, std::memory_order_release);
    }
    return release_completed_input(slot);
  }

  bool nvenc_base::drain_input() {
    // Teardown runs after any retrieving thread has stopped. Pictures complete and are locked in
    // submission order, so start with the oldest one still in flight.
    for (unsigned i = 0; i < pipeline_depth_; ++i) {
      if (!drain_slot(slots[(next_retrieve_slot + i) % pipeline_depth_])) {
        return false;
      }
    }
    return true;
  }

  bool nvenc_base::teardown_wait_ready(const nvenc_event_wait_result &result, const char *operation) {
    if (result.status == nvenc_event_wait_status::ready) {
      return true;
    }
    // A previous streaming timeout already closed admission. Still report the first native
    // wait/device failure during teardown so that the original timeout cannot hide its cause.
    if (!teardown_wait_failure_logged && (result.status == nvenc_event_wait_status::failed || device_removed(result))) {
      teardown_wait_failure_logged = true;
      BOOST_LOG(error) << "NvEnc: teardown " << operation << " wait failed; " << event_wait_diagnostics(result);
    }
    return false;
  }

  void nvenc_base::destroy_encoder() {
    // Native destruction keeps its texture/device, DLL and both events alive while this runs.
    // Production submitted sessions retire on a tracked teardown worker, including probes.
    // A permanently stuck driver retains that owner; process shutdown has its existing watchdog.
    const auto retry = [this](auto &&operation) {
      for (unsigned attempts = 0; !operation(); ++attempts) {
        block_new_encoders();
        if (attempts == 49) {
          retain_failed_encoder_until_exit();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    };
    retry([&] {
      return !encoder || (submit_flush() && drain_input() &&
                          (!encoder_used || flush_completed ||
                           (flush_completed = teardown_wait_ready(wait_for_flush_event(100), "EOS completion"))));
    });
    retry([&] {
      return release_encoder_resources();
    });
  }

  bool nvenc_base::release_encoder_resources() {
    for (auto &slot : slots) {
      if (slot.output_bitstream) {
        if (!cleanup_succeeded(nvenc->nvEncDestroyBitstreamBuffer(encoder, slot.output_bitstream), "NvEncDestroyBitstreamBuffer()")) {
          return false;
        }
        slot.output_bitstream = nullptr;
      }
    }
    if (flush_event_registered) {
      NV_ENC_EVENT_PARAMS event {NV_ENC_EVENT_PARAMS_VER};
      event.completionEvent = flush_event_handle;
      if (!cleanup_succeeded(nvenc->nvEncUnregisterAsyncEvent(encoder, &event), "flush event unregistration")) {
        return false;
      }
      flush_event_registered = false;
    }
    for (auto &slot : slots) {
      if (slot.event_registered) {
        NV_ENC_EVENT_PARAMS event_params = {NV_ENC_EVENT_PARAMS_VER};
        event_params.completionEvent = slot.completion_event;
        if (!cleanup_succeeded(nvenc->nvEncUnregisterAsyncEvent(encoder, &event_params), "NvEncUnregisterAsyncEvent()")) {
          return false;
        }
        slot.event_registered = false;
      }
    }
    for (auto &registered_input : registered_input_buffers) {
      if (registered_input) {
        if (!cleanup_succeeded(nvenc->nvEncUnregisterResource(encoder, registered_input), "NvEncUnregisterResource()")) {
          return false;
        }
        registered_input = nullptr;
      }
    }
    if (encoder) {
      if (!cleanup_succeeded(nvenc->nvEncDestroyEncoder(encoder), "NvEncDestroyEncoder()")) {
        return false;
      }
      encoder = nullptr;
    }

    encoder_state = {};
    encoder_params = {};
    hdr_metadata = {};
    for (auto &slot : slots) {
      // The derived class owns the events themselves until release_async_event().
      slot.completion_event = nullptr;
      slot.mapped_input = nullptr;
      slot.mapped_registration = nullptr;
      slot.phase.store(input_phase_t::unmapped, std::memory_order_relaxed);
      slot.frame_index = 0;
      slot.after_ref_frame_invalidation = false;
    }
    pipeline_depth_ = 1;
    next_submit_slot = 0;
    next_retrieve_slot = 0;
    in_flight_.store(0, std::memory_order_release);
    flush_event_handle = nullptr;
    flush_submitted = false;
    flush_completed = false;
    encoder_used = false;
    teardown_wait_failure_logged = false;
    if (cleanup_blocked.exchange(false, std::memory_order_acq_rel)) {
      blocked_encoder_cleanups.fetch_sub(1, std::memory_order_acq_rel);
    }
    return true;
  }

  bool nvenc_base::wait_for_frame_completion(unsigned slot_index) {
    using namespace std::chrono_literals;
    // The encoder gets 250 ms from submission, or from its input's completion when the GPU was
    // still producing the input. Such a picture waits on upstream work that no encoder rebuild can
    // speed up: live, the game's first frame-generation enable kept the host's conversion off the
    // GPU for about 300 ms, and failing at 250 ms blocked new encoders and rebuilt the session and
    // the game's export ring. Upstream work is bounded by the GPU timeout horizon (2 s, Windows'
    // default TDR delay) instead; a hung GPU still ends there or by device removal. With pictures
    // in flight the budget starts when the wait for this one does: once the previous picture
    // completed, the encoder's next one.
    constexpr auto encoder_budget = 250ms;
    constexpr auto upstream_limit = 2000ms;
    const auto &slot = slots[slot_index];
    const auto frame_index = slot.frame_index;
    const auto started = async_wait_clock_now();
    auto deadline = started + encoder_budget;
    const auto elapsed_ms = [&] {
      return std::chrono::duration_cast<std::chrono::milliseconds>(async_wait_clock_now() - started).count();
    };
    input_producer_progress_t producer;
    const auto observe_producer = [&] {
      const bool was_pending = producer.state == input_producer_state::pending;
      producer.observe(poll_input_producer(slot_index), elapsed_ms());
      if (was_pending || producer.state == input_producer_state::pending) {
        deadline = std::min(started + upstream_limit, std::max(deadline, async_wait_clock_now() + encoder_budget));
      }
    };
    auto result = wait_for_async_event(slot.completion_event, 100);
    const bool soft_timeout = result.status == nvenc_event_wait_status::timeout && !device_removed(result);
    if (soft_timeout) {
      observe_producer();
    }
    if (soft_timeout && async_wait_clock_now() < deadline) {
      BOOST_LOG(warning) << "NvEnc: frame " << frame_index << " exceeded the 100 ms completion wait; "
                         << (producer.state == input_producer_state::pending ?
                               "its input is still being produced, so the encoder's 250 ms budget starts when the input completes (2000 ms at most); " :
                               "allowing up to 250 ms total; ")
                         << producer.describe(elapsed_ms()) << video_memory_diagnostics();
      // Keep waiting for this same picture: its input stays mapped and NVENC owns it until it
      // completes, so neither a resubmission nor a conversion into it may happen meanwhile.
      while (result.status == nvenc_event_wait_status::timeout && !device_removed(result)) {
        const auto now = async_wait_clock_now();
        if (now >= deadline) {
          break;
        }
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        result = wait_for_async_event(slot.completion_event, static_cast<std::uint32_t>(std::min(remaining, 25ms).count()));
        if (producer.state == input_producer_state::pending) {
          observe_producer();
        }
      }
    }
    // A timed wait may return before this thread gets scheduled again. Its completion event
    // can be signaled meanwhile, including after the last grace slice: do not rebuild an encoder
    // whose picture is already complete. This poll adds no wait to either timeout budget.
    if (result.status == nvenc_event_wait_status::timeout && !device_removed(result)) {
      result = wait_for_async_event(slot.completion_event, 0);
    }
    if (result.status == nvenc_event_wait_status::ready) {
      if (soft_timeout) {
        const auto elapsed = elapsed_ms();
        BOOST_LOG(info) << "NvEnc: frame " << frame_index << " completed after soft timeout in "
                        << elapsed << " ms; " << producer.describe(elapsed) << video_memory_diagnostics();
      }
      return true;
    }

    const auto elapsed = elapsed_ms();
    if (result.status == nvenc_event_wait_status::failed) {
      BOOST_LOG(error) << "NvEnc: frame " << frame_index << " completion event wait failed after "
                       << elapsed << " ms; " << event_wait_diagnostics(result);
    } else if (device_removed(result)) {
      BOOST_LOG(error) << "NvEnc: frame " << frame_index << " device removed during encode wait after "
                       << elapsed << " ms; " << event_wait_diagnostics(result);
    } else {
      BOOST_LOG(error) << "NvEnc: frame " << frame_index << " encode wait timeout after "
                       << elapsed << " ms (250 ms after submission or after its input completed, 2000 ms at most); "
                       << event_wait_diagnostics(result)
                       << "; " << producer.describe(elapsed) << video_memory_diagnostics();
    }
    return false;
  }

  nvenc_encoded_frame nvenc_base::encode_frame(
    uint64_t frame_index,
    bool force_idr,
    std::vector<std::uint8_t> frame_buffer
  ) {
    if (!submit_frame(frame_index, force_idr)) {
      return {};
    }
    return retrieve_frame(std::move(frame_buffer));
  }

  bool nvenc_base::submit_frame(uint64_t frame_index, bool force_idr) {
    if (!encoder || cleanup_blocked.load(std::memory_order_acquire) || input_waits_for_retirement()) {
      return false;
    }

    const unsigned slot_index = next_submit_slot;
    auto &slot = slots[slot_index];
    // A retrieved picture's input stays mapped until its slot is reused: this thread maps and
    // unmaps, the retrieving one only locks bitstreams (NVENC's asynchronous model).
    if (slot.phase.load(std::memory_order_acquire) == input_phase_t::mapped && !unmap_slot(slot)) {
      return false;
    }
    if (slot.phase.load(std::memory_order_acquire) != input_phase_t::unmapped) {
      // Still in flight: the caller submits at most pipeline_depth() pictures before retrieving.
      return false;
    }

    assert(slot.output_bitstream);

    const auto registered_input = prepare_input(slot_index);
    if (!registered_input) {
      BOOST_LOG(error) << "NvEnc: no registered input prepared for picture " << slot_index;
      return false;
    }

    NV_ENC_MAP_INPUT_RESOURCE mapped_input_buffer = {NV_ENC_MAP_INPUT_RESOURCE_VER};
    mapped_input_buffer.registeredResource = registered_input;

    if (stage_diagnostics) {
      stage_diagnostics->input_map.first_point_now();
    }
    const auto map_status = nvenc->nvEncMapInputResource(encoder, &mapped_input_buffer);
    if (map_status == NV_ENC_SUCCESS) {
      slot.mapped_input = mapped_input_buffer.mappedResource;
      slot.mapped_registration = registered_input;
      slot.phase.store(input_phase_t::mapped, std::memory_order_release);
    }
    if (stage_diagnostics) {
      stage_diagnostics->input_map.second_point_now_and_log();
    }
    if (nvenc_failed(map_status)) {
      BOOST_LOG(error) << "NvEnc: NvEncMapInputResource() failed: " << last_nvenc_error_string;
      return false;
    }
    auto unmap_guard = util::fail_guard([this, &slot] {
      if (!release_completed_input(slot)) {
        block_new_encoders();
      }
    });

    NV_ENC_PIC_PARAMS pic_params = {NV_ENC_PIC_PARAMS_VER};
    pic_params.inputWidth = encoder_params.width;
    pic_params.inputHeight = encoder_params.height;
    pic_params.encodePicFlags = force_idr ? NV_ENC_PIC_FLAG_FORCEIDR : 0;
    pic_params.inputTimeStamp = frame_index;
    pic_params.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pic_params.inputBuffer = mapped_input_buffer.mappedResource;
    pic_params.bufferFmt = mapped_input_buffer.mappedBufferFmt;
    pic_params.outputBitstream = slot.output_bitstream;
    pic_params.completionEvent = slot.completion_event;

    if (encoder_params.video_format == video::video_format_hevc) {
      pic_params.codecPicParams.hevcPicParams.pMasteringDisplay =
        hdr_metadata.mastering_display ? &*hdr_metadata.mastering_display : nullptr;
      pic_params.codecPicParams.hevcPicParams.pMaxCll =
        hdr_metadata.content_light_level ? &*hdr_metadata.content_light_level : nullptr;
    } else if (encoder_params.video_format == video::video_format_av1) {
      pic_params.codecPicParams.av1PicParams.pMasteringDisplay =
        hdr_metadata.mastering_display ? &*hdr_metadata.mastering_display : nullptr;
      pic_params.codecPicParams.av1PicParams.pMaxCll =
        hdr_metadata.content_light_level ? &*hdr_metadata.content_light_level : nullptr;
    }

    if (async_event_handle) {
      mark_input_producer_end(slot_index);
    }
    last_submit_ = {};
    // Timed for the encode loop's 20 s line (last_frame_timing(), last_submit_timing()).
    std::chrono::steady_clock::time_point stage_started;
    if (stage_diagnostics) {
      stage_started = std::chrono::steady_clock::now();
    }
    // Everything the retrieving thread reads about this picture is written before the phase
    // store below hands the slot over.
    slot.frame_index = frame_index;
    slot.after_ref_frame_invalidation = encoder_state.rfi_needs_confirmation;
    const auto submit_status = nvenc->nvEncEncodePicture(encoder, &pic_params);
    const bool accepted = submit_status == NV_ENC_SUCCESS || submit_status == NV_ENC_ERR_NEED_MORE_INPUT;
    if (accepted) {
      encoder_used = true;
      // Invalidation is confirmed by the first picture submitted after it, and a later
      // invalidation extends to this one, in flight or not.
      encoder_state.rfi_needs_confirmation = false;
      encoder_state.last_encoded_frame_index = frame_index;
      next_submit_slot = (slot_index + 1) % pipeline_depth_;
      in_flight_.fetch_add(1, std::memory_order_acq_rel);
      slot.phase.store(input_phase_t::submitted, std::memory_order_release);
    }
    if (stage_diagnostics) {
      last_submit_ = std::chrono::steady_clock::now() - stage_started;
    }
    if (nvenc_failed(submit_status)) {
      BOOST_LOG(error) << "NvEnc: NvEncEncodePicture() failed: " << last_nvenc_error_string;
      return false;
    }
    unmap_guard.disable();
    return true;
  }

  nvenc_encoded_frame nvenc_base::retrieve_frame(std::vector<std::uint8_t> frame_buffer) {
    if (!encoder || cleanup_blocked.load(std::memory_order_acquire)) {
      return {};
    }
    const unsigned slot_index = next_retrieve_slot;
    auto &slot = slots[slot_index];
    if (slot.phase.load(std::memory_order_acquire) != input_phase_t::submitted) {
      return {};
    }
    // A picture that did not complete, lock and unlock keeps its resources for teardown.
    auto block_guard = util::fail_guard([this] {
      block_new_encoders();
    });

    NV_ENC_LOCK_BITSTREAM lock_bitstream = {NV_ENC_LOCK_BITSTREAM_VER};
    lock_bitstream.outputBitstream = slot.output_bitstream;
    lock_bitstream.doNotWait = async_event_handle ? 1 : 0;

    last_completion_wait_ = {};
    if (async_event_handle) {
      std::chrono::steady_clock::time_point stage_started;
      if (stage_diagnostics) {
        stage_started = std::chrono::steady_clock::now();
        stage_diagnostics->completion_wait.first_point(stage_started);
      }
      const bool ready = wait_for_frame_completion(slot_index);
      if (ready) {
        slot.phase.store(input_phase_t::completion_seen, std::memory_order_release);
      }
      if (stage_diagnostics) {
        const auto stage_ended = std::chrono::steady_clock::now();
        stage_diagnostics->completion_wait.second_point_and_log(stage_ended);
        last_completion_wait_ = stage_ended - stage_started;
      }
      if (!ready) {
        return {};
      }
    } else {
      slot.phase.store(input_phase_t::completion_seen, std::memory_order_release);
    }

    if (stage_diagnostics) {
      stage_diagnostics->bitstream_lock.first_point_now();
    }
    const auto lock_status = nvenc->nvEncLockBitstream(encoder, &lock_bitstream);
    if (lock_status == NV_ENC_SUCCESS) {
      slot.phase.store(input_phase_t::locked, std::memory_order_release);
    }
    if (stage_diagnostics) {
      stage_diagnostics->bitstream_lock.second_point_now_and_log();
    }
    if (nvenc_failed(lock_status)) {
      BOOST_LOG(error) << "NvEnc: NvEncLockBitstream() failed: " << last_nvenc_error_string;
      return {};
    }

    const auto frame_average_qp = lock_bitstream.frameAvgQP;
    const auto frame_satd = lock_bitstream.frameSatd;
    auto data_pointer = (uint8_t *) lock_bitstream.bitstreamBufferPtr;
    // The ENCODED_PACKET_QUEUE_LIMIT bounds how many of these buffers can be in flight. Reusing
    // their capacity removes a large allocation from the encode path while still copying before
    // NvEncUnlockBitstream(), as required by the NVENC ownership contract.
    if (stage_diagnostics) {
      stage_diagnostics->bitstream_copy.first_point_now();
    }
    frame_buffer.assign(
      data_pointer,
      data_pointer + lock_bitstream.bitstreamSizeInBytes
    );
    if (stage_diagnostics) {
      stage_diagnostics->bitstream_copy.second_point_now_and_log();
    }
    nvenc_encoded_frame encoded_frame {
      std::move(frame_buffer),
      lock_bitstream.outputTimeStamp,
      lock_bitstream.pictureType == NV_ENC_PIC_TYPE_IDR,
      slot.after_ref_frame_invalidation,
    };

    if (encoded_frame.idr) {
      BOOST_LOG(debug) << "NvEnc: idr frame " << encoded_frame.frame_index;
    }

    // One picture at a time keeps its whole cycle on one thread, as before. With pictures in
    // flight the unlock hands the slot back, and the submitting thread unmaps it on reuse.
    if (!(pipeline_depth_ == 1 ? release_completed_input(slot) : unlock_slot(slot))) {
      return {};
    }
    block_guard.disable();
    next_retrieve_slot = (slot_index + 1) % pipeline_depth_;
    in_flight_.fetch_sub(1, std::memory_order_acq_rel);

    encoder_state.frame_size_logger.collect_and_log(encoded_frame.data.size() / 1000.);
    // Both values are returned by NV_ENC_LOCK_BITSTREAM without enabling the substantially richer
    // getRCStats path. When diagnostics are disabled, each logger is only one predictable branch.
    encoder_state.frame_qp_logger.collect_and_log(frame_average_qp);
    encoder_state.frame_satd_logger.collect_and_log(frame_satd);

    return encoded_frame;
  }

  bool nvenc_base::reconfigure_bitrate(int bitrate_kbps) {
    // A picture in flight would encode under whichever configuration the driver applies first:
    // refuse, and the caller rebuilds the session as for any other refusal.
    if (!encoder || cleanup_blocked.load(std::memory_order_acquire) || frames_in_flight() != 0 || !encoder_state.bitrate_reconfiguration_supported) {
      return false;
    }

    const auto rate_control = nvenc_rate_control_values(
      bitrate_kbps,
      encoder_state.framerate,
      encoder_state.vbv_percentage_increase,
      encoder_state.custom_vbv_supported
    );
    if (!rate_control) {
      BOOST_LOG(error) << "NvEnc: refusing invalid bitrate-only reconfiguration";
      return false;
    }

    NV_ENC_CONFIG candidate_config = encoder_state.encode_config;
    candidate_config.rcParams.averageBitRate = rate_control->average_bitrate;
    if (rate_control->vbv_buffer_size) {
      candidate_config.rcParams.vbvBufferSize = *rate_control->vbv_buffer_size;
    }

    // Treat an identical request as a successful no-op. This preserves the live session without
    // asking the driver to reset any internal rate-control history.
    if (candidate_config.rcParams.averageBitRate == encoder_state.encode_config.rcParams.averageBitRate && candidate_config.rcParams.vbvBufferSize == encoder_state.encode_config.rcParams.vbvBufferSize) {
      return true;
    }

    NV_ENC_RECONFIGURE_PARAMS reconfigure_params = {NV_ENC_RECONFIGURE_PARAMS_VER};
    reconfigure_params.reInitEncodeParams = encoder_state.initialize_params;
    reconfigure_params.reInitEncodeParams.encodeConfig = &candidate_config;
    reconfigure_params.resetEncoder = 0;
    reconfigure_params.forceIDR = 0;

    if (nvenc_failed(nvenc->nvEncReconfigureEncoder(encoder, &reconfigure_params))) {
      BOOST_LOG(warning) << "NvEnc: bitrate-only NvEncReconfigureEncoder() failed: "
                         << last_nvenc_error_string
                         << "; rebuilding the encode session";
      return false;
    }

    // Commit only after the driver accepted the complete candidate. A failed call leaves these
    // snapshots untouched, allowing capture_async's existing proven-mode rebuild to remain the
    // sole fallback authority.
    encoder_state.encode_config = candidate_config;
    BOOST_LOG(info) << "NvEnc: reconfigured bitrate to " << bitrate_kbps
                    << "kbps without resetting the session or forcing an IDR";
    return true;
  }

  nvenc_base::rfi_plan_e nvenc_base::plan_ref_frame_invalidation(uint64_t first_frame, uint64_t last_frame) const {
    if (cleanup_blocked.load(std::memory_order_acquire) || !encoder || !encoder_params.rfi) {
      return rfi_plan_e::refused;
    }
    if (first_frame >= encoder_state.last_rfi_range.first && last_frame <= encoder_state.last_rfi_range.second) {
      return rfi_plan_e::done;
    }
    if (last_frame < first_frame) {
      return rfi_plan_e::malformed;
    }
    // A range that starts after the last submitted picture names nothing this encoder made.
    // The unsigned count below would wrap to zero for the very next index and "invalidate" an
    // empty range without recovering anything: answer with an IDR instead.
    if (first_frame > encoder_state.last_encoded_frame_index) {
      return rfi_plan_e::too_large;
    }
    // The range extends to the last submitted picture: those in flight may reference the lost frames.
    if (encoder_state.last_encoded_frame_index - first_frame + 1 >= encoder_params.ref_frames_in_dpb) {
      return rfi_plan_e::too_large;
    }
    return rfi_plan_e::invalidate;
  }

  bool nvenc_base::would_invalidate_ref_frames(uint64_t first_frame, uint64_t last_frame) const {
    return plan_ref_frame_invalidation(first_frame, last_frame) == rfi_plan_e::invalidate;
  }

  nvenc_base::ref_frame_invalidation_e nvenc_base::invalidate_ref_frames(uint64_t first_frame, uint64_t last_frame) {
    const auto plan = plan_ref_frame_invalidation(first_frame, last_frame);
    if (plan == rfi_plan_e::refused) {
      return ref_frame_invalidation_e::needs_idr;
    }

    if (plan == rfi_plan_e::done) {
      BOOST_LOG(debug) << "NvEnc: rfi request " << first_frame << "-" << last_frame << " already done";
      return ref_frame_invalidation_e::unchanged;
    }

    encoder_state.rfi_needs_confirmation = true;

    if (plan == rfi_plan_e::malformed) {
      BOOST_LOG(error) << "NvEnc: invaid rfi request " << first_frame << "-" << last_frame << ", generating IDR";
      return ref_frame_invalidation_e::needs_idr;
    }

    BOOST_LOG(debug) << "NvEnc: rfi request " << first_frame << "-" << last_frame << " expanding to last encoded frame " << encoder_state.last_encoded_frame_index;
    last_frame = encoder_state.last_encoded_frame_index;

    encoder_state.last_rfi_range = {first_frame, last_frame};

    if (plan == rfi_plan_e::too_large) {
      BOOST_LOG(debug) << "NvEnc: rfi request too large, generating IDR";
      return ref_frame_invalidation_e::needs_idr;
    }

    // Only the invalidation itself needs no picture in flight (the caller retrieves them first:
    // would_invalidate_ref_frames()). Should one still be in flight, fall back to an IDR.
    if (frames_in_flight() != 0) {
      BOOST_LOG(debug) << "NvEnc: rfi request with a picture in flight, generating IDR";
      return ref_frame_invalidation_e::needs_idr;
    }

    for (auto i = first_frame; i <= last_frame; i++) {
      if (nvenc_failed(nvenc->nvEncInvalidateRefFrames(encoder, i))) {
        BOOST_LOG(error) << "NvEnc: NvEncInvalidateRefFrames() " << i << " failed: " << last_nvenc_error_string;
        return ref_frame_invalidation_e::needs_idr;
      }
    }

    return ref_frame_invalidation_e::applied;
  }

  bool nvenc_base::nvenc_failed(NVENCSTATUS status) {
    auto status_string = [](NVENCSTATUS status) -> std::string {
      switch (status) {
#define nvenc_status_case(x) \
  case x: \
    return #x;
        nvenc_status_case(NV_ENC_SUCCESS);
        nvenc_status_case(NV_ENC_ERR_NO_ENCODE_DEVICE);
        nvenc_status_case(NV_ENC_ERR_UNSUPPORTED_DEVICE);
        nvenc_status_case(NV_ENC_ERR_INVALID_ENCODERDEVICE);
        nvenc_status_case(NV_ENC_ERR_INVALID_DEVICE);
        nvenc_status_case(NV_ENC_ERR_DEVICE_NOT_EXIST);
        nvenc_status_case(NV_ENC_ERR_INVALID_PTR);
        nvenc_status_case(NV_ENC_ERR_INVALID_EVENT);
        nvenc_status_case(NV_ENC_ERR_INVALID_PARAM);
        nvenc_status_case(NV_ENC_ERR_INVALID_CALL);
        nvenc_status_case(NV_ENC_ERR_OUT_OF_MEMORY);
        nvenc_status_case(NV_ENC_ERR_ENCODER_NOT_INITIALIZED);
        nvenc_status_case(NV_ENC_ERR_UNSUPPORTED_PARAM);
        nvenc_status_case(NV_ENC_ERR_LOCK_BUSY);
        nvenc_status_case(NV_ENC_ERR_NOT_ENOUGH_BUFFER);
        nvenc_status_case(NV_ENC_ERR_INVALID_VERSION);
        nvenc_status_case(NV_ENC_ERR_MAP_FAILED);
        nvenc_status_case(NV_ENC_ERR_NEED_MORE_INPUT);
        nvenc_status_case(NV_ENC_ERR_ENCODER_BUSY);
        nvenc_status_case(NV_ENC_ERR_EVENT_NOT_REGISTERD);
        nvenc_status_case(NV_ENC_ERR_GENERIC);
        nvenc_status_case(NV_ENC_ERR_INCOMPATIBLE_CLIENT_KEY);
        nvenc_status_case(NV_ENC_ERR_UNIMPLEMENTED);
        nvenc_status_case(NV_ENC_ERR_RESOURCE_REGISTER_FAILED);
        nvenc_status_case(NV_ENC_ERR_RESOURCE_NOT_REGISTERED);
        nvenc_status_case(NV_ENC_ERR_RESOURCE_NOT_MAPPED);
        nvenc_status_case(NV_ENC_ERR_NEED_MORE_OUTPUT);
        // Newer versions of sdk may add more constants, look for them at the end of NVENCSTATUS enum
#undef nvenc_status_case
        default:
          return std::to_string(status);
      }
    };

    last_nvenc_error_string.clear();
    if (status != NV_ENC_SUCCESS) {
      last_nvenc_error_string += status_string(status);
      return true;
    }

    return false;
  }

}  // namespace nvenc
