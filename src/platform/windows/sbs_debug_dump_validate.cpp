/**
 * @file src/platform/windows/sbs_debug_dump_validate.cpp
 * @brief Dump 3D record validators: pure checks of captured bytes, without D3D work or file I/O.
 */
#include "sbs_debug_dump_validate.h"

// standard includes
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// local includes
#include "src/depth_coordinate_v2.h"
#include "src/host_sbs_gpu_trace.h"
#include "src/host_sbs_resolution.h"
#include "src/host_sbs_shader_cache.h"
#include "src/model_manager.h"
#include "src/prod_zipdepth_convex2x.h"
#include "sbs_debug_dump.h"

namespace platf::sbs_debug {

  namespace {

    using namespace models::depth_coordinate_v2;
    using detail::subtitle_u64;
    using detail::subtitle_word;


  }  // namespace

  namespace detail {

    std::uint32_t subtitle_word(
      const std::vector<std::uint8_t> &bytes,
      const std::size_t index
    ) {
      std::uint32_t value = 0u;
      std::memcpy(&value, bytes.data() + index * sizeof(value), sizeof(value));
      return value;
    }

    std::uint64_t subtitle_u64(
      const std::vector<std::uint8_t> &bytes,
      const std::size_t low_index
    ) {
      return static_cast<std::uint64_t>(subtitle_word(bytes, low_index)) |
             (static_cast<std::uint64_t>(subtitle_word(bytes, low_index + 1u)) << 32u);
    }

    bool gpu_trace_ring_is_canonical(
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    ) {
      using namespace models::host_sbs_gpu_trace;
      if (ring.size() != ring_byte_count || completed.matched_frame_id == 0u ||
          completed.model_width <= 0 || completed.model_height <= 0 ||
          completed.field_width <= 0 || completed.field_height <= 0 ||
          completed.depth_input_region.width() == 0u ||
          completed.depth_input_region.height() == 0u) {
        return false;
      }
      const auto word = [&ring](const std::size_t index) {
        std::uint32_t value = 0u;
        std::memcpy(
          &value,
          ring.data() + index * sizeof(std::uint32_t),
          sizeof(value)
        );
        return value;
      };
      if (word(word_index(header_word_e::schema)) != ring_schema ||
          word(word_index(header_word_e::tag)) != ring_tag ||
          word(word_index(header_word_e::capacity)) != capacity ||
          word(word_index(header_word_e::record_words)) != record_word_count) {
        return false;
      }
      const auto next_sequence = join_u64(
        word(word_index(header_word_e::next_sequence_low)),
        word(word_index(header_word_e::next_sequence_high))
      );
      const auto next_slot = word(word_index(header_word_e::next_slot));
      const auto count = word(word_index(header_word_e::committed_count));
      if (next_sequence == 0u || next_slot >= capacity || count == 0u ||
          count > capacity || next_sequence <= count) {
        return false;
      }
      for (std::size_t index = word_index(header_word_e::reserved_begin);
           index < header_word_count; ++index) {
        if (word(index) != 0u) {
          return false;
        }
      }

      const auto oldest_sequence = next_sequence - count;
      const auto oldest_slot = (next_slot + capacity - count) % capacity;
      bool matched_frame_present = false;
      std::uint64_t previous_observation_timestamp_us = 0u;
      for (std::uint32_t ordinal = 0u; ordinal < count; ++ordinal) {
        const auto slot = (oldest_slot + ordinal) % capacity;
        const auto base = record_base(slot);
        const auto record = [base, &word](const record_word_e field) {
          return word(base + word_index(field));
        };
        if (record(record_word_e::schema) != ring_schema ||
            record(record_word_e::commit_tag) != record_tag ||
            join_u64(
              record(record_word_e::sequence_low),
              record(record_word_e::sequence_high)
            ) != oldest_sequence + ordinal ||
            record(record_word_e::transaction_words) != transaction_word_count ||
            record(record_word_e::reserved0) != 0u ||
            record(record_word_e::source_width) == 0u ||
            record(record_word_e::source_height) == 0u ||
            record(record_word_e::field_width) == 0u ||
            record(record_word_e::field_height) == 0u) {
          return false;
        }
        const auto observation_timestamp_us = join_u64(
          record(record_word_e::observation_timestamp_low),
          record(record_word_e::observation_timestamp_high)
        );
        if (observation_timestamp_us == 0u ||
            (previous_observation_timestamp_us != 0u &&
             observation_timestamp_us < previous_observation_timestamp_us)) {
          return false;
        }
        previous_observation_timestamp_us = observation_timestamp_us;
        for (std::size_t index = word_index(record_word_e::reserved_begin);
             index < record_word_count; ++index) {
          if (word(base + index) != 0u) {
            return false;
          }
        }
        const auto frame_id = join_u64(
          record(record_word_e::frame_low),
          record(record_word_e::frame_high)
        );
        const auto analysis_generation = join_u64(
          record(record_word_e::analysis_generation_low),
          record(record_word_e::analysis_generation_high)
        );
        const auto domain_tag = join_u64(
          record(record_word_e::domain_tag_low),
          record(record_word_e::domain_tag_high)
        );
        const auto transaction_token = join_u64(
          record(record_word_e::transaction_token_low),
          record(record_word_e::transaction_token_high)
        );
        if (frame_id == 0u || domain_tag == 0u || transaction_token == 0u) {
          return false;
        }
        const bool matched_frame = frame_id == completed.matched_frame_id;

        const auto submission_class = static_cast<submission_class_e>(
          record(record_word_e::submission_class)
        );
        std::array<std::uint32_t, transaction_word_count> transaction {};
        for (std::size_t index = 0u; index < transaction.size(); ++index) {
          transaction[index] = word(
            base + word_index(record_word_e::transaction_begin) + index
          );
        }
        const auto receipt = authenticate_receipt(
          transaction,
          transaction_token,
          record(record_word_e::expected_work),
          submission_class
        );
        if (record(record_word_e::depth_disposition) !=
            static_cast<std::uint32_t>(receipt.depth)) {
          return false;
        }
        const auto flags = record(record_word_e::flags);
        const auto host_outcome = static_cast<host_subtitle_outcome_e>(
          record(record_word_e::host_subtitle_outcome)
        );
        const auto subtitle_disposition = classify_subtitle_disposition(
          record(record_word_e::expected_work),
          host_outcome,
          receipt,
          flags
        );
        if (record(record_word_e::subtitle_disposition) !=
            static_cast<std::uint32_t>(subtitle_disposition)) {
          return false;
        }
        // The mask network's abstention holds no text and is not usable. A root that asked for
        // an observation without the network may have been given its mask (a text game's own
        // text), and such an observation can hold text. The ring does not record that a mask
        // was given: the dump's own root is held to the package's given rows, an earlier root
        // only to the work it asked for.
        const bool observation_without_network = record(record_word_e::expected_work) ==
          cuda_conditional_graph::work_flags_value(cuda_conditional_graph::work_flag_e::subtitle_observation);
        const bool text_may_be_given = observation_without_network &&
          (!matched_frame || completed.text_rows_given != 0u);

        const bool suppressed = (flags & subtitle_suppressed) != 0u;
        if (!suppressed) {
          const auto id = [&](unsigned i) { return word(base + word_index(record_word_e::identity_begin) + i); };
          const auto pair = [&](unsigned i) { return join_u64(id(i), id(i + 1)); };
          if (id(0) != text_identity_schema || id(1) != text_identity_tag || id(2) > 1u || id(3) ||
              pair(4) != frame_id || pair(6) != analysis_generation || pair(24) != observation_timestamp_us ||
              id(8) != record(record_word_e::source_width) || id(9) != record(record_word_e::source_height) ||
              id(12) != record(record_word_e::field_width) || id(13) != record(record_word_e::field_height) ||
              id(14) || id(15) || id(22) != text_identity_recipe || id(23) != id(2) ||
              id(26) > 1u || id(27) > 1u || (id(27) && (!id(2) || !text_may_be_given)) ||
              id(10) > id(9) || id(11) > id(9) - id(10) || (id(2) && !id(11)) ||
              (subtitle_disposition == subtitle_disposition_e::abstention && !text_may_be_given && id(2)) ||
              !models::subtitle_analysis_field_valid(id(8), id(9), {int(id(12)), int(id(13))},
                                                    {id(16), id(17), id(18), id(19)})) return false;
          for (unsigned i = text_identity_reserved_offset; i < text_identity_word_count; ++i)
            if (id(i)) return false;
        }
        if (matched_frame) {
          const auto expected_domain_tag = models::near_identical_input_domain_tag(
            completed.depth_input_region,
            completed.color_space,
            static_cast<std::uint32_t>(completed.model_width),
            static_cast<std::uint32_t>(completed.model_height)
          );
          if (domain_tag != expected_domain_tag || analysis_generation !=
                completed.depth_input_region.analysis_generation ||
              record(record_word_e::source_width) !=
                completed.depth_input_region.width() ||
              record(record_word_e::source_height) !=
                completed.depth_input_region.height() ||
              record(record_word_e::field_width) !=
                static_cast<std::uint32_t>(completed.field_width) ||
              record(record_word_e::field_height) !=
                static_cast<std::uint32_t>(completed.field_height) ||
              (completed.matched_observation_timestamp_us != 0u &&
               observation_timestamp_us != completed.matched_observation_timestamp_us) ||
              // A given mask takes the mask network's place: its root asks for an observation
              // without the network.
              (completed.text_rows_given != 0u && !observation_without_network) ||
              ((flags & input_domain_reset) != 0u) != completed.input_domain_reset) {
            return false;
          }
          matched_frame_present = true;
        }
      }
      return matched_frame_present;
    }

    bool parallax_v2_state_matches_frame(
      const std::vector<float> &state,
      const std::vector<float> &frame_stats,
      const frame &completed
    ) noexcept {
      using namespace models::depth_coordinate_v2;
      if (state.size() != state_float_count || frame_stats.size() != frame_stats_float_count) {
        return false;
      }
      for (std::size_t index = 0; index < state.size(); ++index) {
        if (state_fields[index].gpu_encoding == state_gpu_encoding_e::float_value &&
            !std::isfinite(state[index])) return false;
      }
      if (!std::all_of(frame_stats.begin(), frame_stats.end(), [](float value) {
            return std::isfinite(value);
          })) return false;
      state_words_t words {};
      std::memcpy(words.data(), state.data(), sizeof(words));
      if (!(completed.parallax_v2_zero_adjustment >= -0.2f && completed.parallax_v2_zero_adjustment <= 0.8f) ||
          !parallax_runtime_constants_are_valid(
            completed.parallax_v2_raw_coordinate_scale,
            completed.parallax_v2_requested_pop_strength,
            completed.parallax_v2_requested_gain) ||
          !parallax_state_words_are_authenticated(
            words, completed.parallax_v2_raw_coordinate_scale,
            completed.parallax_v2_joint_plane_mode)) return false;
      const bool state_valid = state[frame_valid] == 1.0f;
      const bool statistics_valid = frame_stats[frame_stat_valid] == 1.0f;
      const float valid_count = frame_stats[frame_stat_valid_count];
      const float texel_count = frame_stats[frame_stat_texel_count];
      const bool counts_valid = valid_count >= 0.0f && texel_count > 0.0f &&
        valid_count <= texel_count && valid_count == std::floor(valid_count) &&
        texel_count == std::floor(texel_count) &&
        texel_count <= static_cast<float>(std::numeric_limits<std::uint32_t>::max());
      const bool statistics_canonical =
        (frame_stats[frame_stat_valid] == 0.0f || frame_stats[frame_stat_valid] == 1.0f) &&
        counts_valid && frame_stats[frame_stat_population_std] >= 0.0f &&
        (statistics_valid ?
          (valid_count == texel_count && frame_stats[frame_stat_maximum] >= frame_stats[frame_stat_minimum]) :
          (frame_stats[frame_stat_mean] == 0.0f && frame_stats[frame_stat_population_std] == 0.0f &&
           frame_stats[frame_stat_minimum] == 0.0f && frame_stats[frame_stat_maximum] == 0.0f));
      if (!statistics_canonical) return false;
      const float percentile_valid = frame_stats[frame_stat_percentile_valid];
      const float percentile_low = frame_stats[frame_stat_percentile_low];
      const float percentile_high = frame_stats[frame_stat_percentile_high];
      const float percentile_bin_width = frame_stats[frame_stat_percentile_bin_width];
      if ((percentile_valid != 0.0f && percentile_valid != 1.0f) ||
          (percentile_valid == 1.0f ?
            (!statistics_valid || percentile_bin_width < 0.0f ||
             percentile_low < frame_stats[frame_stat_minimum] ||
             percentile_high > frame_stats[frame_stat_maximum] || percentile_low > percentile_high) :
            (percentile_low != 0.0f || percentile_high != 0.0f || percentile_bin_width != 0.0f))) {
        return false;
      }
      const bool usable = statistics_valid && frame_stats[frame_stat_population_std] > collapse_abs_epsilon;
      const float budget = display_budget();
      if ((state[gain_display_limit] != 0.0f || state_valid) && state[gain_display_limit] != budget) {
        return false;
      }
      // Missing or regressed source time can disarm an established camera despite usable
      // current statistics. The sealed state admission still forbids false valid output.
      const bool quantiles_valid = percentile_valid == 1.0f;
      return !state_valid || (usable && quantiles_valid);
    }

    bool composite_runtime_provenance_is_authenticated(const frame &completed) noexcept {
      try {
        if (!completed.raw_model_provenance ||
            !completed.composite_depth_runtime_provenance) {
          return false;
        }
        const auto &raw = *completed.raw_model_provenance;
        const auto &composite = *completed.composite_depth_runtime_provenance;
        const std::string active_manifest =
          std::string {models::prod_zipdepth_convex2x::logical_model} +
          ".active-engine.json";
        return composite.model == models::prod_zipdepth_convex2x::logical_model &&
               composite.onnx_sha256 ==
                 models::prod_zipdepth_convex2x::fused_onnx_sha256 &&
               composite.embedded_dav2_onnx_sha256 ==
                 models::prod_zipdepth_convex2x::dav2_onnx_sha256 &&
               composite.embedded_dav2_onnx_sha256 == raw.onnx_sha256 &&
               composite.zipdepth_checkpoint_sha256 ==
                 models::prod_zipdepth_convex2x::zipdepth_checkpoint_sha256 &&
               composite.guidance_preprocess_source_closure_sha256 ==
                 raw.preprocess_source_closure_sha256 &&
               composite.engine_recipe ==
                 models::prod_zipdepth_convex2x::engine_recipe &&
               models::is_current_depth_engine_filename(composite.engine_artifact) &&
               composite.active_engine_manifest == active_manifest;
      } catch (...) {
        return false;
      }
    }

    std::optional<text_mask_rows_t> text_mask_rows(const frame &completed) noexcept {
      const auto source_width = completed.depth_input_region.width();
      const auto source_height = completed.depth_input_region.height();
      const bool given = completed.text_rows_given != 0u;
      const auto count = given ? completed.text_rows_given :
                                 models::text_mask_source_crop_height(source_width, source_height);
      const auto top = given ? completed.text_rows_top : source_height - std::min(count, source_height);
      if (count == 0u || top > source_height || count > source_height - top) return std::nullopt;
      return text_mask_rows_t {top, count, given};
    }

    bool subtitle_band_layout_is_authenticated(
      const DXGI_FORMAT format,
      const std::uint32_t width,
      const std::uint32_t height,
      const std::size_t row_bytes,
      const std::size_t byte_count,
      const frame &completed
    ) noexcept {
      using namespace models::depth_coordinate_v2;
      const auto source_width = completed.depth_input_region.width();
      const auto source_height = completed.depth_input_region.height();
      if (source_width == 0u || source_height == 0u || completed.field_width <= 0 ||
          completed.field_height <= 0) return false;
      // A picture too large for the mask has a one-pixel band.
      const bool has_band = source_width <= text_band_max_extent &&
                            source_height <= text_band_max_extent;
      const auto rows = text_mask_rows(completed);
      if (!rows) return false;
      const auto expected_width = has_band ? source_width : 1u;
      const auto expected_height = has_band ? rows->count : 1u;
      constexpr std::size_t pixel_bytes = 4u * sizeof(std::uint16_t);
      return format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
             width == expected_width && height == expected_height &&
             row_bytes == static_cast<std::size_t>(expected_width) * pixel_bytes &&
             byte_count == row_bytes * expected_height;
    }

    bool text_identity_matches_completion(
      const std::vector<std::uint8_t> &identity,
      const std::vector<float> &state,
      const frame &completed
    ) noexcept {
      using namespace models::depth_coordinate_v2;
      if (identity.size() != text_identity_word_count * sizeof(std::uint32_t) ||
          state.size() != state_float_count) return false;
      const auto word = [&identity](std::size_t index) { return subtitle_word(identity, index); };
      state_words_t scene {};
      std::memcpy(scene.data(), state.data(), sizeof(scene));
      // Text belongs to this completion, including on depth reuse.
      const auto owner_frame = completed.matched_frame_id;
      const auto scene_clock = static_cast<std::uint64_t>(scene[gain_last_observation_low]) |
        (static_cast<std::uint64_t>(scene[gain_last_observation_high]) << 32u);
      const auto source_width = completed.depth_input_region.width();
      const auto source_height = completed.depth_input_region.height();
      // The rows the mask covers: the mask network's whole picture, or a given mask's own rows.
      const auto rows = text_mask_rows(completed);
      if (!rows) return false;
      const bool field_valid = models::subtitle_analysis_field_valid(
        source_width, source_height, {completed.field_width, completed.field_height}, completed.field_content);
      // Word 2 says the mask network ran for the observation and its mask is current; it can be
      // one while no pixel is protected. Word 23 repeats it. Words 14 and 15 are reserved.
      const auto mask_current = word(2u);
      if (!field_valid ||
          word(0u) != text_identity_schema || word(1u) != text_identity_tag ||
          mask_current > 1u || word(3u) != 0u ||
          word(text_identity_matte_valid_word) != mask_current ||
          word(22u) != text_identity_recipe ||
          subtitle_u64(identity, 4u) != owner_frame ||
          subtitle_u64(identity, 6u) != completed.depth_input_region.analysis_generation ||
          word(8u) != source_width || word(9u) != source_height ||
          word(10u) != rows->top || word(11u) != rows->count ||
          word(12u) != static_cast<std::uint32_t>(completed.field_width) ||
          word(13u) != static_cast<std::uint32_t>(completed.field_height) ||
          word(14u) != 0u || word(15u) != 0u ||
          word(16u) != completed.field_content.left || word(17u) != completed.field_content.top ||
          word(18u) != completed.field_content.right || word(19u) != completed.field_content.bottom) return false;
      for (std::size_t index = text_identity_reserved_offset; index < text_identity_word_count; ++index) {
        if (word(index) != 0u) return false;
      }
      if (mask_current == 1u && (source_width > text_band_max_extent ||
                                 source_height > text_band_max_extent)) return false;
      // The text is the completed frame's. The identity's clock is the one of the depth the
      // mask was observed against: the frame's own, or with a kept depth the earlier one the
      // scene state still carries, which only a root the GPU decided can have.
      const auto clock = subtitle_u64(identity, 20u);
      const auto observation = subtitle_u64(identity, 24u);
      if (owner_frame == 0u || owner_frame != completed.matched_frame_id || clock == 0u ||
          observation != completed.matched_observation_timestamp_us ||
          (clock != observation &&
           (!completed.gpu_undecided_completion || clock > observation || clock != scene_clock))) return false;
      if (scene[control_reserved_0] != 0u) return false;
      const bool scene_ready = state[frame_valid] == 1.0f &&
        scene[renderer_authorization_bits] == contract_tag &&
        scene[joint_plane_mode_bits] == adaptive_policy_id && clock == scene_clock;
      return word(26u) == unsigned(scene_ready) && word(27u) <= 1u &&
             (!word(27u) || (mask_current && completed.text_rows_given));
    }

    bool subtitle_capture_resources_are_authenticated(const frame &completed) noexcept {
      const bool active = !completed.subtitle_work_suppressed && completed.text_identity;
      if (!active) {
        return true;
      }
      if (!completed.shadow_final_parallax ||
          !completed.text_band || completed.model_width <= 0 || completed.model_height <= 0 ||
          !models::depth_coordinate_v2::text_mask_field_is_calibrated(
            static_cast<std::uint32_t>(completed.model_width),
            static_cast<std::uint32_t>(completed.model_height)
          )) {
        return false;
      }
      if (completed.text_rows_given != 0u) {
        return completed.text_mask_width == 0u && completed.text_mask_height == 0u;
      }
      // A single dump has no prior frame. Accept the claimed network profile only if
      // this picture could select it or retain it across a small change of aspect.
      const auto &region = completed.depth_input_region;
      const models::text_mask_shape_t claimed {
        static_cast<int>(completed.text_mask_width), static_cast<int>(completed.text_mask_height)
      };
      return region.width() && region.height() &&
             models::text_mask_shape_for(region.width(), region.height(), claimed) == claimed;
    }

    bool parallax_v2_shader_identity_matches_contract(
      const std::shared_ptr<const models::parallax_v2_shader_provenance_t> &identity
    ) {
      return identity &&
             models::parallax_v2_shader_provenance_matches_current_contract(*identity);
    }

    bool gpu_trace_shader_identity_matches_contract(
      const std::shared_ptr<const models::host_sbs_gpu_trace_provenance_t> &identity
    ) {
      return identity &&
             identity->source_closure_schema ==
               models::host_sbs_shader_cache::source_closure_schema &&
             identity->source_compile_flags ==
               models::host_sbs_shader_cache::shader_compile_flags &&
             identity->source_macro_count == 0u &&
             identity->source_closure_sha256 ==
               models::host_sbs_shader_cache::gpu_trace_source_closure_sha256;
    }

    depth_dumpability decode_normalization_state(
      const std::vector<std::uint8_t> &bytes,
      normalization_state &state
    ) {
      if (bytes.size() != 4u * sizeof(float)) {
        return depth_dumpability::unreadable;
      }
      std::array<float, 4> values {};
      std::memcpy(values.data(), bytes.data(), bytes.size());
      for (const float value : values) {
        if (!std::isfinite(value)) {
          return depth_dumpability::unreadable;
        }
      }
      state = {values[0], values[1], values[2], values[3]};
      return state.frame_state >= 0.5f ?
               depth_dumpability::valid :
               depth_dumpability::invalid;
    }

    bool shadow_state_is_dumpable(
      const std::vector<float> &state,
      const float raw_coordinate_scale
    ) {
      using namespace models::depth_coordinate_v2;
      if (state.size() != state_float_count) {
        return false;
      }
      state_words_t words {};
      std::memcpy(words.data(), state.data(), sizeof(words));
      return words[frame_valid] == std::bit_cast<std::uint32_t>(1.0f) &&
             parallax_state_words_are_authenticated(words, raw_coordinate_scale);
    }

    std::optional<models::depth_tensor_shape_t> calibrated_dav2_shape_for_dump(
      const frame &completed
    ) noexcept {
      const auto &region = completed.depth_input_region;
      if (region.source_width == 0u || region.source_height == 0u ||
          completed.model_width <= 0 || completed.model_height <= 0 ||
          !models::host_sbs_v2_source_resolution_is_supported(
            region.source_width,
            region.source_height
          )) {
        return std::nullopt;
      }

      // Re-select from the actual browser/player crop or full capture. Never infer the
      // profile from the completed model dimensions or a cached plan from an older window.
      const auto dav2_shape = region.calibrated_shape();
      if (!models::host_sbs_v2_depth_shape_is_authenticated(dav2_shape)) {
        return std::nullopt;
      }

      const models::depth_tensor_shape_t capture_shape {
        completed.model_width,
        completed.model_height,
      };
      const auto high_shape = models::host_sbs_convex2x_field_shape(dav2_shape);
      if (!high_shape || capture_shape != *high_shape ||
          !models::prod_zipdepth_convex2x::live_geometry_shape_relation(
            static_cast<std::uint32_t>(dav2_shape.width),
            static_cast<std::uint32_t>(dav2_shape.height),
            static_cast<std::uint32_t>(capture_shape.width),
            static_cast<std::uint32_t>(capture_shape.height)
          )) {
        return std::nullopt;
      }
      return dav2_shape;
    }

    std::string depth_input_region_error(const frame &completed) {
      const auto &region = completed.depth_input_region;
      if (!region.valid()) {
        return "invalid full-source/ROI analysis rectangle";
      }
      if (region.source_width == 0u || region.source_height == 0u ||
          completed.matched_frame_id == 0u) {
        return "missing matched-frame or source identity";
      }
      const auto calibrated_dav2_shape = calibrated_dav2_shape_for_dump(completed);
      if (!calibrated_dav2_shape) {
        return "single-high fused tensor is not the exact authenticated convex-2x realization";
      }
      const models::depth_tensor_shape_t capture_shape {
        completed.model_width,
        completed.model_height,
      };
      if (!region.is_video_region()) {
        if (completed.depth_video_plan) {
          return "full-source completion carries an ROI planner result";
        }
        if (!region.tensor_content.full(capture_shape)) {
          return "full-source tensor content does not cover the authenticated capture grid";
        }
        return {};
      }
      if (!completed.depth_video_plan || !completed.window_region) {
        return "ROI completion is missing its planner result or window-region provenance";
      }
      if (completed.window_region_observer_status != "ok" ||
          completed.window_region_mapping_status != "ok") {
        return "ROI completion is not backed by an accepted observer/mapping state";
      }
      const auto &provenance = *completed.window_region;
      const auto expected_authority =
        provenance.authority_kind == window_region_authority_kind_e::chromium_video ?
          models::depth_analysis_authority_e::chromium_video :
          models::depth_analysis_authority_e::foreground_client;
      if (region.authority != expected_authority) {
        return "ROI estimator authority kind does not match window-region provenance";
      }
      const auto provenance_validation = validate_window_region(
        provenance,
        completed.matched_frame_id,
        region.source_width,
        region.source_height
      );
      if (provenance_validation != window_region_error::none) {
        return std::string {"ROI window-region provenance failed validation: "} +
               window_region_error_name(provenance_validation);
      }

      const models::depth_source_rect_t semantic_rect {
          static_cast<std::uint32_t>(provenance.left),
          static_cast<std::uint32_t>(provenance.top),
          static_cast<std::uint32_t>(provenance.right),
          static_cast<std::uint32_t>(provenance.bottom),
      };
      const auto expected_plan = models::plan_host_sbs_v2_video_region(
        semantic_rect,
        region.source_width,
        region.source_height,
        *calibrated_dav2_shape
      );
      if (!expected_plan || *expected_plan != *completed.depth_video_plan) {
        return "ROI planner result is not the deterministic authenticated integer contain fit";
      }
      const auto &input_rect = completed.depth_video_plan->source_rect;
      if (region.left != input_rect.left || region.top != input_rect.top ||
          region.right != input_rect.right || region.bottom != input_rect.bottom) {
        return "ROI estimator domain does not match its planner input rectangle";
      }
      if (completed.depth_video_plan->tensor_shape != *calibrated_dav2_shape) {
        return "ROI planner tensor does not match the embedded DAV2 calibration grid";
      }
      const auto expected_capture_content = models::host_sbs_convex2x_content_rect(
        completed.depth_video_plan->tensor_content,
        *calibrated_dav2_shape
      );
      if (!expected_capture_content || !region.tensor_content.valid(capture_shape) ||
          region.tensor_content != *expected_capture_content) {
        return "ROI tensor content is not the exact convex-2x realization of its authenticated DAV2 plan";
      }
      return {};
    }

    bool capture_tensor_grid_is_authenticated(const frame &completed) noexcept {
      try {
        return completed.model_width > 0 && completed.model_height > 0 &&
               completed.raw_width == completed.model_width &&
               completed.raw_height == completed.model_height &&
               completed.field_width == completed.raw_width &&
               completed.field_height == completed.raw_height &&
               completed.field_content == completed.depth_input_region.tensor_content &&
               calibrated_dav2_shape_for_dump(completed).has_value() &&
               depth_input_region_error(completed).empty();
      } catch (...) {
        return false;
      }
    }
  }  // namespace detail
}  // namespace platf::sbs_debug
