/**
 * @file src/depth_coordinate_v2.h
 * @brief CPU-side contract of the Host SBS depth field: its state record and the calibrated models.
 */
#pragma once

#include "generated/depth_coordinate_v2_contract.h"
#include "stereo_depth.h"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace models::depth_coordinate_v2 {

  // File schemas are intentionally independent of the GPU contract schema. A JSON layout change
  // must bump the value without pretending the depth field itself changed.
  inline constexpr std::uint32_t v2_state_dump_schema = 22u;

  /** The solver runs on the active picture, while its output covers the whole field.
   * Both sizes are in fused cells, after the integer fit and exact 2x expansion. */
  constexpr bool field_extents_supported(
    std::uint32_t field_width, std::uint32_t field_height,
    std::uint32_t picture_width, std::uint32_t picture_height
  ) noexcept {
    return picture_width >= 32u && picture_height >= 32u &&
           picture_width <= field_width && picture_height <= field_height &&
           field_width <= 2080u && field_height <= 2080u;
  }

  /** The clock of the picture whose depth the record describes, in microseconds. */
  constexpr std::uint64_t state_clock(const state_words_t &words) {
    return std::uint64_t {words[state_clock_low]} | (std::uint64_t {words[state_clock_high]} << 32u);
  }

  constexpr bool state_is_authorised(const state_words_t &words) {
    return words[state_authorised] == contract_tag;
  }

  /** Check a state record read back from the GPU. A record without a valid depth is well formed
   * too: it is not authorised and the renderer shows the picture flat. */
  inline bool state_words_are_valid(const state_words_t &words) {
    if (words[state_tag] != contract_tag ||
        (words[state_authorised] != 0u && words[state_authorised] != contract_tag)) {
      return false;
    }
    const auto number = [&words](const std::size_t index) {
      return std::bit_cast<float>(words[index]);
    };
    for (std::size_t index = state_far_end; index < state_word_count; ++index) {
      if (!std::isfinite(number(index))) {
        return false;
      }
    }
    if (!state_is_authorised(words)) {
      return true;
    }
    return state_clock(words) != 0u && number(state_scale) > 0.0f &&
           stereo_depth::valid(number(state_in_front), number(state_behind));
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
