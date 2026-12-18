/**
 * @file src/video_format.h
 * @brief The codec numbers the client and host exchange as `videoFormat`.
 */
#pragma once

namespace video {
  /// Values of `config_t::videoFormat`, as the client sends them in `x-nv-vqos[0].bitStreamFormat`.
  inline constexpr int video_format_h264 = 0;
  inline constexpr int video_format_hevc = 1;
  inline constexpr int video_format_av1 = 2;
}  // namespace video
