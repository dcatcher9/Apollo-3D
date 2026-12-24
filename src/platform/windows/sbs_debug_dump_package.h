/**
 * @file src/platform/windows/sbs_debug_dump_package.h
 * @brief Dump 3D internals: the CPU-owned copy of one matched frame and its package writer.
 */
#pragma once

// platform includes
#include <d3d11.h>

// standard includes
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <nlohmann/json_fwd.hpp>

// local includes
#include "src/config.h"
#include "src/depth_coordinate_v2.h"
#include "sbs_debug_dump.h"
#include "sbs_debug_dump_validate.h"

namespace platf::sbs_debug {

  namespace detail {

    static_assert(
      std::endian::native == std::endian::little,
      "Dump contracts explicitly use little-endian float and integer words."
    );

    struct texture_snapshot {
      D3D11_TEXTURE2D_DESC desc {};
      std::vector<std::uint8_t> bytes;
      std::size_t row_bytes = 0;
    };

    inline constexpr std::array<const char *, 9u> actual_draw_artifacts {{
      "actual_draw_M.u32", "actual_eye_field.f32",
      "game_original.bin", "game_ink.bin", "game_background_kind.u8",
      "focus_text_routes.u8", "focus_text_counts.u32",
      "actual_geometry_constants.u32", "actual_subtitle_constants.u32",
    }};
    inline constexpr std::size_t actual_draw_texture_count = 7u, actual_draw_buffer_count = 2u;
    inline constexpr std::size_t focus_routes_index = 5u, focus_stats_index = 6u;
    inline constexpr std::size_t game_original_index = 2u, game_ink_index = 3u, game_kind_index = 4u;
    constexpr bool actual_draw_is_texture(std::size_t index) {
      return index < actual_draw_texture_count;
    }
    constexpr std::size_t actual_draw_storage_index(std::size_t index) {
      return actual_draw_is_texture(index) ? index : index - actual_draw_texture_count;
    }
    static_assert([] {
      std::array<bool, actual_draw_texture_count> textures {};
      std::array<bool, actual_draw_buffer_count> buffers {};
      for (std::size_t index = 0u; index < actual_draw_artifacts.size(); ++index) {
        const auto storage = actual_draw_storage_index(index);
        const bool texture = actual_draw_is_texture(index);
        if (storage >= (texture ? textures.size() : buffers.size())) return false;
        bool &slot = texture ? textures[storage] : buffers[storage];
        if (slot) return false;
        slot = true;
      }
      return true;
    }());

    /**
     * CPU-owned copy of one authenticated render pair. D3D11 resources are read while the
     * immediate context is still owned by the render thread; the background publisher never
     * touches the device or context and therefore cannot race the live pipeline.
     */
    struct captured_dump_job {
      std::filesystem::path root;
      std::filesystem::path trigger;
      std::shared_ptr<std::atomic<bool>> button_request;
      bool by_button = false;
      bool by_file = false;
      frame completed;
      config::video_t::sbs_t cfg;
      const models::depth_coordinate_v2::model_preprocess_contract_t *preprocess = nullptr;

      normalization_state normalization {};
      bool depth_health_state_available = false;
      std::vector<std::uint8_t> adaptive_state;

      texture_snapshot source;
      texture_snapshot depth_input_source;
      std::vector<float> model_input;
      std::vector<float> raw_depth;
      texture_snapshot sbs;
      texture_snapshot v2_coordinate;
      texture_snapshot v2_candidate;
      texture_snapshot v2_vertical;
      texture_snapshot v2_vertical_conditioned;
      texture_snapshot v2_final;
      // Both records are empty when this frame has no text evidence.
      std::vector<std::uint8_t> text_identity;
      texture_snapshot text_band;
      std::vector<std::uint8_t> gpu_trace_ring;
      std::vector<float> v2_state;
      std::vector<float> v2_frame_stats;
      bool warp_map_available = false;
      texture_snapshot warp_map;
      bool warp_mask_available = false;
      texture_snapshot warp_mask;
      std::array<texture_snapshot, actual_draw_texture_count> actual_draw_textures;
      std::array<std::vector<std::uint8_t>, actual_draw_buffer_count> actual_draw_buffers;
      std::array<bool, actual_draw_artifacts.size()> actual_draw_available {};
      std::array<std::string, actual_draw_artifacts.size()> actual_draw_unavailable;
    };

    struct dump_publish_result {
      bool success = false;
      bool trigger_remove_failed = false;
      std::filesystem::path published_path;
      std::string error;
    };

    /**
     * Write one complete package folder from CPU-owned bytes. Runs only on the publication
     * worker and never touches the D3D11 device or context.
     */
    dump_publish_result publish_captured_dump(const captured_dump_job &job);
    void describe_game_layers(const captured_dump_job &job, nlohmann::json &subtitle_conditioning);
    void write_actual_draw_evidence(const captured_dump_job &job, const std::filesystem::path &dir, nlohmann::json &artifacts);

  }  // namespace detail
}  // namespace platf::sbs_debug
