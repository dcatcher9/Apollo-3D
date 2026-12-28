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
#include <optional>
#include <string>
#include <vector>

// local includes
#include "src/depth_coordinate_v2.h"
#include "src/host_sbs/gpu_trace.h"
#include "src/host_sbs/resolution.h"
#include "src/host_sbs/shader_cache.h"
#include "src/model_manager.h"
#include "src/prod_zipdepth_convex2x.h"
#include "sbs_debug_dump.h"
#include "sbs_debug_dump_package.h"

namespace platf::sbs_debug {

  namespace {

    using namespace models::depth_coordinate_v2;
    using detail::subtitle_u64;
    using detail::subtitle_word;
    using detail::texture_snapshot;

    // What rounding on the card may add to a shift, or to a row as a share of the height.
    constexpr float field_tolerance = 2.0e-6f;

    // The numbers of a captured R32_FLOAT texture of exactly this size; empty for any other.
    std::vector<float> field_values(
      const texture_snapshot &snapshot,
      const std::size_t width,
      const std::size_t height
    ) {
      if (snapshot.desc.Format != DXGI_FORMAT_R32_FLOAT ||
          snapshot.desc.Width != width || snapshot.desc.Height != height ||
          snapshot.row_bytes != width * sizeof(float) ||
          snapshot.bytes.size() != snapshot.row_bytes * height) {
        return {};
      }
      std::vector<float> values(width * height);
      std::memcpy(values.data(), snapshot.bytes.data(), snapshot.bytes.size());
      return values;
    }

    // False for a value that is not a number, too.
    bool shift_is_within_limit(const float shift) {
      return std::abs(shift) <= shift_limit + field_tolerance;
    }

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

    state_words_t captured_state_words(const std::vector<std::uint8_t> &bytes) noexcept {
      state_words_t words {};
      if (bytes.size() == sizeof(words)) {
        std::memcpy(words.data(), bytes.data(), sizeof(words));
      }
      return words;
    }

    std::string depth_state_error(const state_words_t &state, const frame &completed) {
      if (!state_words_are_valid(state)) {
        return "the depth state is not a valid record";
      }
      if (!state_is_authorised(state)) {
        return "the depth state has no usable depth";
      }
      const auto number = [&state](const std::size_t index) {
        return std::bit_cast<float>(state[index]);
      };
      if (number(state_in_front) != completed.depth_setting.front ||
          number(state_behind) != completed.depth_setting.behind ||
          number(state_window) != completed.window_multiplier) {
        return "the depth state was made with another setting than the publication's";
      }
      const auto clock = state_clock(state);
      const auto shown = completed.matched_observation_timestamp_us;
      if (clock != shown && (!completed.gpu_undecided_completion || clock > shown)) {
        return "the depth state belongs to another picture";
      }
      return {};
    }

    std::string base_parallax_error(const texture_snapshot &base, const frame &completed) {
      const auto values = field_values(
        base,
        static_cast<std::size_t>(completed.field_width),
        static_cast<std::size_t>(completed.field_height)
      );
      if (values.empty()) {
        return "the scene's field is not one R32_FLOAT number per cell";
      }
      if (!std::all_of(values.begin(), values.end(), shift_is_within_limit)) {
        return "the scene's field has a shift that is not a number or beyond the limit";
      }
      return {};
    }

    std::string eye_shifts_error(const texture_snapshot &eyes, const frame &completed) {
      const auto width = static_cast<std::size_t>(completed.field_width);
      const auto height = static_cast<std::size_t>(completed.field_height);
      const auto values = field_values(eyes, width, 2u * height);
      const auto cells = static_cast<float>(completed.field_content.width());
      if (values.empty() || cells <= 0.0f) {
        return "the eyes' field is not two R32_FLOAT fields, one above the other";
      }
      if (!std::all_of(values.begin(), values.end(), shift_is_within_limit)) {
        return "the eyes' field has a shift that is not a number or beyond the limit";
      }
      for (std::size_t row = 0u; row < 2u * height; ++row) {
        // A near thing covers the background to its right in the left eye, to its left in the right.
        const bool right_eye = row >= height;
        const float falls = (right_eye ? seen_slope : covered_slope) / cells + field_tolerance;
        const float rises = (right_eye ? covered_slope : seen_slope) / cells + field_tolerance;
        const auto *shift = values.data() + row * width;
        for (std::size_t cell = 1u; cell < width; ++cell) {
          const float change = shift[cell] - shift[cell - 1u];
          if (change > rises || -change > falls) {
            return std::string {"the "} + (right_eye ? "right" : "left") +
                   " eye's field is steeper than the lookup allows";
          }
        }
      }
      return {};
    }

    std::string shown_rows_error(const texture_snapshot &rows, const frame &completed) {
      const auto cells = completed.field_content.height();
      const std::size_t width = (completed.field_content.width() + 3u) / 4u;
      const std::size_t height = (cells + 3u) / 4u;
      const auto values = field_values(rows, width, height);
      if (values.empty()) {
        return "the rows shown are not one R32_FLOAT number per 4 x 4 cells of the picture";
      }
      // All of it in shares of the height: a point stands for one output row and names the row of
      // the picture shown there by its distance.
      const float last = static_cast<float>(cells - 1u) / static_cast<float>(cells);
      for (std::size_t point = 0u; point < values.size(); ++point) {
        const auto row = static_cast<float>(point / width);
        const float place = std::min((4.0f * row + 1.5f) / static_cast<float>(cells), last);
        const float shown = place + values[point];
        if (!(shown >= -field_tolerance && shown <= last + field_tolerance)) {
          return "a row shown lies outside the picture";
        }
        if (point >= width) {
          const float place_above = (4.0f * (row - 1.0f) + 1.5f) / static_cast<float>(cells);
          if (shown < place_above + values[point - width] - field_tolerance) {
            return "the rows shown run backwards";
          }
        }
      }
      return {};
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
      const state_words_t &state,
      const frame &completed
    ) noexcept {
      if (identity.size() != text_identity_word_count * sizeof(std::uint32_t)) return false;
      const auto word = [&identity](std::size_t index) { return subtitle_word(identity, index); };
      // Text belongs to this completion, including on depth reuse.
      const auto owner_frame = completed.matched_frame_id;
      const auto scene_clock = state_clock(state);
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
      const bool scene_ready = state_words_are_valid(state) && state_is_authorised(state) &&
        clock == scene_clock;
      return word(26u) == unsigned(scene_ready) && word(27u) <= 1u &&
             (!word(27u) || (mask_current && completed.text_rows_given));
    }

    bool subtitle_capture_resources_are_authenticated(const frame &completed) noexcept {
      const bool active = !completed.subtitle_work_suppressed && completed.text_identity;
      if (!active) {
        return true;
      }
      if (!completed.base_parallax ||
          !completed.text_band || completed.model_width <= 0 || completed.model_height <= 0 ||
          !text_mask_field_is_calibrated(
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
