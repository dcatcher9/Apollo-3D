/**
 * @file src/model_manager.h
 * @brief TensorRT engine build constants and cache naming for the depth and text mask models.
 */
#pragma once
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <filesystem>
#include <optional>

#include "config.h"
#include "generated/depth_coordinate_v2_contract.h"
#include "prod_zipdepth_convex2x.h"

namespace models {
    // TensorRT tactic-selection target for the shipping landscape DA-V2 path. Both dimensions
    // are patch-aligned (14 px), and match the 16:9 production tensor selected from the default
    // short side. The recipe tag must change whenever the serialized-engine build contract does.
    inline constexpr int depth_engine_opt_width = 770;
    inline constexpr int depth_engine_opt_height = 434;
    inline constexpr int depth_engine_builder_level = 5;
    // Upper bound of the dynamic-shape profile, and the cap applied when fitting the source
    // aspect. 1036 = 74 patches, chosen so the two ultrawide production cases reach the full
    // configured short side instead of dropping a patch row: 21:9 needs 1036x434 and 5K2K
    // 1022x434, both of which the previous 1008 bound forced down to a 420 short side.
    inline constexpr int depth_engine_max_dim = 1036;
    // TensorRT 11.2 cannot compile the dynamic convex gather under a ranged profile. The fused
    // graph owns the authenticated HIGH public shapes as point profiles in contract order.
    inline constexpr bool fused_depth_profile_contracts_match = []() {
      if (prod_zipdepth_convex2x::fixed_profile_shapes.size() !=
            depth_coordinate_v2::model_calibrated_shapes.size() ||
          prod_zipdepth_convex2x::fixed_profile_shapes.size() !=
            depth_coordinate_v2::text_mask_live_field_shapes.size()) {
        return false;
      }
      for (std::size_t index = 0u;
           index < prod_zipdepth_convex2x::fixed_profile_shapes.size();
           ++index) {
        const auto high = prod_zipdepth_convex2x::fixed_profile_shapes[index];
        const auto coarse = depth_coordinate_v2::model_calibrated_shapes[index];
        const auto live = depth_coordinate_v2::text_mask_live_field_shapes[index];
        if (high.width != prod_zipdepth_convex2x::scale * coarse.width ||
            high.height != prod_zipdepth_convex2x::scale * coarse.height ||
            high.width != live[0] || high.height != live[1]) {
          return false;
        }
      }
      return true;
    }();
    static_assert(
      fused_depth_profile_contracts_match,
      "DAV2 calibration, fused TensorRT profiles, and high-field policy must stay identical"
    );
    static_assert(
      prod_zipdepth_convex2x::fixed_profile_shapes.front() ==
      prod_zipdepth_convex2x::high_shape_t {
        static_cast<std::uint32_t>(prod_zipdepth_convex2x::scale) *
          static_cast<std::uint32_t>(depth_engine_opt_width),
        static_cast<std::uint32_t>(prod_zipdepth_convex2x::scale) *
          static_cast<std::uint32_t>(depth_engine_opt_height),
      }
    );
    // The text mask network. The generated DVC2 contract owns its artifact, provenance, boundary
    // dimensions, tensor names and engine recipe; keep only the host builder level here.
    inline constexpr int text_mask_engine_width =
        static_cast<int>(depth_coordinate_v2::text_mask_input_width);
    inline constexpr int text_mask_engine_height =
        static_cast<int>(depth_coordinate_v2::text_mask_input_height);
    static_assert(depth_coordinate_v2::text_mask_output_width ==
                  depth_coordinate_v2::text_mask_input_width);
    static_assert(depth_coordinate_v2::text_mask_output_height ==
                  depth_coordinate_v2::text_mask_input_height);
    // The network's picture is one of the contract's shapes, the one whose width to height is
    // nearest the picture's own, as training chose it (tools/text_mask/elements.py, net_size).
    // The width and height above are the 16:9 one, which no other holds more cells than, so
    // buffers of that size hold every shape. The engine holds one profile of exactly each shape,
    // in the contract's order (a profile over all of them would size a context for a picture
    // 1344 wide and 960 high, which none is: 206 MiB against 92).
    struct text_mask_shape_t {
      int width = 0;
      int height = 0;
      constexpr bool operator==(const text_mask_shape_t &) const = default;
    };
    inline constexpr auto text_mask_engine_bounds = []() {
      struct {
        bool fits = true;
        int default_profile = -1;
      } bounds;
      int index = 0;
      for (const auto &shape : depth_coordinate_v2::text_mask_picture_shapes) {
        const int width = static_cast<int>(shape[0]), height = static_cast<int>(shape[1]);
        bounds.fits = bounds.fits && width * height <= text_mask_engine_width * text_mask_engine_height && width % 16 == 0 && height % 16 == 0;
        if (width == text_mask_engine_width && height == text_mask_engine_height) {
          bounds.default_profile = index;
        }
        ++index;
      }
      return bounds;
    }();
    // The profile of the 16:9 shape: the one a context is warmed with.
    inline constexpr int text_mask_engine_profile = text_mask_engine_bounds.default_profile;
    static_assert(text_mask_engine_profile >= 0, "the mask network's shapes must hold the 16:9 one");
    static_assert(text_mask_engine_bounds.fits, "a shape of the mask network holds more cells than the 16:9 one, or is no multiple of a thread group");
    // A picture whose ratio lies at the line between two shapes keeps `held`, the shape it had,
    // until another is nearer by more than this (in the logarithm of width to height: 2%), so a
    // region that moves by a pixel does not change the engine's shape frame after frame.
    inline constexpr double text_mask_shape_hold = 0.02;
    inline text_mask_shape_t text_mask_shape_for(const std::uint32_t picture_width, const std::uint32_t picture_height, const text_mask_shape_t held = {}) {
      text_mask_shape_t best {text_mask_engine_width, text_mask_engine_height};
      if (picture_width == 0u || picture_height == 0u) {
        return best;
      }
      const double ratio = std::log(static_cast<double>(picture_width) / static_cast<double>(picture_height));
      double nearest = -1.0, held_off = -1.0;
      for (const auto &shape : depth_coordinate_v2::text_mask_picture_shapes) {
        const double off = std::abs(std::log(static_cast<double>(shape[0]) / static_cast<double>(shape[1])) - ratio);
        if (nearest < 0.0 || off < nearest) {
          nearest = off;
          best = {static_cast<int>(shape[0]), static_cast<int>(shape[1])};
        }
        if (static_cast<int>(shape[0]) == held.width && static_cast<int>(shape[1]) == held.height) {
          held_off = off;
        }
      }
      return held_off >= 0.0 && held_off <= nearest + text_mask_shape_hold ? held : best;
    }
    /** The engine profile of one of the shapes, or -1 for another size. */
    constexpr int text_mask_profile_for(const text_mask_shape_t &shape) {
      int index = 0;
      for (const auto &known : depth_coordinate_v2::text_mask_picture_shapes) {
        if (static_cast<int>(known[0]) == shape.width && static_cast<int>(known[1]) == shape.height) {
          return index;
        }
        ++index;
      }
      return -1;
    }
    // Its output is this many planes of the input's size, plane after plane: the text answer,
    // then the line answer (src/host_sbs_text_mask_gpu.h).
    inline constexpr int text_mask_output_planes =
        static_cast<int>(depth_coordinate_v2::text_mask_output_c);
    inline constexpr std::string_view text_mask_input_tensor =
        depth_coordinate_v2::text_mask_input_name;
    inline constexpr std::string_view text_mask_output_tensor =
        depth_coordinate_v2::text_mask_output_name;
    inline constexpr int text_mask_engine_builder_level = 5;
    inline constexpr std::string_view text_mask_model_name =
        depth_coordinate_v2::text_mask_model_name;
    inline constexpr std::string_view text_mask_model_asset_path =
        depth_coordinate_v2::text_mask_asset_path;
    inline constexpr std::string_view text_mask_model_artifact_onnx_sha256 =
        depth_coordinate_v2::text_mask_artifact_onnx_sha256;
    inline constexpr std::string_view text_mask_engine_recipe =
        depth_coordinate_v2::text_mask_engine_recipe;

    /**
     * @brief Bounded cached depth filename binding recipe, runtime, device and ONNX identity.
     */
    std::string engine_filename(const config::depth_model_info& model, std::string_view compatibility_tag = {});

    /** Strict current production filename syntax; provenance hashes are validated separately. */
    bool is_current_depth_engine_filename(std::string_view filename);

    /** Includes the atomic-publication .part suffix and Windows native terminator. */
    bool engine_cache_path_fits_native_limit(const std::filesystem::path& path);

    /**
     * Bounded cached filename of the text mask network's engine. The compatibility tag must bind the complete
     * TensorRT runtime, GPU, and authenticated ONNX identity used to build the plan.
     */
    std::string text_mask_engine_filename(std::string_view compatibility_tag = {});

    /** The packaged ONNX source of the model, or an empty path when it is missing. */
    std::filesystem::path ensure_onnx_available(
        const std::filesystem::path& assets_dir,
        const std::string& model_name);

    /** Full SHA-256 of a file, as lowercase hexadecimal. Empty means the file could not be read. */
    std::string file_sha256_hex(const std::filesystem::path& path);
}
