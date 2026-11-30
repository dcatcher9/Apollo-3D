/**
 * @file src/platform/windows/sbs_debug_dump_validate.h
 * @brief Dump 3D record validators: pure checks of captured bytes, without D3D work or file I/O.
 */
#pragma once

// platform includes
#include <dxgiformat.h>

// standard includes
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// local includes
#include "src/host_sbs_resolution.h"

namespace models {
  struct parallax_v2_shader_provenance_t;
  struct host_sbs_gpu_trace_provenance_t;
}  // namespace models

namespace platf::sbs_debug {

  struct frame;

  namespace detail {
    /** Word `index` of a captured little-endian record. */
    std::uint32_t subtitle_word(
      const std::vector<std::uint8_t> &bytes,
      std::size_t index
    );

    /** The two words from `low_index` of a captured little-endian record, low word first. */
    std::uint64_t subtitle_u64(
      const std::vector<std::uint8_t> &bytes,
      std::size_t low_index
    );

    /**
     * True when the captured text-plane state is canonical and is the state of `completed`'s own
     * frame: same frame, analysis generation, source time, source and field extents, band rows
     * and content rectangle.
     */
    bool subtitle_plane_state_matches_frame(
      const std::vector<std::uint8_t> &plane,
      const frame &completed
    );

    /**
     * Accept the plane state of the completed frame, or a held one: the state of an earlier
     * observation that a device-decided depth reuse kept, as the GPU trace proves.
     */
    bool subtitle_plane_state_matches_completion(
      const std::vector<std::uint8_t> &plane,
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    );

    /** True when the six condition words the draw reads agree with the captured plane state. */
    bool subtitle_condition_matches_plane_state(
      const std::vector<std::uint8_t> &condition,
      const std::vector<std::uint8_t> &plane
    );

    /** Validate one optional diagnostic completion ring and require the dump's matched root. */
    bool gpu_trace_ring_is_canonical(
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    );

    /** Authenticate the state/statistics pair before serializing V2 diagnostic documents. */
    bool parallax_v2_state_matches_frame(
      const std::vector<float> &state,
      const std::vector<float> &frame_stats,
      const frame &completed
    ) noexcept;

    /** Bind a high-grid dump to the exact schema-2 fused composite runtime identity. */
    bool composite_runtime_provenance_is_authenticated(const frame &completed) noexcept;

    /**
     * The layout of the captured band texture: display colour as RGBA16F, the analysed picture's
     * width by its band height, or one pixel when the picture is too large to have a band.
     */
    bool subtitle_band_layout_is_authenticated(
      DXGI_FORMAT format,
      std::uint32_t width,
      std::uint32_t height,
      std::size_t row_bytes,
      std::size_t byte_count,
      const frame &completed
    ) noexcept;

    /**
     * True when the 32 identity words name the observation the plane state is of (the completed
     * frame, or the held earlier one) with the completion's analysis generation, source, band,
     * field, content and source time, and their mask word agrees with the plane state and the
     * scene's state.
     */
    bool text_identity_matches_completion(
      const std::vector<std::uint8_t> &identity,
      const std::vector<std::uint8_t> &plane,
      const std::vector<float> &state,
      const frame &completed
    ) noexcept;

    /**
     * The text protection's resources arrive together. Without the plane state and identity
     * there is no subtitle evidence; with them the scene's field, the condition and the band
     * must be there too, on a field size the mask network is calibrated for.
     */
    bool subtitle_capture_resources_are_authenticated(const frame &completed) noexcept;

    /** Bind the producer shader identity to the current Depth Coordinate contract. */
    bool parallax_v2_shader_identity_matches_contract(
      const std::shared_ptr<const models::parallax_v2_shader_provenance_t> &identity
    );

    /** Bind the optional GPU-trace shader identity to its pinned source closure. */
    bool gpu_trace_shader_identity_matches_contract(
      const std::shared_ptr<const models::host_sbs_gpu_trace_provenance_t> &identity
    );

    struct normalization_state {
      float lower = 0.0f;
      float upper = 0.0f;
      float initialized = 0.0f;
      float frame_state = 0.0f;
    };

    enum class depth_dumpability {
      valid,
      invalid,
      unreadable,
    };

    /** Decode the captured comparison-only depth normalization state. */
    depth_dumpability decode_normalization_state(
      const std::vector<std::uint8_t> &bytes,
      normalization_state &state
    );

    /** True when the captured ParallaxState is a valid, authenticated camera state. */
    bool shadow_state_is_dumpable(
      const std::vector<float> &state,
      float raw_coordinate_scale
    );

    /** The DAV2 grid whose exact convex-2x realization is the completed capture grid. */
    std::optional<models::depth_tensor_shape_t> calibrated_dav2_shape_for_dump(
      const frame &completed
    ) noexcept;

    /** Empty when the full-source/ROI analysis domain is authenticated, else the reason. */
    std::string depth_input_region_error(const frame &completed);
  }  // namespace detail
}  // namespace platf::sbs_debug
