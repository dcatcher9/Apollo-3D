/**
 * @file src/depth_coordinate_v2.h
 * @brief CPU-side contract for the production Host SBS raw-coordinate V2 GPU pipeline.
 */
#pragma once

#include "stereo_volume.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

#include "generated/depth_coordinate_v2_contract.h"

namespace models::depth_coordinate_v2 {

  constexpr bool convergence_curve_is_valid(const float value) {
    return value == convergence_curve_default;
  }

  // File schemas are intentionally independent of the GPU/algorithm contract schema. A JSON
  // layout change must bump the relevant value without pretending the coordinate math changed.
  inline constexpr std::uint32_t v2_state_dump_schema = 20u;
  inline constexpr std::uint32_t v2_frame_stats_dump_schema = 3u;
  inline constexpr std::uint32_t reserved_calibration_revision = 0xffffffffu;

  constexpr bool calibration_revision_word_is_valid(const std::uint32_t revision) {
    return revision != reserved_calibration_revision;
  }

  constexpr bool acquired_calibration_revision_is_valid(const std::uint32_t revision) {
    return revision > 0u && calibration_revision_word_is_valid(revision);
  }

  static_assert(calibration_revision_word_is_valid(0u));
  static_assert(calibration_revision_word_is_valid(1u));
  static_assert(!calibration_revision_word_is_valid(reserved_calibration_revision));
  static_assert(!acquired_calibration_revision_is_valid(0u));
  static_assert(acquired_calibration_revision_is_valid(1u));
  static_assert(!acquired_calibration_revision_is_valid(reserved_calibration_revision));

  inline constexpr float raw_coordinate_scale_authentication_tolerance = 2.0e-6f;
  inline constexpr float requested_gain_authentication_tolerance = 1.0e-7f;

  constexpr bool joint_plane_mode_word_is_valid(const std::uint32_t mode) {
    return mode == adaptive_policy_id;
  }

  constexpr std::uint32_t camera_center_integrity_for_words(
    const std::uint32_t center_bits,
    const std::uint32_t inverse_scale_bits,
    const std::uint32_t convergence_curve_bits,
    const std::uint32_t calibration_revision_bits,
    const std::uint32_t joint_plane_mode_word = adaptive_policy_id
  ) {
    std::uint32_t checksum = 0u;
    checksum = (checksum ^ center_bits) * 16777619u;
    checksum = (checksum ^ inverse_scale_bits) * 16777619u;
    checksum = (checksum ^ convergence_curve_bits) * 16777619u;
    checksum = (checksum ^ calibration_revision_bits) * 16777619u;
    checksum = (checksum ^ joint_plane_mode_word) * 16777619u;
    return checksum;
  }

  constexpr std::uint32_t camera_center_integrity_for_state_words(const state_words_t &words) {
    auto checksum = camera_center_integrity_for_words(
      words[center], words[inverse_scale], words[convergence_curve],
      words[calibration_revision], words[joint_plane_mode_bits]);
    for (std::size_t index = gain_last_observation_low; index < state_float_count; ++index) {
      checksum = (checksum ^ words[index]) * 16777619u;
    }
    return checksum;
  }

  static_assert(state_initial_words[joint_plane_mode_bits] == adaptive_policy_id);
  static_assert(state_initial_words[camera_center_integrity_bits] ==
    camera_center_integrity_for_state_words(state_initial_words));

  inline bool adaptive_camera_tail_is_valid(const state_words_t &words) {
    const auto mode = words[joint_plane_mode_bits];
    const auto f = [&](std::size_t index) { return std::bit_cast<float>(words[index]); };
    const auto clock = [&](std::size_t low) {
      return std::uint64_t(words[low]) | (std::uint64_t(words[low + 1u]) << 32u);
    };
    const auto count = words[gain_seed_count];
    const auto last = clock(gain_last_observation_low);
    const auto first = clock(gain_seed_first_low);
    const auto seed_last = clock(gain_seed_last_low);
    if (mode != adaptive_policy_id || words[gain_clock_armed] > 1u || count > 1u ||
        words[gain_reserved1] != 0u ||
        (words[gain_pending_floor_ratio_bits] != 0u && (words[gain_clock_armed] != 0u || count != 1u ||
          !std::isfinite(f(gain_pending_floor_ratio_bits)) || f(gain_pending_floor_ratio_bits) < host_floor_min_ratio ||
          f(gain_pending_floor_ratio_bits) > host_floor_max_ratio)) ||
        (words[gain_clock_armed] != 0u && last == 0u) ||
        !std::isfinite(f(gain_target_zero)) ||
        !std::isfinite(f(gain_target_inverse_scale)) ||
        !std::isfinite(f(gain_target_nearest)) ||
        !std::isfinite(f(gain_display_limit)) ||
        !std::isfinite(f(gain_seed_mean_nearest)) ||
        !std::isfinite(f(gain_seed_mean_zero)) ||
        f(gain_display_limit) < 0.0f || f(gain_display_limit) > direct_container_limit) {
      return false;
    }
    const bool no_target = f(gain_target_zero) == 0.0f &&
      f(gain_target_inverse_scale) == 0.0f && f(gain_target_nearest) == 0.0f;
    const bool target_valid = f(gain_target_inverse_scale) > 0.0f &&
      f(gain_target_nearest) > 0.0f &&
      std::abs(f(gain_target_inverse_scale) * f(gain_target_nearest) - 1.0f) <= 2.0e-6f;
    if ((!no_target && !target_valid) ||
        (words[gain_clock_armed] != 0u && !target_valid)) {
      return false;
    }
    if (count == 0u) {
      return words[gain_clock_armed] == 0u && first == 0u && seed_last == 0u &&
        f(gain_seed_mean_nearest) == 0.0f && f(gain_seed_mean_zero) == 0.0f;
    }
    return first > 0u && seed_last >= first && last >= seed_last &&
      f(gain_seed_mean_nearest) > 0.0f && f(gain_display_limit) > 0.0f &&
      seed_last == first;
  }

  /** Authenticate a serialized ParallaxState before exposing it to the compact live renderer. */
  inline bool parallax_state_words_are_authenticated(
    const state_words_t &words,
    const float raw_coordinate_scale,
    const std::optional<std::uint32_t> expected_joint_plane_mode = std::nullopt
  ) {
    const auto scalar = [&words](const std::size_t index) {
      return std::bit_cast<float>(words[index]);
    };
    const float center_value = scalar(center);
    const float inverse_scale_value = scalar(inverse_scale);
    const float convergence_value = scalar(convergence_curve);
    const float container_value = scalar(container_scale);
    const float frame_valid_value = scalar(frame_valid);
    const auto revision = words[calibration_revision];
    const auto mode = words[joint_plane_mode_bits];
    const bool frame_is_valid = frame_valid_value == 1.0f;
    if (!std::isfinite(raw_coordinate_scale) || raw_coordinate_scale <= 0.0f ||
        words[contract_tag_bits] != contract_tag ||
        !joint_plane_mode_word_is_valid(mode) ||
        (expected_joint_plane_mode && *expected_joint_plane_mode != mode) ||
        words[mapping_state_reserved_2] != 0u ||
        !std::isfinite(center_value) || !std::isfinite(inverse_scale_value) ||
        !std::isfinite(convergence_value) || !std::isfinite(container_value) ||
        (frame_valid_value != 0.0f && frame_valid_value != 1.0f) ||
        !convergence_curve_is_valid(convergence_value) || container_value != 1.0f ||
        words[renderer_authorization_bits] !=
          (frame_is_valid ? contract_tag : 0u) ||
        !adaptive_camera_tail_is_valid(words) ||
        words[camera_center_integrity_bits] != camera_center_integrity_for_state_words(words)) {
      return false;
    }

    const bool camera_initialized =
      inverse_scale_value > 0.0f && acquired_calibration_revision_is_valid(revision);
    const bool camera_empty =
      center_value == 0.0f && inverse_scale_value == 0.0f &&
      calibration_revision_word_is_valid(revision);
    if (camera_initialized && words[gain_seed_count] != 1u) {
      return false;
    }
    if (camera_empty && words[gain_seed_count] != 0u) {
      return false;
    }
    if (frame_is_valid && words[gain_clock_armed] != 1u) {
      return false;
    }
    // Seed and smoothed scale can come from a different pad position.
    const float minimum = raw_coordinate_scale * host_floor_min_ratio;
    if ((camera_initialized && inverse_scale_value > 1.0f / minimum + 2.0e-6f) ||
        (scalar(gain_target_nearest) != 0.0f && scalar(gain_target_nearest) < minimum) ||
        (scalar(gain_seed_mean_nearest) != 0.0f && scalar(gain_seed_mean_nearest) < minimum)) {
      return false;
    }
    return frame_is_valid ? camera_initialized : (camera_initialized || camera_empty);
  }

  inline constexpr float parallax_gain = gain_per_pop * reference_pop_strength;

  // V2 has one artistic authority: the configured base pop. Legacy adaptive ceilings and state
  // are intentionally absent from this contract.
  constexpr float requested_pop_strength(const float configured_pop) {
    return configured_pop > 0.0f ? configured_pop : 0.0f;
  }

  constexpr float requested_gain_for_config(const float configured_pop) {
    return gain_per_pop * requested_pop_strength(configured_pop);
  }

  // Use the admitted horizontal pad position, before any video-window boost.
  // Keep the calibrated Volume response at the default and ease in from linear.
  constexpr float volume_weight_for_pop(float strength) noexcept {
    const float t = std::clamp((strength - 1.5f) / 0.5f, 0.0f, 1.0f);
    if (strength <= 2.0f) {
      return t * t * (3.0f - 2.0f * t);
    }
    // Linear segments through 100%, 130%, 165% and 200% at half steps.
    if (strength < 2.5f) {
      return 1.0f + 0.60f * (strength - 2.0f);
    }
    return 1.30f + 0.70f * (std::min(strength, 3.5f) - 2.5f);
  }

  /** The strength a stream's fields are mapped with. The setting may change while the stream
   * runs: the estimator's owner hands the newest value in, and it replaces the active one only
   * when a root is admitted. Even if authenticated raw depth is retained, the field must
   * be mapped again. A completed observation carries the strength it was mapped
   * with. */
  class live_pop_t {
  public:
    explicit live_pop_t(const float configured_pop, const float adjustment = 0.f, int volume_percent = -1) noexcept:
        strength_(requested_pop_strength(configured_pop)),
        next_(strength_), adjustment_(adjustment), next_adjustment_(adjustment), volume_(volume_percent), next_volume_(volume_percent) {}

    /// A value no gain can be made from is ignored.
    void request(const float configured_pop, const float adjustment = 0.f, int volume_percent = -1) noexcept {
      if (volume_percent != -1 && !stereo_volume::valid(volume_percent)) return;
      if (std::isfinite(configured_pop) && configured_pop > 0.0f && adjustment >= -0.2f && adjustment <= 0.8f) {
        next_ = configured_pop;
        next_adjustment_ = adjustment;
        next_volume_ = volume_percent;
      }
    }

    /// At a root's admission. True when the strength changed with it.
    [[nodiscard]] bool admit_root() noexcept {
      if (next_ == strength_ && next_adjustment_ == adjustment_ && next_volume_ == volume_) {
        return false;
      }
      strength_ = next_;
      adjustment_ = next_adjustment_;
      volume_ = next_volume_;
      return true;
    }

    [[nodiscard]] float strength() const noexcept {
      return strength_;
    }

    [[nodiscard]] float adjustment() const noexcept {
      return adjustment_;
    }

    [[nodiscard]] float gain() const noexcept {
      return requested_gain_for_config(strength_);
    }

    [[nodiscard]] int volume_percent() const noexcept { return volume_; }

    [[nodiscard]] float volume_weight() const noexcept {
      if (volume_ < 0) return volume_weight_for_pop(strength_);
      return volume_ == 0 ? 0.f : 2.f;
    }

    [[nodiscard]] std::uint32_t volume_weight_bits(bool enabled) const noexcept {
      return enabled ? std::bit_cast<std::uint32_t>(volume_weight()) : 0u;
    }

    [[nodiscard]] std::uint32_t volume_control(bool enabled) const noexcept {
      return enabled ? static_cast<std::uint32_t>(volume_ + 1) : 0u;
    }

  private:
    float strength_;
    float next_;
    float adjustment_;
    float next_adjustment_;
    int volume_, next_volume_;
  };

  constexpr float display_budget() {
    return direct_container_limit;
  }

  /** Validate the runtime constants carried beside an authenticated producer result.
   *
   * Configuration-range admission is deliberately separate: replay accepts an untrusted
   * manifest and applies the configured range in addition to this shared live/dump relation.
   */
  inline bool parallax_runtime_constants_are_valid(
    const float raw_coordinate_scale,
    const float requested_pop_strength_value,
    const float requested_gain
  ) {
    return std::isfinite(raw_coordinate_scale) && raw_coordinate_scale > 0.0f &&
           std::isfinite(requested_pop_strength_value) &&
           requested_pop_strength_value > 0.0f &&
           std::isfinite(requested_gain) && requested_gain > 0.0f &&
           std::abs(
             requested_gain - requested_gain_for_config(requested_pop_strength_value)
           ) <= requested_gain_authentication_tolerance;
  }



  template<class CalibrationRange>
  constexpr const model_calibration_t *find_model_calibration_in(
    const CalibrationRange &calibrations,
    const std::string_view depth_model,
    const std::string_view depth_model_url,
    const std::string_view onnx_sha256
  ) {
    const model_calibration_t *match = nullptr;
    for (const auto &calibration : calibrations) {
      if (calibration.depth_model == depth_model &&
          calibration.depth_model_url == depth_model_url &&
          calibration.onnx_sha256 == onnx_sha256) {
        if (match) {
          return nullptr;
        }
        match = &calibration;
      }
    }
    return match;
  }

  constexpr const model_calibration_t *find_model_calibration(
    const std::string_view depth_model,
    const std::string_view depth_model_url,
    const std::string_view onnx_sha256
  ) {
    return find_model_calibration_in(
      model_calibrations,
      depth_model,
      depth_model_url,
      onnx_sha256
    );
  }

  constexpr const model_calibration_t *find_capture_calibration(
    const std::string_view depth_model,
    const std::string_view depth_model_url,
    const std::string_view onnx_sha256,
    const std::string_view preprocess_profile,
    const std::string_view preprocess_source_closure_sha256,
    const std::uint32_t width,
    const std::uint32_t height
  ) {
    const auto *calibration = find_model_calibration(
      depth_model,
      depth_model_url,
      onnx_sha256
    );
    return calibration && calibration->preprocess.profile == preprocess_profile &&
             calibration->preprocess.source_closure_sha256 ==
               preprocess_source_closure_sha256 &&
             model_calibration_supports_shape(*calibration, width, height) ?
             calibration :
             nullptr;
  }

  constexpr bool capture_identity_is_calibrated(
    const std::string_view depth_model,
    const std::string_view depth_model_url,
    const std::string_view onnx_sha256,
    const std::string_view preprocess_profile,
    const std::string_view preprocess_source_closure_sha256,
    const std::uint32_t width,
    const std::uint32_t height
  ) {
    return find_capture_calibration(
             depth_model,
             depth_model_url,
             onnx_sha256,
             preprocess_profile,
             preprocess_source_closure_sha256,
             width,
             height
           ) != nullptr;
  }
}  // namespace models::depth_coordinate_v2
