/**
 * @file src/video_depth_estimator_authentication.cpp
 * @brief Structural authentication of a completed Host 3D depth observation.
 */
#include "video_depth_estimator.h"

#include "depth_coordinate_v2.h"
#include "prod_zipdepth_convex2x.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <windows.h>
#include <wrl/client.h>

namespace models {
  namespace {

    bool r32_float_texture_srv_matches(
      ID3D11ShaderResourceView *view,
      const std::uint32_t width,
      const std::uint32_t height,
      ID3D11Resource **identity = nullptr
    ) {
      if (!view || width == 0u || height == 0u) {
        return false;
      }
      Microsoft::WRL::ComPtr<ID3D11Resource> resource;
      view->GetResource(&resource);
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      if (!resource || FAILED(resource.As(&texture)) || !texture) {
        return false;
      }
      D3D11_TEXTURE2D_DESC desc {};
      texture->GetDesc(&desc);
      D3D11_SHADER_RESOURCE_VIEW_DESC view_desc {};
      view->GetDesc(&view_desc);
      const bool valid =
        desc.Width == width && desc.Height == height &&
        desc.MipLevels == 1u && desc.ArraySize == 1u &&
        desc.Format == DXGI_FORMAT_R32_FLOAT &&
        desc.SampleDesc.Count == 1u && desc.SampleDesc.Quality == 0u &&
        view_desc.Format == DXGI_FORMAT_R32_FLOAT &&
        view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
        view_desc.Texture2D.MostDetailedMip == 0u &&
        view_desc.Texture2D.MipLevels == 1u;
      if (valid && identity) {
        *identity = resource.Detach();
      }
      return valid;
    }

  }  // namespace

  bool parallax_v2_result_is_authenticated(const depth_observation_views_t &result) {
    const bool expects_base_diagnostics = !result.base_diagnostics_omitted;
    if (!result.completed_frame_valid || result.completed_frame_id == 0u ||
        !result.parallax_v2_producer_active ||
        static_cast<bool>(result.v2_candidate_parallax) != expects_base_diagnostics ||
        static_cast<bool>(result.v2_vertical_majorant) != expects_base_diagnostics ||
        static_cast<bool>(result.v2_vertical_conditioned) != expects_base_diagnostics ||
        !result.v2_base_final_parallax ||
        !result.v2_state || !result.v2_frame_stats ||
        !result.raw_model_provenance || !result.composite_depth_runtime_provenance ||
        !result.parallax_v2_shader_provenance ||
        result.raw_width <= 0 || result.raw_height <= 0 ||
        result.field_width <= 0 || result.field_height <= 0) {
      return false;
    }

    const auto &input_region = result.input_region;
    const auto calibrated_dav2_shape = input_region.calibrated_shape();
    const auto fused_shape = host_sbs_convex2x_field_shape(calibrated_dav2_shape);
    const depth_tensor_shape_t result_shape {result.raw_width, result.raw_height};
    const depth_tensor_shape_t field_shape {result.field_width, result.field_height};
    if (!input_region.valid() ||
        !host_sbs_v2_source_resolution_is_supported(
          input_region.source_width, input_region.source_height) ||
        !fused_shape || *fused_shape != result_shape ||
        !input_region.tensor_content.valid(result_shape)) {
      return false;
    }
    if (input_region.is_video_region()) {
      const auto expected = plan_host_sbs_v2_video_region(
        {input_region.left, input_region.top, input_region.right, input_region.bottom},
        input_region.source_width,
        input_region.source_height,
        calibrated_dav2_shape
      );
      const auto expected_content = expected ?
                                      host_sbs_convex2x_content_rect(
                                        expected->tensor_content,
                                        calibrated_dav2_shape
                                      ) : std::nullopt;
      if (!expected || expected->source_rect != depth_source_rect_t {
            input_region.left, input_region.top, input_region.right, input_region.bottom
          } || !expected_content || *expected_content != input_region.tensor_content) {
        return false;
      }
    } else if (!input_region.tensor_content.full(result_shape)) {
      return false;
    }
    if (field_shape != result_shape ||
        result.field_content != input_region.tensor_content) {
      return false;
    }

    std::array<Microsoft::WRL::ComPtr<ID3D11Resource>, 6u> field_resources;
    const std::array<ID3D11ShaderResourceView *, 4u> field_views {
      result.v2_candidate_parallax.Get(),
      result.v2_vertical_majorant.Get(),
      result.v2_vertical_conditioned.Get(),
      result.v2_base_final_parallax.Get(),
    };
    for (std::size_t index = 0u; index < field_views.size(); ++index) {
      if (!field_views[index]) {
        // The completeness check above permits absent diagnostics.
        continue;
      }
      ID3D11Resource *resource = nullptr;
      if (!r32_float_texture_srv_matches(
            field_views[index],
            static_cast<std::uint32_t>(result.field_width),
            static_cast<std::uint32_t>(result.field_height),
            &resource
          )) {
        return false;
      }
      field_resources[index].Attach(resource);
      for (std::size_t previous = 0u; previous < index; ++previous) {
        if (field_resources[previous].Get() == field_resources[index].Get()) {
          return false;
        }
      }
    }
    if (result.v2_coordinate) {
      ID3D11Resource *resource = nullptr;
      if (!r32_float_texture_srv_matches(
            result.v2_coordinate.Get(),
            static_cast<std::uint32_t>(result.field_width),
            static_cast<std::uint32_t>(result.field_height),
            &resource
          )) {
        return false;
      }
      field_resources.back().Attach(resource);
      for (std::size_t previous = 0u; previous + 1u < field_resources.size(); ++previous) {
        if (field_resources[previous].Get() == field_resources.back().Get()) {
          return false;
        }
      }
    }
    if (!result.text_identity) {
      return false;
    }

    if (!parallax_v2_shader_provenance_matches_current_contract(
          *result.parallax_v2_shader_provenance
        )) {
      return false;
    }

    const auto &model = *result.raw_model_provenance;
    const auto *calibration = depth_coordinate_v2::find_capture_calibration(
      model.depth_model,
      model.depth_model_url,
      model.onnx_sha256,
      model.preprocess_profile,
      model.preprocess_source_closure_sha256,
      static_cast<std::uint32_t>(calibrated_dav2_shape.width),
      static_cast<std::uint32_t>(calibrated_dav2_shape.height)
    );
    if (!calibration ||
        !depth_coordinate_v2::joint_plane_mode_word_is_valid(result.parallax_v2_joint_plane_mode) ||
        std::abs(result.parallax_v2_raw_coordinate_scale -
                 calibration->raw_coordinate_scale) > 1.0e-6f ||
        !depth_coordinate_v2::parallax_runtime_constants_are_valid(
          result.parallax_v2_raw_coordinate_scale,
          result.parallax_v2_requested_pop_strength,
          result.parallax_v2_requested_gain
        )) {
      return false;
    }
    const auto &composite = *result.composite_depth_runtime_provenance;
    // These names are fixed by the compiled contract, not by the completed frame. Keep their
    // storage while retaining every resource, provenance, and owner check on each result.
    static const std::string manifest_name =
      std::string {prod_zipdepth_convex2x::logical_model} +
      ".active-engine.json";
    if (composite.model != prod_zipdepth_convex2x::logical_model ||
        composite.onnx_sha256 != prod_zipdepth_convex2x::fused_onnx_sha256 ||
        composite.embedded_dav2_onnx_sha256 !=
          prod_zipdepth_convex2x::dav2_onnx_sha256 ||
        composite.embedded_dav2_onnx_sha256 != model.onnx_sha256 ||
        composite.zipdepth_checkpoint_sha256 !=
          prod_zipdepth_convex2x::zipdepth_checkpoint_sha256 ||
        composite.guidance_preprocess_source_closure_sha256 !=
          model.preprocess_source_closure_sha256 ||
        composite.engine_recipe != prod_zipdepth_convex2x::engine_recipe ||
        !is_current_depth_engine_filename(composite.engine_artifact) ||
        composite.active_engine_manifest != manifest_name ||
        result.guidance_width != result_shape.width ||
        result.guidance_height != result_shape.height ||
        result.refined_width != result_shape.width ||
        result.refined_height != result_shape.height ||
        static_cast<bool>(result.guidance_model_input_snapshot) !=
          static_cast<bool>(result.refined_model_depth_snapshot) ||
        (result.guidance_model_input_snapshot &&
         result.guidance_model_input_snapshot.Get() != result.model_input_snapshot.Get()) ||
        (result.refined_model_depth_snapshot &&
         result.refined_model_depth_snapshot.Get() != result.raw_model_depth_snapshot.Get())) {
      return false;
    }
    return true;
  }
}  // namespace models
