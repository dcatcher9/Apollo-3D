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
#include "src/depth_coordinate_v2.h"
#include "src/host_sbs/resolution.h"

namespace models {
  struct parallax_v2_shader_provenance_t;
  struct host_sbs_gpu_trace_provenance_t;
}  // namespace models

namespace platf::sbs_debug {

  struct frame;

  namespace detail {
    struct texture_snapshot;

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
     * Validate one optional diagnostic completion ring and require the dump's matched root.
     * Every record carries the text observation of its own frame. The mask network's abstention
     * holds no text; a root that asked for an observation without the network may hold the text
     * of a mask it was given, and the dump's own root only when `completed` has given rows.
     */
    bool gpu_trace_ring_is_canonical(
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    );

    /** The captured record in words. A record of another length reads as zero, which is not valid. */
    models::depth_coordinate_v2::state_words_t captured_state_words(
      const std::vector<std::uint8_t> &bytes
    ) noexcept;

    /**
     * The record the fields were laid out with: a usable depth, made with the setting the
     * publication names. Its time is that of the picture shown or, when the card kept a depth,
     * that of the earlier picture the depth is of. Empty when all of this is so, else the reason.
     */
    std::string depth_state_error(
      const models::depth_coordinate_v2::state_words_t &state,
      const frame &completed
    );

    /**
     * The scene's shift for one eye: one number per cell of the field, none beyond the contract's
     * limit. Empty when this is so, else the reason.
     */
    std::string base_parallax_error(const texture_snapshot &base, const frame &completed);

    /**
     * Both eyes' fields, the left one above the right one. Along a row a shift changes no faster
     * than the lookup allows: where a near thing covers the background at most by the covered
     * slope, where the eye looks behind it at most by the seen slope. So every output place has
     * exactly one origin. Empty when this is so, else the reason.
     */
    std::string eye_shifts_error(const texture_snapshot &eyes, const frame &completed);

    /**
     * The rows shown, on every fourth cell of the analysed picture: every one inside the picture,
     * and none above the one before it. Empty when this is so, else the reason.
     */
    std::string shown_rows_error(const texture_snapshot &rows, const frame &completed);

    /** Bind a high-grid dump to the exact schema-2 fused composite runtime identity. */
    bool composite_runtime_provenance_is_authenticated(const frame &completed) noexcept;

    /** The rows of the analysed picture that a frame's text matte and band cover. */
    struct text_mask_rows_t {
      std::uint32_t top = 0u;  ///< The first row.
      std::uint32_t count = 0u;  ///< How many rows.
      bool given = false;  ///< The rows of a mask the host was given, not the network's.
    };

    /**
     * The mask network's band, every row of the picture, or the rows of a mask the host was given
     * (`frame::text_rows_given` is then not zero). Nothing when the picture is empty or the
     * given rows do not lie inside it.
     */
    std::optional<text_mask_rows_t> text_mask_rows(const frame &completed) noexcept;

    /**
     * The layout of the captured band texture: display colour as RGBA16F, the analysed picture's
     * width by its mask rows, or one pixel when the picture is too large to have a band.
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
     * Check the observed frame, analysis generation, source, mask rows, field and
     * content against SCT6. Its depth clock must match the retained scene owner.
     */
    bool text_identity_matches_completion(
      const std::vector<std::uint8_t> &identity,
      const models::depth_coordinate_v2::state_words_t &state,
      const frame &completed
    ) noexcept;

    /** Text evidence requires the identity, the band and the scene's field. */
    bool subtitle_capture_resources_are_authenticated(const frame &completed) noexcept;

    /** Bind the producer shader identity to the current Depth Coordinate contract. */
    bool parallax_v2_shader_identity_matches_contract(
      const std::shared_ptr<const models::parallax_v2_shader_provenance_t> &identity
    );

    /** Bind the optional GPU-trace shader identity to its pinned source closure. */
    bool gpu_trace_shader_identity_matches_contract(
      const std::shared_ptr<const models::host_sbs_gpu_trace_provenance_t> &identity
    );

    /** The DAV2 grid whose exact convex-2x realization is the completed capture grid. */
    std::optional<models::depth_tensor_shape_t> calibrated_dav2_shape_for_dump(
      const frame &completed
    ) noexcept;

    /** Empty when the full-source/ROI analysis domain is authenticated, else the reason. */
    std::string depth_input_region_error(const frame &completed);
  }  // namespace detail
}  // namespace platf::sbs_debug
