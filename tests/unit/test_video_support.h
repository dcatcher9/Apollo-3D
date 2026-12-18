/**
 * @file tests/unit/test_video_support.h
 * @brief Includes and the source reader shared by the test_video*.cpp files.
 */

#pragma once

#include "../tests_common.h"
#include "test_estimator_sources.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <src/depth_coordinate_v2.h>
#include <src/generated/sbs_adaptive_state_contract.h>
#include <src/host_sbs/shader_cache.h>
#include <src/host_sbs/subtitle_publication.h>
#include <src/host_subtitle_context.h>
#include <src/model_manager.h>
#include <src/nvenc/nvenc_base.h>
#include <src/nvenc/nvenc_config.h>
#include <src/platform/windows/video_dom_client.h>
#include <src/prod_zipdepth_convex2x.h>
#include <src/tracked_async_worker.h>
#include <src/video.h>
#include <src/video_colorspace.h>
#include <src/video_depth_estimator.h>
#include <thread>
#include <tuple>
#include <vector>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <src/host_sbs/observation_handoff.h>
#include <src/nvenc/nvenc_d3d11.h>
#include <src/platform/windows/display.h>
#include <src/platform/windows/display_config.h>
#include <src/platform/windows/display_shader_manifest.h>
#include <wrl/client.h>
#include <wincodec.h>
#include <tests/fixtures/host_sbs_adaptive_camera_state.h>
#include <tests/fixtures/d3d11_device_release.h>

namespace {

  inline std::string read_source_file(const std::string &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
      return {};
    }
    std::string source {
      std::istreambuf_iterator<char> {input},
      std::istreambuf_iterator<char> {}
    };
    // Source-string contracts describe repository text, not the checkout's newline policy.
    // Normalize Windows CRLF so the same assertions run on native Windows and Unix worktrees.
    std::erase(source, '\r');
    return source;
  }

}  // namespace
