/**
 * @file src/video_encode_session.cpp
 * @brief The native encoder session's forwarding to its encode device and NVENC encoder.
 */
// standard includes
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// local includes
#include "logging.h"
#include "nvenc/nvenc_base.h"
#include "video.h"
#include "video_encode_session.h"

using namespace std::literals;

namespace video {

  nvenc_encode_session_t::nvenc_encode_session_t(platf::native_encode_owner_t encode_device):
      device(std::move(encode_device)),
      encoder(device->encoder()) {
  }

  int nvenc_encode_session_t::convert(platf::img_t &img) {
    return device->convert(img);
  }

  int nvenc_encode_session_t::convert_with_encode_target(
    platf::img_t &img,
    const std::chrono::steady_clock::time_point next_encode_target
  ) {
    return device->convert_with_encode_target(img, next_encode_target);
  }

  bool nvenc_encode_session_t::needs_conversion_poll() const {
    return device->needs_conversion_poll();
  }

  bool nvenc_encode_session_t::depth_edit_pending() const {
    return device->depth_edit_pending();
  }

  bool nvenc_encode_session_t::advance_pending_conversion(const std::chrono::steady_clock::time_point deadline) {
    return device->advance_pending_conversion(deadline);
  }

  bool nvenc_encode_session_t::conversion_repeats_pending_picture() const {
    return device->conversion_repeats_pending_picture();
  }

  void nvenc_encode_session_t::set_external_frame_wake(std::function<void()> wake) {
    device->set_external_frame_wake(std::move(wake));
  }

  bool nvenc_encode_session_t::conversion_kept_input() const {
    return device->conversion_kept_input();
  }

  bool nvenc_encode_session_t::external_frame_held() const {
    return device->external_frame_held();
  }

  bool nvenc_encode_session_t::capture_paced() const {
    return device->capture_paced();
  }

  bool nvenc_encode_session_t::set_stream_gamma(stream_gamma_mode_e mode) {
    return device->set_stream_gamma(mode);
  }

  stream_gamma_mode_e nvenc_encode_session_t::stream_gamma_mode() const {
    return device->stream_gamma_mode();
  }

  float nvenc_encode_session_t::stream_gamma_white_nits() const {
    return device->stream_gamma_white_nits();
  }

  bool nvenc_encode_session_t::stream_is_hdr() const {
    return colorspace_is_hdr(device->colorspace);
  }

  std::optional<std::chrono::steady_clock::time_point> nvenc_encode_session_t::rendered_content_timestamp() const {
    return device->rendered_content_timestamp();
  }

  void nvenc_encode_session_t::request_idr_frame() {
    force_idr = true;
  }

  void nvenc_encode_session_t::request_normal_frame() {
    force_idr = false;
  }

  bool nvenc_encode_session_t::invalidate_ref_frames(int64_t first_frame, int64_t last_frame) {
    using result_e = nvenc::nvenc_base::ref_frame_invalidation_e;
    const auto result = encoder.invalidate_ref_frames(first_frame, last_frame);
    if (result == result_e::needs_idr) {
      force_idr = true;
    }
    return result != result_e::unchanged;
  }

  /** With pictures in flight: whether invalidate_ref_frames() must first wait for them, because it
   *  would invalidate (an already handled, malformed or too-large range is decided at once). */
  bool nvenc_encode_session_t::invalidation_needs_drain(int64_t first_frame, int64_t last_frame) const {
    return encoder.frames_in_flight() != 0 &&
           encoder.would_invalidate_ref_frames(first_frame, last_frame);
  }

  bool nvenc_encode_session_t::reconfigure_bitrate(int bitrate_kbps) {
    return encoder.reconfigure_bitrate(bitrate_kbps);
  }

  nvenc::nvenc_encoded_frame nvenc_encode_session_t::encode_frame(
    uint64_t frame_index,
    std::vector<std::uint8_t> &&frame_buffer
  ) {
    auto result = encoder.encode_frame(
      frame_index,
      force_idr,
      std::move(frame_buffer)
    );
    force_idr = false;
    retire_input_reads();
    return result;
  }

  nvenc::nvenc_base::frame_timing_t nvenc_encode_session_t::last_frame_timing() const {
    return encoder.last_frame_timing();
  }

  /** This process's video memory on the encoder's adapter (nvenc_base::video_memory_diagnostics()). */
  std::string nvenc_encode_session_t::video_memory_diagnostics() const {
    return encoder.video_memory_diagnostics();
  }

  /** NVENC pictures that may be in flight (nvenc_base::pipeline_depth()). */
  unsigned nvenc_encode_session_t::pipeline_depth() const {
    return encoder.pipeline_depth();
  }

  bool nvenc_encode_session_t::input_waits_for_retirement() const noexcept {
    return encoder.input_waits_for_retirement();
  }

  void nvenc_encode_session_t::retire_input_reads() {
    // Nonblocking fallback for export slots whose conversion reads completed.
    // The receiver's read-fence wait normally hands them back without this check.
    device->encoder_consumed_input();
  }

  /** Encode thread, with pictures in flight: hand off the current converted input. */
  bool nvenc_encode_session_t::submit_frame(uint64_t frame_index) {
    const bool submitted = encoder.submit_frame(frame_index, force_idr);
    force_idr = false;
    retire_input_reads();
    return submitted;
  }

  /** Retrieving thread: the oldest submitted picture, waited for (nvenc_base::retrieve_frame()). */
  nvenc::nvenc_encoded_frame nvenc_encode_session_t::retrieve_frame() {
    return encoder.retrieve_frame(acquire_frame_buffer());
  }

  std::chrono::nanoseconds nvenc_encode_session_t::last_submit_timing() const {
    return encoder.last_submit_timing();
  }

  hdr_info_t nvenc_encode_session_t::hdr_info() const {
    auto info = std::make_unique<hdr_info_raw_t>(false);
    if (colorspace_is_hdr(device->colorspace)) {
      if (device->hdr_metadata) {
        info->metadata = *device->hdr_metadata;
        info->enabled = true;
      } else {
        BOOST_LOG(error) << "Couldn't get display hdr metadata when colorspace selection indicates it should have one";
      }
    }
    return info;
  }

  std::future<void> nvenc_encode_session_t::retire() && {
    return std::move(device).retire();
  }

  std::vector<std::uint8_t> nvenc_encode_session_t::acquire_frame_buffer() {
    return frame_buffer_pool->acquire();
  }

  void nvenc_encode_session_t::recycle_frame_buffer(std::vector<std::uint8_t> &&frame_buffer) {
    frame_buffer_pool->recycle(std::move(frame_buffer));
  }

  const std::shared_ptr<encoded_frame_buffer_pool_t> &nvenc_encode_session_t::frame_pool() const {
    return frame_buffer_pool;
  }
}  // namespace video
