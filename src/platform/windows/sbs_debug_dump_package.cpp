/**
 * @file src/platform/windows/sbs_debug_dump_package.cpp
 * @brief Dump 3D package writer: JSON documents, previews and the atomic package folder.
 */
#include "sbs_debug_dump_package.h"

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// platform includes
#include <windows.h>
#include <wrl/client.h>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "debug_dump_png.h"
#include "src/generated/sbs_adaptive_state_contract.h"
#include "src/depth_coordinate_v2.h"
#include "src/host_sbs/resolution.h"
#include "src/host_sbs/gpu_trace.h"
#include "src/host_sbs/shader_cache.h"
#include "src/logging.h"
#include "src/model_manager.h"
#include "src/prod_zipdepth_convex2x.h"
#include "src/video_depth_estimator.h"
#include "sbs_debug_dump_validate.h"

namespace platf::sbs_debug {

  using namespace std::literals;

  namespace {

    using namespace models::depth_coordinate_v2;
    using detail::actual_draw_artifacts;
    using detail::actual_draw_is_texture;
    using detail::actual_draw_storage_index;
    using detail::captured_dump_job;
    using detail::depth_input_region_error;
    using detail::dump_publish_result;
    using detail::gpu_trace_shader_identity_matches_contract;
    using detail::normalization_state;
    using detail::parallax_v2_shader_identity_matches_contract;
    using detail::texture_snapshot;

    nlohmann::json parallax_v2_shader_identity_json(
      const models::parallax_v2_shader_provenance_t &identity
    ) {
      return {
        {"source_closure_schema", identity.source_closure_schema},
        {"source_compile_flags", identity.source_compile_flags},
        {"source_macro_count", identity.source_macro_count},
        {"source_closure_sha256", identity.source_closure_sha256},
      };
    }

    nlohmann::json parallax_v2_coordinate_binding(
      const models::parallax_v2_shader_provenance_t &identity,
      const char *word_count_key,
      const std::size_t word_count
    ) {
      using namespace models::depth_coordinate_v2;
      auto binding = parallax_v2_shader_identity_json(identity);
      binding["schema"] = contract_schema;
      binding["tag"] = contract_tag;
      binding[word_count_key] = word_count;
      return binding;
    }

    nlohmann::json subtitle_shader_contract_json(
      const models::parallax_v2_shader_provenance_t &identity,
      nlohmann::json source_specs
    ) {
      using namespace models::depth_coordinate_v2;
      auto contract = parallax_v2_shader_identity_json(identity);
      contract["depth_coordinate_v2_schema"] = contract_schema;
      contract["depth_coordinate_v2_tag"] = contract_tag;
      contract["source_specs"] = std::move(source_specs);
      return contract;
    }

    nlohmann::json shader_spec_json(const models::host_sbs_shader_cache::shader_spec &spec) {
      return {
        {"source_file", std::string {spec.filename}},
        {"entrypoint", std::string {spec.entrypoint}},
        {"target", std::string {spec.target}},
      };
    }

    // The text mask network, and the passes that make its input and its matte. The tensors'
    // height and width are the frame's: the trained shape the picture was read at.
    nlohmann::json subtitle_mask_contract_json(
      const models::parallax_v2_shader_provenance_t &identity,
      const std::uint32_t mask_width,
      const std::uint32_t mask_height
    ) {
      using namespace models::depth_coordinate_v2;
      namespace shaders = models::host_sbs_shader_cache;
      return {
        {"contract_schema", text_mask_contract_schema},
        {"model", {
          {"name", std::string {text_mask_model_name}},
          {"asset_path", std::string {text_mask_asset_path}},
          {"artifact_onnx_sha256", std::string {text_mask_artifact_onnx_sha256}},
          {"source_url", std::string {text_mask_source_url}},
          {"source_onnx_sha256", std::string {text_mask_source_onnx_sha256}},
          {"conversion_tool", std::string {text_mask_conversion_tool}},
          {"conversion_version", std::string {text_mask_conversion_version}},
          {"conversion_recipe", std::string {text_mask_conversion_recipe}},
          {"conversion_calibration_profile", std::string {
            text_mask_conversion_calibration_profile
          }},
          {"engine_recipe", std::string {text_mask_engine_recipe}},
          {"preprocess_profile", std::string {text_mask_preprocess_profile}},
          {"source_crop", std::string {text_mask_source_crop}},
          {"input", {
            {"name", std::string {text_mask_input_name}},
            {"dtype", std::string {text_mask_input_dtype}},
            {"layout", std::string {text_mask_input_layout}},
            {"shape", {
              text_mask_input_n,
              text_mask_input_c,
              mask_height,
              mask_width,
            }},
            {"channels", {
              std::string {text_mask_input_channels[0]},
              std::string {text_mask_input_channels[1]},
              std::string {text_mask_input_channels[2]},
            }},
          }},
          {"output", {
            {"name", std::string {text_mask_output_name}},
            {"dtype", std::string {text_mask_output_dtype}},
            {"layout", std::string {text_mask_output_layout}},
            {"shape", {
              text_mask_output_n,
              text_mask_output_c,
              mask_height,
              mask_width,
            }},
          }},
        }},
        {"matte", {
          {"format", "R32_UINT at the band's native size; 1 where a pixel is protected as text, 2 only as a corner logo"},
          {"artifact", "actual_draw_M.u32"},
          {"recorded_with", "actual_draw_evidence.json"},
        }},
        {"shader_contract", subtitle_shader_contract_json(identity, nlohmann::json::array({
          shader_spec_json(shaders::host_sbs_text_mask_preprocess),
          shader_spec_json(shaders::host_sbs_text_mask_resolve),
        }))},
      };
    }

    // A mask the host was given, a Game 3D text game's own text: where it comes from and the
    // passes that make its matte. Those passes are a source closure of their own.
    nlohmann::json subtitle_given_mask_contract_json() {
      namespace shaders = models::host_sbs_shader_cache;
      auto specs = nlohmann::json::array();
      for (const auto &spec : shaders::text_given_mask_specs) {
        specs.push_back(shader_spec_json(spec));
      }
      return {
        {"source", "the coverage of its own text that a Game 3D text game's helper reports"},
        {"matte", {
          {"format", "R32_UINT at the size of the mask's rows; 1 where a pixel is protected (a given mask is text)"},
          {"artifact", "actual_draw_M.u32"},
          {"recorded_with", "actual_draw_evidence.json"},
        }},
        {"shader_contract", {
          {"source_closure_schema", shaders::source_closure_schema},
          {"source_compile_flags", shaders::shader_compile_flags},
          {"source_macro_count", shaders::source_macro_count},
          {"source_closure_sha256", std::string {shaders::text_given_mask_source_closure_sha256}},
          {"source_specs", std::move(specs)},
        }},
      };
    }

    // The plane the protected pixels are held at: the layout of its records, the rule's
    // numbers, and the passes that write the records.
    const char *normalization_frame_state_name(const float value) {
      if (value < 0.5f) {
        return "invalid-held";
      }
      if (value < 1.5f) {
        return "valid-with-history";
      }
      return "first-valid";
    }

    struct scalar_stats {
      std::size_t finite_count = 0;
      float minimum = std::numeric_limits<float>::quiet_NaN();
      float maximum = std::numeric_limits<float>::quiet_NaN();
    };

    struct raw_depth_dump_stats: scalar_stats {
      std::uint32_t width = 0;
      std::uint32_t height = 0;
    };

    struct warp_map_dump_stats {
      std::uint32_t width = 0;
      std::uint32_t height = 0;
      std::uint32_t eye_width = 0;
      std::uint32_t eye_height = 0;
      float content_scale_x = 1.0f;
      float content_scale_y = 1.0f;
    };

    std::string format_name(const DXGI_FORMAT format) {
      switch (format) {
        case DXGI_FORMAT_R8_UINT:
          return "DXGI_FORMAT_R8_UINT";
        case DXGI_FORMAT_R32_FLOAT:
          return "DXGI_FORMAT_R32_FLOAT";
        case DXGI_FORMAT_R32_UINT:
          return "DXGI_FORMAT_R32_UINT";
        case DXGI_FORMAT_B8G8R8A8_UNORM:
          return "DXGI_FORMAT_B8G8R8A8_UNORM";
        case DXGI_FORMAT_B8G8R8X8_UNORM:
          return "DXGI_FORMAT_B8G8R8X8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
          return "DXGI_FORMAT_B8G8R8A8_UNORM_SRGB";
        case DXGI_FORMAT_R8G8B8A8_UNORM:
          return "DXGI_FORMAT_R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
          return "DXGI_FORMAT_R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
          return "DXGI_FORMAT_R16G16B16A16_FLOAT";
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
          return "DXGI_FORMAT_R32G32B32A32_FLOAT";
        default:
          return "DXGI_FORMAT_UNKNOWN_" + std::to_string(static_cast<unsigned>(format));
      }
    }

    nlohmann::json texture_description(const texture_snapshot &snapshot) {
      return {
        {"width", snapshot.desc.Width},
        {"height", snapshot.desc.Height},
        {"format", format_name(snapshot.desc.Format)},
        {"format_value", static_cast<unsigned>(snapshot.desc.Format)},
      };
    }

    // Decode one IEEE binary16 value exactly: signed zero, subnormals, infinities and NaNs
    // keep their bits.
    float half_to_float(const std::uint16_t value) noexcept {
      const std::uint32_t sign = static_cast<std::uint32_t>(value & 0x8000u) << 16u;
      const std::uint32_t exponent = (value >> 10u) & 0x1fu;
      std::uint32_t mantissa = value & 0x03ffu;
      if (exponent == 0u) {
        if (mantissa == 0u) {
          return std::bit_cast<float>(sign);
        }
        std::uint32_t binary32_exponent = 127u - 14u;
        while ((mantissa & 0x0400u) == 0u) {
          mantissa <<= 1u;
          --binary32_exponent;
        }
        return std::bit_cast<float>(sign | (binary32_exponent << 23u) | ((mantissa & 0x03ffu) << 13u));
      }
      if (exponent == 0x1fu) {
        return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13u));
      }
      return std::bit_cast<float>(sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
    }

    inline std::uint8_t encode_srgb(float value) {
      value = std::clamp(value, 0.0f, 1.0f);
      const float encoded = value <= 0.0031308f ?
                              12.92f * value :
                              1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
      return static_cast<std::uint8_t>(std::lround(encoded * 255.0f));
    }

    inline std::uint8_t encode_unit(float value) {
      return static_cast<std::uint8_t>(
        std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)
      );
    }

    inline void tonemap_scrgb(float &r, float &g, float &b) {
      r = std::max(r, 0.0f);
      g = std::max(g, 0.0f);
      b = std::max(b, 0.0f);
      const float luminance =
        std::max(0.2126f * r + 0.7152f * g + 0.0722f * b, 0.0f);
      const float tone_scale = 1.0f / (1.0f + luminance);
      r *= tone_scale;
      g *= tone_scale;
      b *= tone_scale;
      const float gamut_scale =
        1.0f / std::max(1.0f, std::max(r, std::max(g, b)));
      r *= gamut_scale;
      g *= gamut_scale;
      b *= gamut_scale;
    }

    bool write_bytes(
      const std::filesystem::path &path,
      const void *data,
      const std::size_t size
    ) {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out) {
        return false;
      }
      if (size != 0) {
        out.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
      }
      out.flush();
      return out.good();
    }

    bool write_text(const std::filesystem::path &path, const std::string &text) {
      return write_bytes(path, text.data(), text.size());
    }

    bool write_json(const std::filesystem::path &path, const nlohmann::json &value) {
      try {
        return write_text(path, value.dump(2) + "\n");
      } catch (const std::exception &error) {
        BOOST_LOG(warning) << "SBS debug dump: JSON serialization failed for "sv
                           << path.string() << ": " << error.what();
        return false;
      }
    }

    bool texture_to_rgb(
      const texture_snapshot &snapshot,
      const models::input_color_space color_space,
      std::vector<std::uint8_t> &rgb
    ) {
      const auto width = snapshot.desc.Width;
      const auto height = snapshot.desc.Height;
      if (
        static_cast<std::uint64_t>(width) * height >
        SIZE_MAX / 3u
      ) {
        return false;
      }
      rgb.resize(static_cast<std::size_t>(width) * height * 3u);
      for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t *input =
          snapshot.bytes.data() + static_cast<std::size_t>(y) * snapshot.row_bytes;
        std::uint8_t *output =
          rgb.data() + static_cast<std::size_t>(y) * width * 3u;
        for (std::uint32_t x = 0; x < width; ++x) {
          std::uint8_t r;
          std::uint8_t g;
          std::uint8_t b;
          switch (snapshot.desc.Format) {
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
              {
                const auto *pixel =
                  reinterpret_cast<const std::uint16_t *>(input + static_cast<std::size_t>(x) * 8u);
                float rf = half_to_float(pixel[0]);
                float gf = half_to_float(pixel[1]);
                float bf = half_to_float(pixel[2]);
                if (!std::isfinite(rf) || !std::isfinite(gf) || !std::isfinite(bf)) {
                  r = 255;
                  g = 0;
                  b = 255;
                } else {
                  if (color_space == models::input_color_space::scrgb_hdr) {
                    tonemap_scrgb(rf, gf, bf);
                  }
                  if (color_space == models::input_color_space::srgb) {
                    // Some capture paths conservatively retain FP16 storage for sRGB code
                    // values. The warp copies those values unchanged, so applying an OETF here
                    // would double-gamma both source.png and sbs.png.
                    r = encode_unit(rf);
                    g = encode_unit(gf);
                    b = encode_unit(bf);
                  } else {
                    r = encode_srgb(rf);
                    g = encode_srgb(gf);
                    b = encode_srgb(bf);
                  }
                }
                break;
              }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
              {
                const std::uint8_t *pixel = input + static_cast<std::size_t>(x) * 4u;
                b = pixel[0];
                g = pixel[1];
                r = pixel[2];
                break;
              }
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
              {
                const std::uint8_t *pixel = input + static_cast<std::size_t>(x) * 4u;
                r = pixel[0];
                g = pixel[1];
                b = pixel[2];
                break;
              }
            default:
              return false;
          }
          output[static_cast<std::size_t>(x) * 3u + 0u] = r;
          output[static_cast<std::size_t>(x) * 3u + 1u] = g;
          output[static_cast<std::size_t>(x) * 3u + 2u] = b;
        }
      }
      return true;
    }

    bool write_color_preview(
      const std::filesystem::path &path,
      const texture_snapshot &snapshot,
      const models::input_color_space color_space
    ) {
      std::vector<std::uint8_t> rgb;
      return texture_to_rgb(snapshot, color_space, rgb) &&
             debug_dump::write_png(path, snapshot.desc.Width, snapshot.desc.Height, rgb);
    }

    bool texture_float_values(
      const texture_snapshot &snapshot,
      std::vector<float> &values
    ) {
      if (snapshot.desc.Format != DXGI_FORMAT_R32_FLOAT) {
        return false;
      }
      const std::size_t count =
        static_cast<std::size_t>(snapshot.desc.Width) * snapshot.desc.Height;
      if (snapshot.bytes.size() != count * sizeof(float)) {
        return false;
      }
      values.resize(count);
      std::memcpy(values.data(), snapshot.bytes.data(), snapshot.bytes.size());
      return true;
    }

    scalar_stats calculate_scalar_stats(const std::vector<float> &values);

    bool write_float_texture(
      const std::filesystem::path &data_path,
      const texture_snapshot &snapshot
    ) {
      std::vector<float> values;
      if (!texture_float_values(snapshot, values)) {
        return false;
      }
      const scalar_stats stats = calculate_scalar_stats(values);
      if (stats.finite_count != values.size()) {
        return false;
      }
      return write_bytes(data_path, values.data(), values.size() * sizeof(float));
    }

    scalar_stats calculate_scalar_stats(const std::vector<float> &values) {
      scalar_stats stats;
      std::vector<float> finite;
      finite.reserve(values.size());
      for (const float value : values) {
        if (std::isfinite(value)) {
          finite.push_back(value);
        }
      }
      stats.finite_count = finite.size();
      if (finite.empty()) {
        return stats;
      }
      const auto bounds = std::minmax_element(finite.begin(), finite.end());
      stats.minimum = *bounds.first;
      stats.maximum = *bounds.second;
      return stats;
    }

    bool dump_model_input(
      const std::vector<float> &values,
      const int width,
      const int height,
      const std::filesystem::path &dir,
      const models::depth_coordinate_v2::model_preprocess_contract_t &preprocess
    ) {
      if (width <= 0 || height <= 0) {
        return false;
      }
      const std::uint64_t pixel_count =
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
      if (pixel_count > SIZE_MAX / (3u * sizeof(float))) {
        return false;
      }
      if (
        values.size() != static_cast<std::size_t>(pixel_count) * 3u ||
        !std::all_of(values.begin(), values.end(), [](const float value) {
          return std::isfinite(value);
        }) ||
        !write_bytes(
          dir / "model_input.f32",
          values.data(),
          values.size() * sizeof(float)
        )
      ) {
        return false;
      }

      const nlohmann::json shape {
        {"schema", preprocess.model_input_schema},
        {"width", width},
        {"height", height},
        {"dtype", std::string {preprocess.dtype}},
        {"layout", std::string {preprocess.layout}},
        {"channels", {
                       std::string {preprocess.channels[0]},
                       std::string {preprocess.channels[1]},
                       std::string {preprocess.channels[2]},
                     }},
        {"stage", std::string {preprocess.stage}},
        {"imagenet_mean", preprocess.imagenet_mean},
        {"imagenet_std", preprocess.imagenet_std},
      };
      return write_json(dir / "model_input_shape.json", shape);
    }

    bool dump_raw_depth(
      const std::vector<float> &values,
      const int width,
      const int height,
      const std::filesystem::path &dir,
      raw_depth_dump_stats &stats
    ) {
      if (width <= 0 || height <= 0) {
        return false;
      }
      const std::uint64_t value_count =
        static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
      if (value_count > SIZE_MAX / sizeof(float)) {
        return false;
      }
      if (values.size() != static_cast<std::size_t>(value_count)) {
        return false;
      }
      const scalar_stats scalar = calculate_scalar_stats(values);
      static_cast<scalar_stats &>(stats) = scalar;
      stats.width = static_cast<std::uint32_t>(width);
      stats.height = static_cast<std::uint32_t>(height);
      if (
        scalar.finite_count == 0 ||
        !write_bytes(
          dir / "raw_depth.f32",
          values.data(),
          values.size() * sizeof(float)
        )
      ) {
        return false;
      }
      return true;
    }

    bool dump_v2_float_texture(
      const texture_snapshot &snapshot,
      const std::filesystem::path &dir,
      const std::string_view stem
    ) {
      const std::string name(stem);
      return write_float_texture(dir / (name + ".f32"), snapshot);
    }

    bool dump_parallax_v2_state(
      const frame &completed,
      const std::vector<float> &state,
      const std::vector<float> &frame_stats,
      const std::filesystem::path &dir,
      nlohmann::json &summary
    ) {
      using namespace models::depth_coordinate_v2;
      if (!parallax_v2_shader_identity_matches_contract(
            completed.parallax_v2_shader_provenance
          )) {
        return false;
      }
      const auto &shader_identity = *completed.parallax_v2_shader_provenance;
      if (!detail::parallax_v2_state_matches_frame(state, frame_stats, completed)) {
        return false;
      }
      state_words_t state_words {};
      std::memcpy(state_words.data(), state.data(), sizeof(state_words));
      const bool state_frame_valid = state[frame_valid] > 0.5f;
      const auto calibration_revision_value = state_words[calibration_revision];
      const auto camera_center_integrity_value = state_words[camera_center_integrity_bits];
      const auto renderer_authorization_value = state_words[renderer_authorization_bits];
      const bool camera_initialized =
        state[inverse_scale] > 0.0f &&
        acquired_calibration_revision_is_valid(calibration_revision_value);

      nlohmann::json fields = nlohmann::json::array();
      nlohmann::json named_values = nlohmann::json::object();
      for (std::size_t index = 0; index < state.size(); ++index) {
        const auto &descriptor = state_fields[index];
        const std::string name {descriptor.name};
        if (descriptor.gpu_encoding == state_gpu_encoding_e::uint_bits) {
          const auto bits = std::bit_cast<std::uint32_t>(state[index]);
          fields.push_back({
            {"index", index},
            {"name", name},
            {"type", "uint32-bitcast"},
            {"value", bits},
          });
          named_values[name] = bits;
          continue;
        }
        fields.push_back({
          {"index", index},
          {"name", name},
          {"type", "float32"},
          {"value", state[index]},
        });
        named_values[name] = state[index];
      }

      const auto joint_plane_mode_value = state_words[joint_plane_mode_bits];
      const float effective_gain_value = state_frame_valid ?
        completed.parallax_v2_requested_gain : 0.0f;
      const float latched_scale_value = camera_initialized ?
        1.0f / state[inverse_scale] : 0.0f;
      const nlohmann::json decoded {
        {"frame_valid", state_frame_valid},
        {"camera_valid", camera_initialized},
        {"calibration_revision", calibration_revision_value},
        {"contract_tag", contract_tag},
        {"requested_gain", completed.parallax_v2_requested_gain},
        {"requested_pop_strength", completed.parallax_v2_requested_pop_strength},
        {"latched_scale", latched_scale_value},
        {"convergence_curve", state[convergence_curve]},
        {"container_scale", state[container_scale]},
        {"effective_gain", effective_gain_value},
        {"camera_center_integrity_bits", camera_center_integrity_value},
        {"renderer_authorization_bits", renderer_authorization_value},
        {"joint_plane_mode", joint_plane_mode_value},
      };
      const nlohmann::json state_json {
        {"schema", v2_state_dump_schema},
        {"coordinate_contract", parallax_v2_coordinate_binding(
                                  shader_identity,
                                  "state_word_count",
                                  state_float_count
                                )},
        {"source", std::string {v2_state_source}},
        {"capture", std::string {v2_state_capture}},
        {"wire_contract", "authenticated live Host-SBS renderer input; not a client wire contract"},
        {"units", {
                    {"coordinate", "dimensionless canonical coordinate derived from raw depth"},
                    {"gain", completed.depth_input_region.is_video_region() ?
                        "one-eye ROI-local source-U per coordinate unit" :
                        "one-eye full-source-U per coordinate unit"},
                    {"parallax", completed.depth_input_region.is_video_region() ?
                      "signed one-eye ROI-local source-U; full-source renderer authority additionally requires depth_input_region embedding" :
                      "signed one-eye full-source-U"},
                  }},
        {"constants", {
                        {"raw_coordinate_scale", completed.parallax_v2_raw_coordinate_scale},
                        {"collapse_abs_epsilon", collapse_abs_epsilon},
                        {"gain_per_pop", gain_per_pop},
                        {"reference_pop_strength", reference_pop_strength},
                        {"reference_gain_at_reference_pop", parallax_gain},
                        {"requested_gain", completed.parallax_v2_requested_gain},
                        {"requested_pop_strength", completed.parallax_v2_requested_pop_strength},
                        {"direct_container_limit", direct_container_limit},
                        {"max_horizontal_slope", max_horizontal_slope},
                        {"max_vertical_shear", max_vertical_shear},
                        {"vertical_majorant_share", vertical_majorant_share},
                        {"convergence_curve_default", convergence_curve_default},
                      }},
        {"fields", std::move(fields)},
        {"named_values", std::move(named_values)},
        {"decoded", decoded},
        {"adaptation_semantics", {
                                    {"coordinate", "bounded-source-time-linear-raw-mean-and-robust-amplitude-reference"},
                                    {"convergence_curve", "continuously-tracked-mean-is-zero-plane"},
                                    {"requested_gain", "immutable-cfg-pop-strength-independent-of-display-limit"},
                                    {"container_scale", "abi-retained-identity-mode3-hard-representation-cap"},
                                    {"near_curve", "linear-coordinate-no-depth-curve-before-hard-representation-cap"},
                                    {"spatial_conditioner", "fixed-75pct-vertical-majorant-share-then-horizontal-majorant"},
                                  }},
      };

      nlohmann::json frame_named = nlohmann::json::object();
      for (std::size_t index = 0; index < frame_stats.size(); ++index) {
        frame_named[frame_stat_names[index]] = frame_stats[index];
      }
      const nlohmann::json frame_json {
        {"schema", v2_frame_stats_dump_schema},
        {"coordinate_contract", parallax_v2_coordinate_binding(
                                  shader_identity,
                                  "frame_stats_word_count",
                                  frame_stats_float_count
                                )},
        {"source", std::string {frame_stats_source}},
        {"named_values", std::move(frame_named)},
      };
      summary = decoded;
      summary["raw_coordinate_scale"] = completed.parallax_v2_raw_coordinate_scale;
      return write_json(dir / "v2_state.json", state_json) &&
             write_json(dir / "v2_frame_stats.json", frame_json);
    }

    const char *encoding_name(const sbs_adaptive_state::gpu_encoding_e encoding) {
      switch (encoding) {
        case sbs_adaptive_state::gpu_encoding_e::float_value:
          return "float_value";
        case sbs_adaptive_state::gpu_encoding_e::uint_bits:
          return "uint_bits";
        case sbs_adaptive_state::gpu_encoding_e::uint_valued_float:
          return "uint_valued_float";
      }
      return "unknown";
    }

    bool dump_adaptive_state(
      const std::vector<std::uint8_t> &bytes,
      const normalization_state &normalization,
      const frame &completed,
      const std::filesystem::path &dir,
      nlohmann::json &adaptive_summary
    ) {
      if (bytes.size() !=
          sbs_adaptive_state::word_count * sizeof(std::uint32_t)) {
        return false;
      }
      sbs_adaptive_state::words_t words {};
      std::memcpy(words.data(), bytes.data(), bytes.size());
      nlohmann::json fields = nlohmann::json::array();
      nlohmann::json values = nlohmann::json::array();
      nlohmann::json named_values = nlohmann::json::object();
      std::array<float, sbs_adaptive_state::word_count> scalars {};
      for (const auto &descriptor : sbs_adaptive_state::fields) {
        const std::size_t index = sbs_adaptive_state::index(descriptor.word);
        const std::uint32_t raw_word = words[index];
        nlohmann::json value;
        if (
          descriptor.gpu_encoding ==
          sbs_adaptive_state::gpu_encoding_e::uint_bits
        ) {
          value = raw_word;
        } else {
          const float scalar = std::bit_cast<float>(raw_word);
          if (!std::isfinite(scalar)) {
            return false;
          }
          scalars[index] = scalar;
          if (
            descriptor.gpu_encoding ==
            sbs_adaptive_state::gpu_encoding_e::uint_valued_float
          ) {
            if (
              scalar < 0.0f ||
              scalar > static_cast<float>(std::numeric_limits<std::uint32_t>::max()) ||
              std::trunc(scalar) != scalar
            ) {
              return false;
            }
            value = static_cast<std::uint32_t>(scalar);
          } else {
            value = scalar;
          }
        }
        values.push_back(value);
        named_values[std::string(descriptor.name)] = value;
        fields.push_back({
          {"index", index},
          {"name", std::string(descriptor.name)},
          {"json_type", std::string(descriptor.json_type)},
          {"gpu_encoding", encoding_name(descriptor.gpu_encoding)},
          {"raw_word", raw_word},
          {"value", std::move(value)},
        });
      }

      using sbs_adaptive_state::word_e;
      adaptive_summary = {
        {"schema", sbs_adaptive_state::schema_version},
        {"source", std::string(sbs_adaptive_state::source)},
        {"capture", std::string(sbs_adaptive_state::capture)},
        {"role", "comparison-only depth-health state; no live V2 geometry authority"},
        {"matched_frame_id", completed.matched_frame_id},
        {"depth_model", completed.depth_model},
        {"fields", std::move(fields)},
        {"values", std::move(values)},
        {"named_values", std::move(named_values)},
        {"decoded", {
                      {"empty_raw_count", words[sbs_adaptive_state::index(word_e::empty_raw_count)]},
                      {"collapsed_raw_count", words[sbs_adaptive_state::index(word_e::collapsed_raw_count)]},
                      {"geometry_authority", false},
                    }},
        {"normalization", {
                            {"role", "comparison-only depth normalization state"},
                            {"effective_lower", normalization.lower},
                            {"effective_upper", normalization.upper},
                            {"initialized", normalization.initialized > 0.5f},
                            {"initialized_value", normalization.initialized},
                            {"frame_state", normalization_frame_state_name(normalization.frame_state)},
                            {"frame_state_value", normalization.frame_state},
                          }},
      };
      return write_json(dir / "adaptive_state.json", adaptive_summary);
    }

    bool dump_warp_map(
      const texture_snapshot &mapping,
      const std::uint32_t source_width,
      const std::uint32_t source_height,
      const std::filesystem::path &dir,
      warp_map_dump_stats &stats
    ) {
      std::vector<float> map;
      if (
        !texture_float_values(mapping, map) ||
        mapping.desc.Width < 2u || (mapping.desc.Width & 1u) != 0u ||
        source_width == 0u || source_height == 0u
      ) {
        return false;
      }
      stats.width = mapping.desc.Width;
      stats.height = mapping.desc.Height;
      stats.eye_width = mapping.desc.Width / 2u;
      stats.eye_height = mapping.desc.Height;
      const float source_aspect =
        static_cast<float>(source_width) / static_cast<float>(source_height);
      const float eye_aspect =
        static_cast<float>(stats.eye_width) / static_cast<float>(stats.eye_height);
      stats.content_scale_x =
        eye_aspect > source_aspect ? source_aspect / eye_aspect : 1.0f;
      stats.content_scale_y =
        eye_aspect < source_aspect ? eye_aspect / source_aspect : 1.0f;
      if (!std::all_of(map.begin(), map.end(), [](const float value) {
            return std::isfinite(value);
          })) {
        return false;
      }
      return write_bytes(
        dir / "warp_map.f32",
        map.data(),
        map.size() * sizeof(float)
      );
    }

    nlohmann::json config_json(
      const config::video_t::sbs_t &cfg,
      const frame &completed,
      const std::string &model_name,
      const std::string &effective_model_url
    ) {
      return {
        {"schema", 3},
        {"shared_configured", {
          {"pop_strength", cfg.pop_strength},
          {"max_packed_encode_width", cfg.max_encode_width},
        }},
        {"live_effective", {
          {"renderer", "depth-coordinate-v2"},
          {"pop_strength", completed.parallax_v2_requested_pop_strength},
          {"adaptive_pop", false},
          {"zero_plane_authority", "continuously source-time tracked raw mean"},
          {"depth_model", model_name},
          {"depth_model_url", effective_model_url},
          {"model_input_width", completed.model_width},
          {"model_input_height", completed.model_height},
          {"cuda_graph_active", completed.cuda_graph_active},
          {"normalization_analysis", {
            {"depth_ema", config::host_sbs_v2_live_calibration::depth_ema},
            {"ema_edge_change", config::host_sbs_v2_live_calibration::edge_change},
            {"ema_edge_gradient", config::host_sbs_v2_live_calibration::edge_gradient},
            {"ema_edge_strength", config::host_sbs_v2_live_calibration::edge_strength},
            {"minmax_ema", config::host_sbs_v2_live_calibration::minmax_ema},
          }},
        }},
      };
    }

    nlohmann::json artifact_description(
      const bool available,
      const bool required,
      const std::string_view stage,
      const std::string_view description
    ) {
      return {
        {"available", available},
        {"required", required},
        {"stage", std::string(stage)},
        {"description", std::string(description)},
      };
    }

    nlohmann::json hashed_artifact_description(
      const bool available,
      const bool required,
      const std::string_view stage,
      const std::string_view description,
      const std::string &sha256
    ) {
      auto descriptor = artifact_description(available, required, stage, description);
      descriptor["sha256"] = sha256;
      return descriptor;
    }

  }  // namespace

  namespace detail {
    void describe_game_layers(const captured_dump_job &job, nlohmann::json &subtitle_conditioning) {
      if (!job.completed.actual_draw.game_layers) return;
      subtitle_conditioning["mode"] = "game-text-layers-v2";
      subtitle_conditioning["protection"] = "ink-p95-overlay";
      subtitle_conditioning["native_input"] = job.completed.actual_draw.native_input;
      auto &files = subtitle_conditioning["artifacts"];
      files["clean_scene"] = "render_source.bin";
      files["original"] = "game_original.bin";
      files["premultiplied_ink"] = "game_ink.bin";
      files["background_kind"] = "game_background_kind.u8";
      subtitle_conditioning["background_kind_codes"] = {
        {"0", "unchanged"}, {"1", "estimated"}, {"2", "native"}, {"3", "unresolved"}
      };
      subtitle_conditioning["background_pixels"] = nullptr;
      if (job.actual_draw_available[detail::game_kind_index]) {
        std::array<std::uint64_t, 4> counts {};
        for (auto value : job.actual_draw_textures[detail::game_kind_index].bytes) {
          if (value < counts.size()) ++counts[value];
        }
        subtitle_conditioning["background_pixels"] = {
          {"estimated", counts[1]}, {"native", counts[2]}, {"unresolved", counts[3]}
        };
      }
    }

    static nlohmann::json focus_evidence(const captured_dump_job &job, const std::filesystem::path &dir,
                                          nlohmann::json &artifacts) {
      const auto &e = job.completed.actual_draw;
      const bool applied = e.captured && e.program == "focus-v2";
      nlohmann::json info {
        {"requested", e.focus_requested}, {"applied", applied}, {"text_context", e.focus_text_context},
        {"packed_preview", "sbs.png"}, {"counts", nullptr},
        {"routes", {{"0", "no marked sample"}, {"1", "identity rejected (red)"},
                    {"2", "colour rejected (orange)"}, {"3", "protected (green)"}}}
      };
      if (!applied) return info;
      const auto &stats = job.actual_draw_textures[focus_stats_index];
      std::array<std::uint32_t, 10> c {};
      if (job.actual_draw_available[focus_stats_index] && stats.desc.Format == DXGI_FORMAT_R32_UINT &&
          stats.desc.Width == c.size() && stats.desc.Height == 1 && stats.bytes.size() == sizeof(c)) {
        std::memcpy(c.data(), stats.bytes.data(), sizeof(c));
        const auto eye = [&](std::size_t i) {
          return nlohmann::json {{"marked_samples", c[i] + c[i+1] + c[i+2]}, {"identity_rejected", c[i]},
                                 {"rgb_rejected", c[i+1]}, {"protected", c[i+2]}};
        };
        info["counts"] = {
          {"mask_bound", c[8] != 0}, {"identity_authorized", c[9] != 0},
          {"native_marked", c[0]}, {"native_verified", c[1]},
          {"left", eye(2)}, {"right", eye(5)}
        };
      }
      const auto &map = job.actual_draw_textures[focus_routes_index];
      const auto w = map.desc.Width, h = map.desc.Height;
      const bool preview = job.actual_draw_available[focus_routes_index] &&
        map.desc.Format == DXGI_FORMAT_R8_UINT && w && h && map.row_bytes == w &&
        map.bytes.size() == static_cast<std::size_t>(w) * h &&
        debug_dump::write_png(dir / "focus_text.png", w, h, [&](std::uint32_t y, std::uint8_t *row) {
          constexpr std::uint8_t colours[][3] {{0, 0, 0}, {255, 40, 40}, {255, 166, 0}, {0, 230, 125}};
          for (std::uint32_t x = 0; x < w; ++x) {
            const auto code = map.bytes[map.row_bytes * y + x];
            std::memcpy(row + 3u * x, colours[code <= 3 ? code : 0], 3u);
          }
        });
      artifacts["focus_text.png"] = artifact_description(preview, false, "Focus subtitle sample decisions",
        "Packed stereo. Green preserved, red identity rejected, orange colour rejected, black unmarked.");
      return info;
    }

    void write_actual_draw_evidence(const captured_dump_job &job, const std::filesystem::path &dir,
      nlohmann::json &artifacts) {
      const auto &e = job.completed.actual_draw;
      if (!e.requested) return;
      nlohmann::json entries = nlohmann::json::object();
      for (std::size_t i = 0u; i < actual_draw_artifacts.size(); ++i) {
        if (e.program != "focus-v2" && (i == focus_routes_index || i == focus_stats_index)) continue;
        if (!e.game_layers && i >= detail::game_original_index && i <= detail::game_kind_index) continue;
        const auto storage = actual_draw_storage_index(i);
        const auto &bytes = actual_draw_is_texture(i) ? job.actual_draw_textures[storage].bytes : job.actual_draw_buffers[storage];
        bool available = job.actual_draw_available[i];
        std::string unavailable = job.actual_draw_unavailable[i];
        std::string digest;
        if (available) {
          available = write_bytes(dir / actual_draw_artifacts[i], bytes.data(), bytes.size());
          if (available) digest = models::file_sha256_hex(dir / actual_draw_artifacts[i]);
          available = available && !digest.empty();
          if (!available) unavailable = "optional artifact write/hash failed";
        }
        auto entry = hashed_artifact_description(available, false, "actual draw binding observation",
          "Literal requested-dump GPU readback; presence is not shader authorization or a per-pixel route.", digest);
        entry["byte_count"] = available ? bytes.size() : 0u;
        entry["unavailable_reason"] = available ? "" : unavailable;
        if (actual_draw_is_texture(i) && available) entry["texture"] = texture_description(job.actual_draw_textures[storage]);
        entries[actual_draw_artifacts[i]] = entry;
        artifacts[actual_draw_artifacts[i]] = entry;
      }
      nlohmann::json metadata {
        {"schema", 3u}, {"diagnostic_only", true}, {"captured", e.captured},
        {"unavailable_reason", e.unavailable_reason},
        {"observation_point", "PSGet bindings inside the recorder immediately before Draw and cleanup"},
        {"snapshot_order", "same immediate-context conversion; copies precede terminal dump event and next live reuse"},
        {"conversion_frame", e.conversion_frame}, {"model_frame", e.model_frame}, {"observation_us", e.observation_us},
        {"program", e.program},
        {"pixel_shader_address", e.pixel_shader_address}, {"pixel_shader_closure", e.pixel_shader_closure},
        {"binding_roles", {{"compute_t3", "actual_draw_M.u32"}, {"pixel_t15", "actual_eye_field.f32"}}},
        {"group_shader_sha256", e.matte ? std::string {models::host_sbs_shader_cache::text_group_planes_source_closure_sha256} : std::string {}},
        {"context_address", e.context_address}, {"colour_key", e.colour_key},
        {"actual_role_pointers", e.actual_role_pointers}, {"analysis_source_rect", e.analysis_source_rect},
        {"analysis_source_rect_layout", "left,top,width,height in full-source native pixels"},
        {"artifacts", entries},
      };
      if (e.game_layers) {
        metadata["binding_roles"] = {
          {"split_t1", "actual_draw_M.u32"}, {"split_t0", "game_original.bin"},
          {"scene_t0", "render_source.bin"}, {"overlay_t0", "game_ink.bin"},
          {"split_target2", "game_background_kind.u8"}
        };
        metadata["observation_point"] = "Matched game layer split, scene warp and ink P95 overlay on the same immediate context";
        metadata["group_shader_sha256"] = "";
        metadata["game_text_layers"] = true;
        metadata["native_input"] = e.native_input;
        for (const auto &[index, name] : std::array<std::pair<std::size_t, const char *>, 2> {{
               {detail::game_original_index, "game_original.png"}, {detail::game_ink_index, "game_ink.png"}
             }}) {
          const bool preview = job.actual_draw_available[index] &&
            write_color_preview(dir / name, job.actual_draw_textures[index], job.completed.color_space);
          artifacts[name] = artifact_description(preview, false, "game text separation",
            index == detail::game_original_index ? "Original capture before the layer split." :
              "Premultiplied text on black. The native binary preserves alpha.");
        }
      }
      if (e.focus_requested || e.program == "focus-v2") {
        metadata["focus"] = focus_evidence(job, dir, artifacts);
        if (e.program == "focus-v2") {
          metadata["binding_roles"]["target1"] = "focus_text_routes.u8";
          if (!e.game_layers) metadata["binding_roles"]["pixel_t3"] = "actual_draw_M.u32";
        }
      }
      const auto path = dir / "actual_draw_evidence.json";
      const bool written = write_json(path, metadata);
      const auto digest = written ? models::file_sha256_hex(path) : std::string {};
      const bool available = written && !digest.empty();
      auto descriptor = hashed_artifact_description(available, false,
        "actual draw binding observation", "Optional schema-3 group input and scene draw bindings.", digest);
      descriptor["unavailable_reason"] = available ? "" : "optional metadata write/hash failed";
      artifacts["actual_draw_evidence.json"] = std::move(descriptor);
    }

  }  // namespace detail

  namespace {
    const char *gpu_trace_submission_class_name(const std::uint32_t value) noexcept {
      using models::host_sbs_gpu_trace::submission_class_e;
      switch (static_cast<submission_class_e>(value)) {
        case submission_class_e::force_infer:
          return "force-infer";
        case submission_class_e::gpu_undecided:
          return "gpu-undecided";
        default:
          return "invalid";
      }
    }

    const char *gpu_trace_depth_disposition_name(const std::uint32_t value) noexcept {
      using models::host_sbs_gpu_trace::depth_disposition_e;
      switch (static_cast<depth_disposition_e>(value)) {
        case depth_disposition_e::reuse:
          return "reuse";
        case depth_disposition_e::infer:
          return "infer";
        default:
          return "invalid";
      }
    }

    const char *gpu_trace_subtitle_disposition_name(
      const std::uint32_t value
    ) noexcept {
      using models::host_sbs_gpu_trace::subtitle_disposition_e;
      switch (static_cast<subtitle_disposition_e>(value)) {
        case subtitle_disposition_e::suppressed:
          return "suppressed";
        case subtitle_disposition_e::optional_text_mask:
          return "optional-text-mask";
        case subtitle_disposition_e::abstention:
          return "abstention";
        default:
          return "invalid";
      }
    }

    const char *gpu_trace_host_outcome_name(const std::uint32_t value) noexcept {
      using models::host_sbs_gpu_trace::host_subtitle_outcome_e;
      switch (static_cast<host_subtitle_outcome_e>(value)) {
        case host_subtitle_outcome_e::suppressed:
          return "suppressed";
        case host_subtitle_outcome_e::ordinary_record:
          return "ordinary-record";
      }
      return "invalid";
    }

    const char *gpu_trace_expected_work_name(const std::uint32_t value) noexcept {
      using cuda_conditional_graph::work_flag_e;
      using cuda_conditional_graph::work_flags_value;
      if (value == work_flags_value(work_flag_e::none)) {
        return "none";
      }
      if (value == work_flags_value(work_flag_e::optional_text_mask)) {
        return "optional-text-mask";
      }
      if (value == work_flags_value(work_flag_e::subtitle_observation)) {
        return "subtitle-observation";
      }
      return "invalid";
    }

    std::uint32_t gpu_trace_word(
      const std::vector<std::uint8_t> &ring,
      const std::size_t index
    ) noexcept {
      std::uint32_t value = 0u;
      if (index < ring.size() / sizeof(value)) {
        std::memcpy(&value, ring.data() + index * sizeof(value), sizeof(value));
      }
      return value;
    }

    nlohmann::json gpu_trace_word_array(
      const std::vector<std::uint8_t> &ring,
      const std::size_t begin,
      const std::size_t count
    ) {
      auto result = nlohmann::json::array();
      for (std::size_t index = 0u; index < count; ++index) {
        result.push_back(gpu_trace_word(ring, begin + index));
      }
      return result;
    }

    nlohmann::json gpu_trace_contract_document(
      const models::host_sbs_gpu_trace_provenance_t &provenance
    ) {
      using namespace models::host_sbs_gpu_trace;
      using models::host_sbs_shader_cache::host_sbs_gpu_trace;
      using cuda_conditional_graph::work_flag_e;
      using cuda_conditional_graph::work_flags_value;
      const auto offset = [](const auto value) {
        return static_cast<std::uint32_t>(value);
      };
      return {
        {"schema", dump_contract_schema},
        {"role", "diagnostic-only accepted-root completion history; never rendering authority"},
        {"byte_order", "little-endian"},
        {"decoded_trace_schema", decoded_trace_schema},
        {"ring", {
          {"schema", ring_schema},
          {"tag", ring_tag},
          {"capacity", capacity},
          {"header_words", header_word_count},
          {"record_words", record_word_count},
          {"record_bytes", record_word_count * sizeof(std::uint32_t)},
          {"ring_words", ring_word_count},
          {"ring_bytes", ring_byte_count},
          {"record_array_word_offset", header_word_count},
          {"record_array_byte_offset", header_word_count * sizeof(std::uint32_t)},
          {"record_slot_word_stride", record_word_count},
          {"record_slot_byte_stride", record_word_count * sizeof(std::uint32_t)},
          {"commit_protocol", "header tag invalidated before slot overwrite; payload then record tag; cursor then header tag last"},
        }},
        {"header_word_offsets", {
          {"schema", offset(header_word_e::schema)},
          {"tag", offset(header_word_e::tag)},
          {"capacity", offset(header_word_e::capacity)},
          {"record_words", offset(header_word_e::record_words)},
          {"next_sequence_low", offset(header_word_e::next_sequence_low)},
          {"next_sequence_high", offset(header_word_e::next_sequence_high)},
          {"next_slot", offset(header_word_e::next_slot)},
          {"committed_count", offset(header_word_e::committed_count)},
          {"reserved_begin", offset(header_word_e::reserved_begin)},
          {"end", header_word_count},
        }},
        {"record_word_offsets", {
          {"schema", offset(record_word_e::schema)},
          {"commit_tag", offset(record_word_e::commit_tag)},
          {"sequence_low", offset(record_word_e::sequence_low)},
          {"sequence_high", offset(record_word_e::sequence_high)},
          {"frame_low", offset(record_word_e::frame_low)},
          {"frame_high", offset(record_word_e::frame_high)},
          {"analysis_generation_low", offset(record_word_e::analysis_generation_low)},
          {"analysis_generation_high", offset(record_word_e::analysis_generation_high)},
          {"domain_tag_low", offset(record_word_e::domain_tag_low)},
          {"domain_tag_high", offset(record_word_e::domain_tag_high)},
          {"transaction_token_low", offset(record_word_e::transaction_token_low)},
          {"transaction_token_high", offset(record_word_e::transaction_token_high)},
          {"submission_class", offset(record_word_e::submission_class)},
          {"depth_disposition", offset(record_word_e::depth_disposition)},
          {"expected_work", offset(record_word_e::expected_work)},
          {"subtitle_disposition", offset(record_word_e::subtitle_disposition)},
          {"flags", offset(record_word_e::flags)},
          {"host_subtitle_outcome", offset(record_word_e::host_subtitle_outcome)},
          {"source_width", offset(record_word_e::source_width)},
          {"source_height", offset(record_word_e::source_height)},
          {"field_width", offset(record_word_e::field_width)},
          {"field_height", offset(record_word_e::field_height)},
          {"transaction_words", offset(record_word_e::transaction_words)},
          {"reserved0", offset(record_word_e::reserved0)},
          {"transaction_begin", offset(record_word_e::transaction_begin)},
          {"identity_begin", offset(record_word_e::identity_begin)},
          {"observation_timestamp_low", offset(record_word_e::observation_timestamp_low)},
          {"observation_timestamp_high", offset(record_word_e::observation_timestamp_high)},
          {"reserved_begin", offset(record_word_e::reserved_begin)},
          {"end", record_word_count},
        }},
        {"record_sections", {
          {"transaction", {
            {"word_offset", offset(record_word_e::transaction_begin)},
            {"word_count", transaction_word_count},
            {"validity", "immutable postprocessed transaction snapshot; branch remains invalid unless RQST/CBRG/cookies/token/class all authenticate"},
          }},
          {"text_identity", {
            {"word_offset", offset(record_word_e::identity_begin)},
            {"word_count", identity_word_count},
            {"validity", "completed observation and depth owner, unused when suppressed"},
          }},
          {"observation_timestamp", {
            {"word_offset", offset(record_word_e::observation_timestamp_low)},
            {"word_count", 2u},
            {"validity", "nonzero monotonic source-observation microseconds; zero is invalid"},
          }},
          {"reserved", {
            {"word_offset", offset(record_word_e::reserved_begin)},
            {"word_count", record_word_count - offset(record_word_e::reserved_begin)},
            {"validity", "must be zero"},
          }},
        }},
        {"transaction_word_offsets", {
          {"receipt", {{"word_offset", 0u}, {"word_count", 8u}}},
          {"request", {{"word_offset", 8u}, {"word_count", 8u}}},
          {"indirect_dispatch_groups", {{"word_offset", 16u}, {"word_count", 48u}, {"group_word_stride", 4u}}},
        }},
        {"trace_constant_word_offsets", {
          {"frame_low", 0u}, {"frame_high", 1u},
          {"analysis_generation_low", 2u}, {"analysis_generation_high", 3u},
          {"domain_tag_low", 4u}, {"domain_tag_high", 5u},
          {"transaction_token_low", 6u}, {"transaction_token_high", 7u},
          {"expected_work", 8u}, {"submission_class", 9u},
          {"flags", 10u}, {"host_subtitle_outcome", 11u},
          {"source_width", 12u}, {"source_height", 13u},
          {"field_width", 14u}, {"field_height", 15u},
          {"observation_timestamp_low", 16u}, {"observation_timestamp_high", 17u},
          {"padding0", 18u}, {"padding1", 19u},
        }},
        {"tags", {{"header", ring_tag}, {"record", record_tag}}},
        {"receipt_abi", {
          {"decision_cookie", cuda_conditional_graph::decision_cookie},
          {"token_low_cookie", cuda_conditional_graph::token_low_cookie},
          {"token_high_cookie", cuda_conditional_graph::token_high_cookie},
          {"work_flags_cookie", cuda_conditional_graph::work_flags_cookie},
          {"proposal_magic", cuda_conditional_graph::proposal_magic},
          {"request_magic", cuda_conditional_graph::request_magic},
          {"receipt_magic", cuda_conditional_graph::receipt_magic},
          {"optional_text_mask_receipt_magic", cuda_conditional_graph::optional_text_mask_receipt_magic},
          {"branch", {{"reuse", 0u}, {"infer", 1u}}},
          {"work", {
            {"none", work_flags_value(work_flag_e::none)},
            {"optional_text_mask", work_flags_value(work_flag_e::optional_text_mask)},
            {"subtitle_observation", work_flags_value(work_flag_e::subtitle_observation)},
          }},
        }},
        {"enums", {
          {"submission_class", {{"invalid", 0u}, {"force_infer", 1u}, {"gpu_undecided", 2u}}},
          {"depth_disposition", {{"invalid", 0u}, {"reuse", 1u}, {"infer", 2u}}},
          {"subtitle_disposition", {
            {"suppressed", 0u}, {"optional_text_mask", 1u}, {"abstention", 2u},
            {"invalid", 6u},
          }},
          // 5 was a reuse holding the earlier frame's text: never written, rejected when read.
          {"retired_subtitle_disposition_values", nlohmann::json::array({5u})},
          {"host_subtitle_outcome", {
            {"suppressed", 0u}, {"ordinary_record", 1u},
          }},
          {"flags", {
            {"input_domain_reset", input_domain_reset},
            {"dump_forced_at_enqueue", dump_forced},
            {"text_mask_record_submitted", text_mask_record_submitted},
            {"subtitle_suppressed", subtitle_suppressed},
            {"subtitle_branch_gated", subtitle_branch_gated},
            {"known_mask", known_record_flags},
          }},
        }},
        {"text_identity", {
          {"schema", text_identity_schema},
          {"tag", text_identity_tag},
          {"word_count", text_identity_word_count},
        }},
        {"shader", {
          {"source_file", std::string {host_sbs_gpu_trace.filename}},
          {"entrypoint", std::string {host_sbs_gpu_trace.entrypoint}},
          {"profile", std::string {host_sbs_gpu_trace.target}},
          {"source_closure_schema", provenance.source_closure_schema},
          {"source_compile_flags", provenance.source_compile_flags},
          {"source_macro_count", provenance.source_macro_count},
          {"source_closure_sha256", provenance.source_closure_sha256},
        }},
      };
    }

    nlohmann::json gpu_trace_decoded_document(
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    ) {
      using namespace models::host_sbs_gpu_trace;
      const auto next_sequence = join_u64(
        gpu_trace_word(ring, word_index(header_word_e::next_sequence_low)),
        gpu_trace_word(ring, word_index(header_word_e::next_sequence_high))
      );
      const auto next_slot = gpu_trace_word(
        ring, word_index(header_word_e::next_slot)
      );
      const auto count = gpu_trace_word(
        ring, word_index(header_word_e::committed_count)
      );
      const auto oldest_sequence = next_sequence - count;
      const auto oldest_slot = (next_slot + capacity - count) % capacity;
      auto records = nlohmann::json::array();
      std::uint64_t matched_sequence = 0u;
      for (std::uint32_t ordinal = 0u; ordinal < count; ++ordinal) {
        const auto slot = (oldest_slot + ordinal) % capacity;
        const auto base = record_base(slot);
        const auto word = [&ring, base](const record_word_e field) {
          return gpu_trace_word(ring, base + word_index(field));
        };
        const auto sequence = join_u64(
          word(record_word_e::sequence_low), word(record_word_e::sequence_high)
        );
        const auto frame_id = join_u64(
          word(record_word_e::frame_low), word(record_word_e::frame_high)
        );
        const auto analysis_generation = join_u64(
          word(record_word_e::analysis_generation_low),
          word(record_word_e::analysis_generation_high)
        );
        const auto domain_tag = join_u64(
          word(record_word_e::domain_tag_low), word(record_word_e::domain_tag_high)
        );
        const auto token = join_u64(
          word(record_word_e::transaction_token_low),
          word(record_word_e::transaction_token_high)
        );
        const auto flags = word(record_word_e::flags);
        const bool branch_gated = (flags & subtitle_branch_gated) != 0u;
        const bool matched = frame_id == completed.matched_frame_id;
        if (matched) {
          matched_sequence = sequence;
        }
        records.push_back({
          {"sequence", sequence},
          {"ring_slot", slot},
          {"frame_id", frame_id},
          {"analysis_generation", analysis_generation},
          {"domain_tag", domain_tag},
          {"transaction_token", token},
          {"observation_timestamp_us", join_u64(
            word(record_word_e::observation_timestamp_low),
            word(record_word_e::observation_timestamp_high)
          )},
          {"submission_class", {
            {"value", word(record_word_e::submission_class)},
            {"name", gpu_trace_submission_class_name(word(record_word_e::submission_class))},
          }},
          {"depth_disposition", {
            {"value", word(record_word_e::depth_disposition)},
            {"name", gpu_trace_depth_disposition_name(word(record_word_e::depth_disposition))},
          }},
          {"expected_work", {
            {"value", word(record_word_e::expected_work)},
            {"name", gpu_trace_expected_work_name(word(record_word_e::expected_work))},
          }},
          {"subtitle_disposition", {
            {"value", word(record_word_e::subtitle_disposition)},
            {"name", gpu_trace_subtitle_disposition_name(word(record_word_e::subtitle_disposition))},
          }},
          {"host_subtitle_outcome", {
            {"value", word(record_word_e::host_subtitle_outcome)},
            {"name", gpu_trace_host_outcome_name(word(record_word_e::host_subtitle_outcome))},
          }},
          {"flags", {
            {"value", flags},
            {"input_domain_reset", (flags & input_domain_reset) != 0u},
            {"dump_forced_at_enqueue", (flags & dump_forced) != 0u},
            {"text_mask_record_submitted", (flags & text_mask_record_submitted) != 0u},
            {"subtitle_suppressed", (flags & subtitle_suppressed) != 0u},
            {"subtitle_branch_gated", branch_gated},
          }},
          {"analysis_source", {
            {"width", word(record_word_e::source_width)},
            {"height", word(record_word_e::source_height)},
          }},
          {"field", {
            {"width", word(record_word_e::field_width)},
            {"height", word(record_word_e::field_height)},
          }},
          {"matched_dump_frame", matched},
          {"transaction_words", gpu_trace_word_array(
            ring,
            base + word_index(record_word_e::transaction_begin),
            transaction_word_count
          )},
          {"text_identity_words", gpu_trace_word_array(
            ring, base + word_index(record_word_e::identity_begin), identity_word_count
          )},
        });
      }
      return {
        {"schema", decoded_trace_schema},
        {"role", "decoded diagnostic history; no rendering authority"},
        {"ring", {
          {"schema", ring_schema}, {"tag", ring_tag}, {"capacity", capacity},
          {"record_words", record_word_count}, {"next_sequence", next_sequence},
          {"next_slot", next_slot}, {"committed_count", count},
          {"oldest_sequence", oldest_sequence},
        }},
        {"capture_match", {
          {"matched_frame_id", completed.matched_frame_id},
          {"analysis_generation", completed.depth_input_region.analysis_generation},
          {"source_width", completed.depth_input_region.width()},
          {"source_height", completed.depth_input_region.height()},
          {"field_width", completed.field_width},
          {"field_height", completed.field_height},
          {"sequence", matched_sequence},
        }},
        {"records", std::move(records)},
      };
    }

    struct gpu_trace_publication_t {
      bool available = false;
      std::string raw_sha256;
      std::string decoded_sha256;
      std::string contract_sha256;
      nlohmann::json summary = nullptr;
    };

    gpu_trace_publication_t publish_gpu_trace_artifacts(
      const captured_dump_job &job,
      const std::filesystem::path &directory
    ) {
      gpu_trace_publication_t result;
      if (job.gpu_trace_ring.empty() || !job.completed.gpu_trace_provenance ||
          !gpu_trace_shader_identity_matches_contract(
            job.completed.gpu_trace_provenance
          ) || !detail::gpu_trace_ring_is_canonical(
            job.gpu_trace_ring, job.completed
          )) {
        return result;
      }
      const auto raw_path = directory / "gpu_trace_ring.u32";
      const auto decoded_path = directory / "gpu_trace.json";
      const auto contract_path = directory / "gpu_trace_contract.json";
      const auto decoded = gpu_trace_decoded_document(
        job.gpu_trace_ring, job.completed
      );
      const auto contract = gpu_trace_contract_document(
        *job.completed.gpu_trace_provenance
      );
      const auto remove_optional_artifacts = [&]() {
        std::error_code ignored;
        std::filesystem::remove(raw_path, ignored);
        ignored.clear();
        std::filesystem::remove(decoded_path, ignored);
        ignored.clear();
        std::filesystem::remove(contract_path, ignored);
      };
      if (!write_bytes(
            raw_path, job.gpu_trace_ring.data(), job.gpu_trace_ring.size()
          ) || !write_json(decoded_path, decoded) ||
          !write_json(contract_path, contract)) {
        remove_optional_artifacts();
        return result;
      }
      result.raw_sha256 = models::file_sha256_hex(raw_path);
      result.decoded_sha256 = models::file_sha256_hex(decoded_path);
      result.contract_sha256 = models::file_sha256_hex(contract_path);
      if (result.raw_sha256.empty() || result.decoded_sha256.empty() ||
          result.contract_sha256.empty()) {
        remove_optional_artifacts();
        return {};
      }
      result.available = true;
      result.summary = {
        {"available", true},
        {"required", false},
        {"rendering_authority", false},
        {"raw_artifact", "gpu_trace_ring.u32"},
        {"decoded_artifact", "gpu_trace.json"},
        {"contract_artifact", "gpu_trace_contract.json"},
        {"record_count", decoded.at("ring").at("committed_count")},
        {"oldest_sequence", decoded.at("ring").at("oldest_sequence")},
        {"next_sequence", decoded.at("ring").at("next_sequence")},
        {"matched_sequence", decoded.at("capture_match").at("sequence")},
        {"source_closure_sha256",
          job.completed.gpu_trace_provenance->source_closure_sha256},
      };
      return result;
    }

    nlohmann::json window_region_document(
      const window_region_snapshot &region
    ) {
      std::ostringstream hwnd;
      hwnd << "0x" << std::hex << std::uppercase << region.hwnd;
      return {
        {"schema", window_region_schema},
        {"capture", "same matched source/color/depth/render frame as the parent Dump 3D package"},
        {"role", "matched-window region provenance; no independent geometry or renderer authority"},
        {"authority_kind", window_region_authority_kind_name(region.authority_kind)},
        {"matched_frame_id", region.matched_frame_id},
        {"coordinate_space", {
          {"name", "matched-source-pixels"},
          {"rect_semantics", "half-open [left, top, right, bottom)"},
          {"source_extent_px", {
            {"width", region.source_width},
            {"height", region.source_height},
          }},
          {"capture_rect_px", {
            {"left", region.left},
            {"top", region.top},
            {"right", region.right},
            {"bottom", region.bottom},
          }},
        }},
        {"identity", {
          {"hwnd", hwnd.str()},
          {"process_id", region.process_id},
          {"document_id", region.document_id},
          {"video_id", region.video_id},
          {"generation", region.generation},
        }},
        {"freshness", {
          {"latest_observation_age_ms_at_capture", region.latest_observation_age_ms_at_capture},
          {"maximum_observation_age_ms", region.maximum_observation_age_ms},
          {"geometry_continuity_ms_at_capture", region.geometry_continuity_ms_at_capture},
          {"source_content_age_ms_at_capture", region.source_content_age_ms_at_capture},
          {"fresh", true},
          {"causal_geometry", true},
        }},
      };
    }

    bool scalar_tensor_snapshot_matches(
      const texture_snapshot &snapshot,
      const std::uint32_t width,
      const std::uint32_t height
    ) noexcept {
      return snapshot.desc.Width == width && snapshot.desc.Height == height &&
             snapshot.desc.Format == DXGI_FORMAT_R32_FLOAT;
    }

    bool bgra_mask_snapshot_matches(
      const texture_snapshot &snapshot,
      const std::uint32_t width,
      const std::uint32_t height
    ) noexcept {
      return snapshot.desc.Width == width && snapshot.desc.Height == height &&
             (snapshot.desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
              snapshot.desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    }

    nlohmann::json source_rect_document(
      const std::uint32_t left,
      const std::uint32_t top,
      const std::uint32_t right,
      const std::uint32_t bottom
    ) {
      return {
        {"left", left},
        {"top", top},
        {"right", right},
        {"bottom", bottom},
      };
    }

    float video_region_vertical_slope_source_u_per_source_v(
      const models::depth_input_region_t &region
    ) {
      const float source_width = static_cast<float>(region.source_width);
      const float source_height = static_cast<float>(region.source_height);
      const float roi_left = static_cast<float>(region.left) / source_width;
      const float roi_top = static_cast<float>(region.top) / source_height;
      const float roi_right = static_cast<float>(region.right) / source_width;
      const float roi_bottom = static_cast<float>(region.bottom) / source_height;
      const float roi_width = roi_right - roi_left;
      const float roi_height = roi_bottom - roi_top;
      const float source_height_in_source_u =
        source_height / std::max(source_width, 1.0f);
      const float roi_pixel_aspect =
        (roi_width * source_width) /
        std::max(roi_height * source_height, 1.0e-6f);
      const float vertical_slope =
        models::depth_coordinate_v2::max_vertical_shear * roi_pixel_aspect *
        (static_cast<float>(region.tensor_content.height()) /
         std::max(static_cast<float>(region.tensor_content.width()), 1.0f));
      return vertical_slope * source_height_in_source_u;
    }

    nlohmann::json depth_input_region_document(const frame &completed) {
      const auto &region = completed.depth_input_region;
      const bool roi = region.is_video_region();
      nlohmann::json authorization = nullptr;
      if (roi) {
        const auto &provenance = *completed.window_region;
        std::ostringstream hwnd;
        hwnd << "0x" << std::hex << std::uppercase << provenance.hwnd;
        authorization = {
          {"authority_kind", window_region_authority_kind_name(provenance.authority_kind)},
          {"observer_generation", provenance.generation},
          {"hwnd", hwnd.str()},
          {"process_id", provenance.process_id},
          {"document_id", provenance.document_id},
          {"video_id", provenance.video_id},
        };
      }
      const nlohmann::json semantic_rect = roi ?
        source_rect_document(
          static_cast<std::uint32_t>(completed.window_region->left),
          static_cast<std::uint32_t>(completed.window_region->top),
          static_cast<std::uint32_t>(completed.window_region->right),
          static_cast<std::uint32_t>(completed.window_region->bottom)
        ) :
        nlohmann::json(nullptr);
      const nlohmann::json outside = roi ?
        nlohmann::json {
          {"construction", "signed soft-threshold collar"},
          {"horizontal_slope_source_u_per_source_u",
           models::depth_coordinate_v2::max_horizontal_slope},
          {"vertical_slope_source_u_per_source_v",
           video_region_vertical_slope_source_u_per_source_v(region)},
          {"beyond_collar", "exact zero parallax"},
        } :
        nlohmann::json(nullptr);
      // Match the actual b2/HLSL path bit-for-bit in operation order. The live shader subtracts
      // two normalized float edges; serializing integer-width/source-width as a double would
      // describe a subtly different embedding for most nonzero-left rectangles.
      const float field_to_source_scale = roi ?
        static_cast<float>(region.right) / static_cast<float>(region.source_width) -
          static_cast<float>(region.left) / static_cast<float>(region.source_width) :
        1.0f;
      return {
        {"schema", 4},
        {"capture", "same matched source/color/model/depth/render frame as the parent Dump 3D package"},
        {"role", "authoritative analysis-domain placement and live-render embedding contract"},
        {"matched_frame_id", completed.matched_frame_id},
        {"mode", roi ? "window-region" : "full-source"},
        {"authorization", authorization},
        {"coordinate_space", {
          {"name", "matched-source-pixels"},
          {"rect_semantics", "half-open [left, top, right, bottom)"},
          {"source_extent_px", {
            {"width", region.source_width},
            {"height", region.source_height},
          }},
          {"semantic_rect_px", semantic_rect},
          {"inference_rect_px", source_rect_document(
            region.left,
            region.top,
            region.right,
            region.bottom
          )},
        }},
        {"analysis", {
          {"analysis_generation", region.analysis_generation},
          {"input_domain_reset", completed.input_domain_reset},
          {"tensor_extent_px", {
            {"width", completed.model_width},
            {"height", completed.model_height},
          }},
          {"tensor_content_rect_px", source_rect_document(
            region.tensor_content.left,
            region.tensor_content.top,
            region.tensor_content.right,
            region.tensor_content.bottom
          )},
          {"padded_area_fraction",
           roi ? completed.depth_video_plan->padded_area_fraction : 0.0f},
          {"fit_method", roi ?
            "centered-integer-contain-with-edge-replicated-excluded-padding" :
            "full-tensor"},
          {"crop_method", roi ?
            "direct retained-source rectangle sampling" : "full-source"},
          {"scene_analysis_domain", roi ?
            "inference-rectangle-only" : "full-source"},
        }},
        {"renderer", {
          {"final_parallax_units", roi ?
            "roi-local-source-u" : "full-source-u"},
          {"full_source_parallax_scale", field_to_source_scale},
          {"inside_inference_rect", "no taper"},
          {"outside", outside},
          {"source_sampling", "full matched source; never clamp to inference rectangle"},
          {"inverse_iterations", 11},
        }},
      };
    }

    std::string timestamp_string() {
      char text[32] = "unknown";
      const std::time_t now = std::time(nullptr);
      std::tm local {};
      if (localtime_s(&local, &now) == 0) {
        std::strftime(text, sizeof(text), "%Y%m%d_%H%M%S", &local);
      }
      return text;
    }

    struct output_paths {
      std::filesystem::path temporary;
      std::filesystem::path final;
    };

    bool make_output_paths(
      const std::filesystem::path &root,
      output_paths &paths,
      std::error_code &error
    ) {
      static std::atomic<std::uint64_t> sequence {0};
      const auto ticks = static_cast<std::uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count()
      );
      for (unsigned attempt = 0; attempt < 128u; ++attempt) {
        const std::uint64_t serial =
          sequence.fetch_add(1u, std::memory_order_relaxed);
        std::ostringstream suffix;
        suffix << timestamp_string() << '_' << GetCurrentProcessId() << '_'
               << std::hex << ticks << '_' << serial;
        paths.final = root / ("dump_" + suffix.str());
        paths.temporary = root / (".partial_" + suffix.str());
        error.clear();
        if (
          !std::filesystem::exists(paths.final, error) && !error &&
          std::filesystem::create_directory(paths.temporary, error) && !error
        ) {
          return true;
        }
        if (error) {
          return false;
        }
      }
      return false;
    }

  }  // namespace

  namespace detail {

    std::string gpu_trace_contract_json(
      const models::host_sbs_gpu_trace_provenance_t &provenance
    ) {
      return gpu_trace_contract_document(provenance).dump();
    }

    std::string gpu_trace_decoded_json(
      const std::vector<std::uint8_t> &ring,
      const frame &completed
    ) {
      return gpu_trace_decoded_document(ring, completed).dump();
    }

  }  // namespace detail

  namespace detail {

    namespace {

      // What the stages of one publication share. The first part is fixed by the captured job;
      // the second is filled by the stages in the order they run.
      struct publish_context {
        const captured_dump_job &job;
        const nlohmann::json &composite_runtime_provenance;
        output_paths &paths;
        std::error_code &error;

        const frame &completed = job.completed;
        const bool video_region = completed.depth_input_region.is_video_region();
        const config::video_t::sbs_t &cfg = job.cfg;
        const models::depth_coordinate_v2::model_preprocess_contract_t &capture_preprocess = *job.preprocess;
        const bool hdr =
          completed.color_space == models::input_color_space::scrgb_hdr;
        const bool by_button = job.by_button;
        const bool by_file = job.by_file;
        const models::raw_model_provenance_t &model_identity = *completed.raw_model_provenance;
        const normalization_state &normalization = job.normalization;
        const bool depth_health_state_available =
          job.depth_health_state_available;
        const texture_snapshot &source = job.source;
        const texture_snapshot &depth_input_source = completed.depth_input_region.is_video_region() ?
                                                       job.depth_input_source :
                                                       job.source;
        const texture_snapshot &sbs = job.sbs;
        // The text protection's records are captured together or not at all.
        const bool text_active = !job.text_identity.empty();
        const std::array<std::pair<const char *, const std::vector<std::uint8_t> *>, 2u> subtitle_artifacts {{
          {"text_identity.u32", &job.text_identity},
          {"text_band.rgba16f", &job.text_band.bytes},
        }};
        const texture_snapshot &v2_coordinate = job.v2_coordinate;
        const texture_snapshot &v2_candidate = job.v2_candidate;
        const texture_snapshot &v2_vertical = job.v2_vertical;
        const texture_snapshot &v2_vertical_conditioned = job.v2_vertical_conditioned;
        const texture_snapshot &v2_final = job.v2_final;
        // Mapping and boundary attribution form one diagnostic transaction. A partial optional
        // pass is omitted rather than publishing evidence that the current reader cannot join.
        const bool warp_map_available =
          job.warp_map_available && job.warp_mask_available;
        const bool warp_mask_available = warp_map_available;
        const texture_snapshot &warp_map = job.warp_map;
        const texture_snapshot &warp_mask = job.warp_mask;
        const std::uint32_t eye_width = sbs.desc.Width / 2u;
        const std::uint32_t eye_height = sbs.desc.Height;
        const float source_aspect =
          static_cast<float>(source.desc.Width) /
          static_cast<float>(source.desc.Height);
        const float eye_aspect =
          static_cast<float>(eye_width) / static_cast<float>(eye_height);
        const float content_scale_x =
          eye_aspect > source_aspect ? source_aspect / eye_aspect : 1.0f;
        const float content_scale_y =
          eye_aspect < source_aspect ? eye_aspect / source_aspect : 1.0f;
        const std::string color_mode =
          completed.color_space == models::input_color_space::scrgb_hdr  ? "scrgb_hdr" :
          completed.color_space == models::input_color_space::linear_sdr ? "linear_sdr" :
                                                                           "srgb";
        const std::string color_preview_transform =
          completed.color_space == models::input_color_space::scrgb_hdr ?
            "luminance-preserving diagnostic tone map then sRGB OETF" :
          completed.color_space == models::input_color_space::linear_sdr ?
            "sRGB OETF" :
            "none; values are already sRGB code values";
        const std::string trigger_source =
          by_button && by_file ? "button+file" : by_button ? "button" :
                                                             "file";

        nlohmann::json subtitle_conditioning;
        std::array<std::string, 2u> subtitle_sha256 {};
        raw_depth_dump_stats raw_stats;
        nlohmann::json adaptive = nullptr;
        bool adaptive_available = false;
        gpu_trace_publication_t gpu_trace;
        std::string raw_depth_sha256;
        std::string model_input_sha256;
        std::string model_input_shape_sha256;
        std::string depth_input_region_sha256;
        std::string subtitle_conditioning_sha256;
        bool subtitle_hashes_complete = true;
        nlohmann::json v2_summary = nullptr;
        warp_map_dump_stats warp_map_stats;
        std::string warp_map_sha256;
        std::string warp_mask_sha256;
        bool window_region_available = false;
        std::string window_region_sha256;
        std::string v2_coordinate_sha256;
        std::string v2_candidate_sha256;
        std::string v2_vertical_majorant_sha256;
        std::string v2_vertical_conditioned_sha256;
        std::string v2_final_sha256;
        std::string v2_state_sha256;
        std::string v2_frame_stats_sha256;
        nlohmann::json artifacts;
      };

      // Runs the stages defined below publish_captured_dump() in the order the package is
      // written. False means the temporary folder is incomplete and must be removed.
      bool write_and_publish_package(publish_context &ctx);

    }  // namespace

  dump_publish_result publish_captured_dump(const captured_dump_job &job) {
    dump_publish_result result;
    const auto &completed = job.completed;
    const bool by_file = job.by_file;
    nlohmann::json composite_runtime_provenance = nullptr;
    if (completed.composite_depth_runtime_provenance) {
      const auto &runtime = *completed.composite_depth_runtime_provenance;
      composite_runtime_provenance = {
        {"schema", models::prod_zipdepth_convex2x::contract_schema},
        {"runtime", "dav2_zipdepth_convex2x_composite"},
        {"model", runtime.model},
        {"onnx_sha256", runtime.onnx_sha256},
        {"embedded_dav2_onnx_sha256", runtime.embedded_dav2_onnx_sha256},
        {"zipdepth_checkpoint_sha256", runtime.zipdepth_checkpoint_sha256},
        {"guidance_preprocess_source_closure_sha256",
         runtime.guidance_preprocess_source_closure_sha256},
        {"engine_recipe", runtime.engine_recipe},
        {"engine_artifact", runtime.engine_artifact},
        {"active_engine_manifest", runtime.active_engine_manifest},
      };
    }

    const std::filesystem::path &trigger = job.trigger;
    std::error_code error;
    output_paths paths;
    try {
      if (
        !std::filesystem::create_directories(job.root, error) && error
      ) {
        BOOST_LOG(warning) << "SBS debug dump: cannot create root "sv
                           << job.root.string() << ": " << error.message();
        result.error = error.message();
        return result;
      }
      if (!make_output_paths(job.root, paths, error)) {
        BOOST_LOG(warning) << "SBS debug dump: cannot reserve a unique output folder in "sv
                           << job.root.string()
                           << (error ? ": " + error.message() : "."s);
        result.error = error ? error.message() : "cannot reserve output folder";
        return result;
      }

      publish_context ctx {job, composite_runtime_provenance, paths, error};
      if (!write_and_publish_package(ctx)) {
        error.clear();
        std::filesystem::remove_all(paths.temporary, error);
        BOOST_LOG(warning)
          << "SBS debug dump failed; request retained for a rate-limited retry."sv;
        result.error = "artifact publication failed";
        return result;
      }
    } catch (const std::exception &exception) {
      try {
        if (!paths.temporary.empty()) {
          std::error_code cleanup_error;
          std::filesystem::remove_all(paths.temporary, cleanup_error);
        }
      } catch (...) {
      }
      try {
        BOOST_LOG(warning)
          << "SBS debug dump transaction threw; partial output removed and request retained: "
          << exception.what();
      } catch (...) {
      }
      result.error = exception.what();
      return result;
    } catch (...) {
      try {
        if (!paths.temporary.empty()) {
          std::error_code cleanup_error;
          std::filesystem::remove_all(paths.temporary, cleanup_error);
        }
      } catch (...) {
      }
      try {
        BOOST_LOG(warning)
          << "SBS debug dump transaction threw an unknown exception; partial output removed and request retained."sv;
      } catch (...) {
      }
      result.error = "unknown publication exception";
      return result;
    }

    if (by_file) {
      try {
        error.clear();
        std::filesystem::remove(trigger, error);
      } catch (...) {
        error = std::make_error_code(std::errc::not_enough_memory);
      }
      if (error) {
        result.trigger_remove_failed = true;
        try {
          BOOST_LOG(warning)
            << "SBS debug dump: could not remove dump.trigger; file polling disabled for this session: "
            << error.message();
        } catch (...) {
        }
      }
    }
    try {
      BOOST_LOG(info) << "SBS debug dump written to "sv << paths.final.string()
                      << " (model "sv << completed.depth_model << ", frame "
                      << completed.matched_frame_id << ')';
    } catch (...) {
    }
    result.success = true;
    result.published_path = paths.final;
    return result;
  }

    namespace {

      // What protects text in this frame, as subtitle_conditioning.json and the manifest say it.
      void describe_subtitle_conditioning(publish_context &ctx) {
        // The rows of the analysed picture the matte and the band cover: the mask network's
        // whole picture, or the rows of a mask the host was given (a text game's own text).
        nlohmann::json mask_rows = nullptr;
        bool mask_given = false;
        if (const auto rows = text_mask_rows(ctx.completed); ctx.text_active && rows) {
          mask_rows = {{"top", rows->top}, {"count", rows->count}, {"given", rows->given}};
          mask_given = rows->given;
        }
        ctx.subtitle_conditioning = ctx.text_active ?
          nlohmann::json {
            {"mode", "text-groups-v1"},
            {"protection", "per-group-p05-p95-on-final-parallax"},
            {"mask_rows", mask_rows},
            {"mask", mask_given ? subtitle_given_mask_contract_json() :
                                  subtitle_mask_contract_json(*ctx.completed.parallax_v2_shader_provenance, ctx.completed.text_mask_width, ctx.completed.text_mask_height)},
            {"artifacts", {
              {"identity", "text_identity.u32"},
              {"band", "text_band.rgba16f"},
              {"scene_field", "v2_final_parallax.f32"},
            }},
          } :
          nlohmann::json {
            {"mode", "none"},
            {"protection", nullptr},
            {"mask_rows", nullptr},
            {"mask", nullptr},
            {"artifacts", nlohmann::json::object()},
          };
        describe_game_layers(ctx.job, ctx.subtitle_conditioning);
      }

      // Nothing is written for a capture whose textures disagree with its authenticated extents.
      bool validate_captured_set(publish_context &ctx) {
        const auto region_error = depth_input_region_error(ctx.completed);
        if (!region_error.empty()) {
          BOOST_LOG(warning) << "SBS debug dump: depth input region rejected: "sv
                             << region_error << '.';
          return false;
        }
        if (
          ctx.source.desc.Width != ctx.completed.depth_input_region.source_width ||
          ctx.source.desc.Height != ctx.completed.depth_input_region.source_height ||
          ctx.depth_input_source.desc.Width != ctx.completed.depth_input_region.width() ||
          ctx.depth_input_source.desc.Height != ctx.completed.depth_input_region.height() ||
          ctx.depth_input_source.desc.Format != ctx.source.desc.Format
        ) {
          BOOST_LOG(warning)
            << "SBS debug dump: full-source or analysis-source texture extent/format does "sv
               "not match the authenticated depth input region."sv;
          return false;
        }
        const auto tensor_width = static_cast<std::uint32_t>(ctx.completed.field_width);
        const auto tensor_height = static_cast<std::uint32_t>(ctx.completed.field_height);
        if (
          !scalar_tensor_snapshot_matches(
            ctx.job.v2_coordinate,
            tensor_width,
            tensor_height
          ) ||
          !scalar_tensor_snapshot_matches(
            ctx.job.v2_candidate,
            tensor_width,
            tensor_height
          ) ||
          !scalar_tensor_snapshot_matches(
            ctx.job.v2_vertical,
            tensor_width,
            tensor_height
          ) ||
          !scalar_tensor_snapshot_matches(
            ctx.job.v2_vertical_conditioned,
            tensor_width,
            tensor_height
          ) ||
          !scalar_tensor_snapshot_matches(ctx.job.v2_final, tensor_width, tensor_height)
        ) {
          BOOST_LOG(warning)
            << "SBS debug dump: a completed parallax-v2 tensor texture does not match "sv
               "the authenticated model extent/R32_FLOAT contract."sv;
          return false;
        }
        return true;
      }

      // The text protection's records and the exact source they were rendered from.
      bool write_text_protection_records(publish_context &ctx) {
        if (ctx.text_active) {
          if (!detail::subtitle_band_layout_is_authenticated(
                ctx.job.text_band.desc.Format, ctx.job.text_band.desc.Width, ctx.job.text_band.desc.Height,
                ctx.job.text_band.row_bytes, ctx.job.text_band.bytes.size(), ctx.completed) ||
              !detail::text_identity_matches_completion(
                ctx.job.text_identity, ctx.job.v2_state, ctx.completed)) {
            BOOST_LOG(warning)
              << "SBS debug dump: the text protection's records do not agree with the completed observation."sv;
            return false;
          }
          bool written = true;
          for (const auto &[name, bytes] : ctx.subtitle_artifacts) {
            written = written && write_bytes(ctx.paths.temporary / name, bytes->data(), bytes->size());
          }
          written = written &&
            write_bytes(ctx.paths.temporary / "render_source.bin", ctx.source.bytes.data(), ctx.source.bytes.size());
          if (!written) return false;
        }
        return true;
      }

      // The previews, the region and subtitle documents, and the model's exact input and output.
      bool write_source_and_model_artifacts(publish_context &ctx) {
        if (ctx.sbs.desc.Width < 2u || (ctx.sbs.desc.Width & 1u) != 0u) {
          BOOST_LOG(warning)
            << "SBS debug dump: packed output width is not an even two-eye extent."sv;
          return false;
        }
        if (
          !write_color_preview(
            ctx.paths.temporary / "source.png",
            ctx.source,
            ctx.completed.color_space
          ) ||
          !write_color_preview(
            ctx.paths.temporary / "depth_input_source.png",
            ctx.depth_input_source,
            ctx.completed.color_space
          ) ||
          !write_json(
            ctx.paths.temporary / "depth_input_region.json",
            depth_input_region_document(ctx.completed)
          ) ||
          !write_json(
            ctx.paths.temporary / "subtitle_conditioning.json",
            ctx.subtitle_conditioning
          ) ||
          !dump_model_input(
            ctx.job.model_input,
            ctx.completed.model_width,
            ctx.completed.model_height,
            ctx.paths.temporary,
            ctx.capture_preprocess
          )
        ) {
          return false;
        }
        if (
          !dump_raw_depth(
            ctx.job.raw_depth,
            ctx.completed.raw_width,
            ctx.completed.raw_height,
            ctx.paths.temporary,
            ctx.raw_stats
          ) ||
          !write_color_preview(
            ctx.paths.temporary / "sbs.png",
            ctx.sbs,
            ctx.completed.color_space
          )
        ) {
          return false;
        }
        return true;
      }

      // Depth-health state and the GPU trace are optional; neither can fail the package.
      void write_optional_diagnostics(publish_context &ctx) {
        if (ctx.depth_health_state_available) {
          try {
            ctx.adaptive_available = dump_adaptive_state(
              ctx.job.adaptive_state,
              ctx.normalization,
              ctx.completed,
              ctx.paths.temporary,
              ctx.adaptive
            );
          } catch (...) {
            // Depth-health state evidence is optional and has no live V2 geometry authority.
          }
        }
        // The completion ring is optional diagnostic evidence. Missing resources, a torn ring,
        // provenance mismatch, or publication failure omits only these three files; it must never
        // reject the authenticated core Dump 3D package.
        ctx.gpu_trace = publish_gpu_trace_artifacts(
          ctx.job, ctx.paths.temporary
        );
      }

      bool hash_model_artifacts(publish_context &ctx) {
        // Bind provenance to the exact bytes that were successfully written into this
        // transaction directory. Hashing the files (rather than reconstructed vectors) also
        // covers byte order and the canonical JSON serialization of the input-shape contract.
        ctx.raw_depth_sha256 = models::file_sha256_hex(
          ctx.paths.temporary / "raw_depth.f32"
        );
        ctx.model_input_sha256 = models::file_sha256_hex(
          ctx.paths.temporary / "model_input.f32"
        );
        ctx.model_input_shape_sha256 = models::file_sha256_hex(
          ctx.paths.temporary / "model_input_shape.json"
        );
        ctx.depth_input_region_sha256 = models::file_sha256_hex(
          ctx.paths.temporary / "depth_input_region.json"
        );
        ctx.subtitle_conditioning_sha256 = models::file_sha256_hex(
          ctx.paths.temporary / "subtitle_conditioning.json"
        );
        if (ctx.text_active) {
          for (std::size_t index = 0u; index < ctx.subtitle_artifacts.size(); ++index) {
            ctx.subtitle_sha256[index] = models::file_sha256_hex(ctx.paths.temporary / ctx.subtitle_artifacts[index].first);
            ctx.subtitle_hashes_complete = ctx.subtitle_hashes_complete && !ctx.subtitle_sha256[index].empty();
          }
        }
        if (!ctx.subtitle_hashes_complete || ctx.raw_depth_sha256.empty() || ctx.model_input_sha256.empty() ||
            ctx.model_input_shape_sha256.empty() || ctx.depth_input_region_sha256.empty() ||
            ctx.subtitle_conditioning_sha256.empty()) {
          BOOST_LOG(warning)
            << "SBS debug dump: cannot hash the exact raw-model/domain artifacts; "sv
               "publication aborted."sv;
          return false;
        }
        return true;
      }

      // The five V2 geometry fields with their state and frame moments.
      bool write_v2_fields(publish_context &ctx) {
        if (
           !dump_v2_float_texture(
             ctx.v2_coordinate,
             ctx.paths.temporary,
             "v2_coordinate"
           ) ||
           !dump_v2_float_texture(
             ctx.v2_candidate,
             ctx.paths.temporary,
             "v2_candidate_parallax"
           ) ||
           !dump_v2_float_texture(
             ctx.v2_vertical,
             ctx.paths.temporary,
             "v2_vertical_majorant"
           ) ||
           !dump_v2_float_texture(
             ctx.v2_vertical_conditioned,
             ctx.paths.temporary,
             "v2_vertical_conditioned"
           ) ||
           !dump_v2_float_texture(
             ctx.v2_final,
             ctx.paths.temporary,
             "v2_final_parallax"
           ) ||
           !dump_parallax_v2_state(
             ctx.completed,
             ctx.job.v2_state,
             ctx.job.v2_frame_stats,
             ctx.paths.temporary,
             ctx.v2_summary
           )
        ) {
          return false;
        }
        return true;
      }

      // The dump-only inverse map and boundary mask; a window-region capture requires both.
      bool write_warp_evidence(publish_context &ctx) {
        if (
          (ctx.warp_map_available &&
           !scalar_tensor_snapshot_matches(
             ctx.warp_map,
             ctx.sbs.desc.Width,
             ctx.sbs.desc.Height
           )) ||
          (ctx.warp_mask_available &&
           !bgra_mask_snapshot_matches(
             ctx.warp_mask,
             ctx.sbs.desc.Width,
             ctx.sbs.desc.Height
           ))
        ) {
          BOOST_LOG(warning)
            << "SBS debug dump: dump-only map/mask resources do not match the packed "sv
               "output extent or format; publication aborted."sv;
          return false;
        }
        if (
          ctx.warp_map_available &&
          (!dump_warp_map(
             ctx.warp_map,
             ctx.source.desc.Width,
             ctx.source.desc.Height,
             ctx.paths.temporary,
             ctx.warp_map_stats
           ))
        ) {
          return false;
        }
        if (
          ctx.warp_mask_available &&
          (!write_color_preview(
             ctx.paths.temporary / "warp_mask.png",
             ctx.warp_mask,
             models::input_color_space::srgb
           ))
        ) {
          return false;
        }
        ctx.warp_map_sha256 = ctx.warp_map_available ?
          models::file_sha256_hex(ctx.paths.temporary / "warp_map.f32") : std::string {};
        ctx.warp_mask_sha256 = ctx.warp_mask_available ?
          models::file_sha256_hex(ctx.paths.temporary / "warp_mask.png") : std::string {};
        if (ctx.completed.depth_input_region.is_video_region()) {
          if (!ctx.warp_map_available || !ctx.warp_mask_available) {
            BOOST_LOG(warning)
              << "SBS debug dump: ROI publication requires a full-source inverse map and "sv
                 "boundary mask; publication aborted."sv;
            return false;
          }
          if (ctx.warp_map_sha256.empty() || ctx.warp_mask_sha256.empty()) {
            BOOST_LOG(warning)
              << "SBS debug dump: ROI inverse-map evidence could not be hashed; "sv
                 "publication aborted."sv;
            return false;
          }
        } else if ((ctx.warp_map_available && ctx.warp_map_sha256.empty()) ||
                   (ctx.warp_mask_available && ctx.warp_mask_sha256.empty())) {
          BOOST_LOG(warning)
            << "SBS debug dump: optional inverse-map evidence could not be hashed; "sv
               "publication aborted."sv;
          return false;
        }
        return true;
      }

      // Window-region provenance is optional for a full-source capture and required for a region.
      bool write_window_region(publish_context &ctx) {
        if (
          ctx.sbs.desc.Width < 2u || (ctx.sbs.desc.Width & 1u) != 0u ||
          ctx.source.desc.Width == 0u || ctx.source.desc.Height == 0u ||
          ctx.sbs.desc.Height == 0u
        ) {
          return false;
        }
        if (ctx.completed.window_region) {
          const auto validation = validate_window_region(
            *ctx.completed.window_region,
            ctx.completed.matched_frame_id,
            ctx.source.desc.Width,
            ctx.source.desc.Height
          );
          if (validation == window_region_error::none) {
            ctx.window_region_available = write_json(
              ctx.paths.temporary / "window_region.json",
              window_region_document(*ctx.completed.window_region)
            );
            if (!ctx.window_region_available) {
              BOOST_LOG(warning)
                << "SBS debug dump: optional matched-frame window-region provenance could not be written; continuing without it."sv;
            } else if (ctx.completed.depth_input_region.is_video_region()) {
              ctx.window_region_sha256 = models::file_sha256_hex(
                ctx.paths.temporary / "window_region.json"
              );
            }
          } else {
            BOOST_LOG(warning)
              << "SBS debug dump: optional window-region provenance rejected ("sv
              << window_region_error_name(validation)
              << "); continuing without it."sv;
          }
        }
        if (
          ctx.completed.depth_input_region.is_video_region() &&
          (!ctx.window_region_available || ctx.window_region_sha256.empty())
        ) {
          BOOST_LOG(warning)
            << "SBS debug dump: ROI publication requires exact matched-frame window-region "sv
               "provenance; publication aborted."sv;
          return false;
        }
        return true;
      }

      bool hash_v2_fields(publish_context &ctx) {
        // Bind every V2 geometry field to the exact bytes written into this transaction
        // directory. Metadata-only descriptors let a truncated or internally inconsistent
        // geometry dump validate cleanly, which silently poisons every downstream offline
        // investigation that trusts validated dumps.
        ctx.v2_coordinate_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_coordinate.f32");
        ctx.v2_candidate_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_candidate_parallax.f32");
        ctx.v2_vertical_majorant_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_vertical_majorant.f32");
        ctx.v2_vertical_conditioned_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_vertical_conditioned.f32");
        ctx.v2_final_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_final_parallax.f32");
        ctx.v2_state_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_state.json");
        ctx.v2_frame_stats_sha256 =
          models::file_sha256_hex(ctx.paths.temporary / "v2_frame_stats.json");
        if (ctx.v2_coordinate_sha256.empty() ||
            ctx.v2_candidate_sha256.empty() ||
            ctx.v2_vertical_majorant_sha256.empty() ||
            ctx.v2_vertical_conditioned_sha256.empty() || ctx.v2_final_sha256.empty() ||
            ctx.v2_state_sha256.empty() || ctx.v2_frame_stats_sha256.empty()) {
          BOOST_LOG(warning)
            << "SBS debug dump: failed to hash a written V2 geometry field; dump rejected."sv;
          return false;
        }
        return true;
      }

      // The manifest's artifact list: the draw evidence, the source and the text records.
      bool describe_source_artifacts(publish_context &ctx) {
        ctx.artifacts = nlohmann::json::object();
        write_actual_draw_evidence(ctx.job, ctx.paths.temporary, ctx.artifacts);
        ctx.artifacts["source.png"] = artifact_description(
          true,
          true,
          "captured color supplied to Host SBS",
          "Preview decoded according to the matched frame's declared transfer: direct sRGB, linear-SDR OETF, or HDR tone map plus OETF."
        );
        ctx.artifacts["depth_input_source.png"] = artifact_description(
          true,
          false,
          "model-depth input source preview",
          "Spatially exact full-source preview or post-completion reconstruction of the logical ROI source. Live ROI preprocessing samples the retained full matched texture directly; this transfer-aware PNG is diagnostic only, while model_input.f32 is numeric authority."
        );
        ctx.artifacts["depth_input_region.json"] = hashed_artifact_description(
          true,
          true,
          "depth analysis input region",
          "Authoritative full-source placement, crop-local analysis domain, and live-render embedding for every model/depth/parallax artifact in this matched package.",
          ctx.depth_input_region_sha256
        );
        ctx.artifacts["subtitle_conditioning.json"] = hashed_artifact_description(
          true,
          true,
          "subtitle protection descriptor",
          "What protects text in this frame: none, or the text mask with the plane its pixels are held at.",
          ctx.subtitle_conditioning_sha256
        );
        if (ctx.text_active) {
          constexpr std::array<std::pair<const char *, const char *>, 2u> subtitle_stages {{
            {"text mask identity",
             "The 32 words that name the observation the text mask is of: frame, analysis generation, source, band, field, content and source time."},
            {"text band",
             "The band the mask was made from, at native size, as display colour; raw little-endian RGBA16F."},
          }};
          for (std::size_t index = 0u; index < ctx.subtitle_artifacts.size(); ++index) {
            auto descriptor = hashed_artifact_description(
              true, true, subtitle_stages[index].first, subtitle_stages[index].second,
              ctx.subtitle_sha256[index]);
            descriptor["byte_count"] = ctx.subtitle_artifacts[index].second->size();
            ctx.artifacts[ctx.subtitle_artifacts[index].first] = std::move(descriptor);
          }
          for (const auto &[name, stage] : std::array<std::pair<const char *, const char *>, 1u> {{
                 {"render_source.bin", "exact rendered native color source"},
               }}) {
            const auto digest = models::file_sha256_hex(ctx.paths.temporary / name);
            if (digest.empty()) { ctx.subtitle_hashes_complete = false; break; }
            auto descriptor = hashed_artifact_description(true, true, stage,
              "Exact immutable selected-map input; raw native pixels or versioned tuple metadata.", digest);
            descriptor["byte_count"] = std::filesystem::file_size(ctx.paths.temporary / name);
            ctx.artifacts[name] = std::move(descriptor);
          }
          if (!ctx.subtitle_hashes_complete) return false;
        }
        return true;
      }

      // The rest of the artifact list, in the order the manifest has always named it.
      void describe_derived_artifacts(publish_context &ctx) {
        ctx.artifacts["gpu_trace_ring.u32"] = ctx.gpu_trace.available ?
          hashed_artifact_description(
            true,
            false,
            "diagnostic GPU accepted-root completion history",
            "Raw little-endian 300-slot completion ring. This is diagnostic evidence only and has no rendering authority.",
            ctx.gpu_trace.raw_sha256
          ) :
          artifact_description(
            false,
            false,
            "diagnostic GPU accepted-root completion history",
            "Optional diagnostic ring was unavailable, untrusted, torn, or could not be published; the core dump remains complete."
          );
        ctx.artifacts["gpu_trace.json"] = ctx.gpu_trace.available ?
          hashed_artifact_description(
            true,
            false,
            "decoded diagnostic GPU history",
            "Chronological decoded records with raw transaction and SCT6 identity words plus authenticated device dispositions.",
            ctx.gpu_trace.decoded_sha256
          ) :
          artifact_description(
            false,
            false,
            "decoded diagnostic GPU history",
            "Optional decoded trace is absent with the raw diagnostic ring."
          );
        ctx.artifacts["gpu_trace_contract.json"] = ctx.gpu_trace.available ?
          hashed_artifact_description(
            true,
            false,
            "diagnostic GPU trace wire contract",
            "Exact ring offsets, receipt ABI, enum values, embedded state schemas, and authenticated shader source closure.",
            ctx.gpu_trace.contract_sha256
          ) :
          artifact_description(
            false,
            false,
            "diagnostic GPU trace wire contract",
            "Optional trace contract is absent with the raw diagnostic ring."
          );
        ctx.artifacts["model_input.f32"] = hashed_artifact_description(
          true,
          true,
          "exact neural-network input",
          "Float32-le NCHW tensor after preprocessing and ImageNet normalization.",
          ctx.model_input_sha256
        );
        ctx.artifacts["model_input_shape.json"] = hashed_artifact_description(
          true,
          true,
          "model-input contract",
          "Calibrated preprocess dimensions, layout, channels, normalization, and producer stage.",
          ctx.model_input_shape_sha256
        );
        ctx.artifacts["raw_depth.f32"] = hashed_artifact_description(
          true,
          true,
          "exact model output",
          "Float32-le raw depth before normalization or temporal processing.",
          ctx.raw_depth_sha256
        );
        ctx.artifacts["adaptive_state.json"] = artifact_description(
          ctx.adaptive_available,
          false,
          "depth-health comparison state",
          ctx.adaptive_available ?
            "Comparison-only depth-health counters and normalization state; no live V2 geometry authority." :
            "Unavailable; depth-health evidence never gates an authenticated live V2 dump."
        );
        ctx.artifacts["window_region.json"] = ctx.video_region ?
          hashed_artifact_description(
            true,
            true,
            "matched-frame window region provenance",
            "Validated semantic rectangle, authority kind, stable identity, freshness, and causal provenance from which the authoritative ROI input region was planned; not renderer authority by itself.",
            ctx.window_region_sha256
          ) :
          artifact_description(
            ctx.window_region_available,
            false,
            "matched-frame window region provenance",
            "Validated half-open capture rectangle, source extent, authority kind, identity, and freshness; provenance only and never independent renderer authority."
          );
        ctx.artifacts["v2_coordinate.f32"] = hashed_artifact_description(
          true,
          true,
          "parallax-v2 canonical coordinate diagnostic",
          "Exact float32-le unbounded canonical coordinate u; diagnostic only and never used by the live renderer.",
          ctx.v2_coordinate_sha256
        );
        ctx.artifacts["v2_candidate_parallax.f32"] = hashed_artifact_description(
          true,
          true,
          "parallax-v2 pre-limiter candidate displacement",
          ctx.video_region ?
            "Exact immutable signed one-eye ROI-local source-U before the spatial limiter; geometry evidence only and never renderer authority without depth_input_region embedding." :
            "Exact immutable signed one-eye full-source-U before the spatial limiter; geometry evidence only, never live render authority.",
          ctx.v2_candidate_sha256
        );
        ctx.artifacts["v2_vertical_majorant.f32"] = hashed_artifact_description(
          true,
          false,
          "parallax-v2 vertical shear-limiter intermediate",
          ctx.video_region ?
            "Exact signed one-eye ROI-local source-U for the least column-wise upper envelope v+ >= candidate with |dv+/dy| <= max_vertical_shear/content_width; crop-local diagnostic evidence only." :
            "Exact signed one-eye full-source-U for the least column-wise upper envelope v+ >= candidate with |dv+/dy| <= max_vertical_shear/content_width; diagnostic evidence only.",
          ctx.v2_vertical_majorant_sha256
        );
        ctx.artifacts["v2_vertical_conditioned.f32"] = hashed_artifact_description(
          true,
          false,
          "parallax-v2 orientation-selective vertical conditioner",
          ctx.video_region ?
            "Exact signed one-eye ROI-local source-U after the fixed 75/25 share of the column upper/lower envelopes; may raise or lower the crop-local candidate while preserving the vertical shear bound." :
            "Exact signed one-eye full-source-U after the fixed 75/25 share of the column upper/lower envelopes; may raise or lower candidate while preserving the vertical shear bound.",
          ctx.v2_vertical_conditioned_sha256
        );
        ctx.artifacts["v2_final_parallax.f32"] = hashed_artifact_description(
          true,
          true,
          "parallax-v2 final displacement field of the scene",
          ctx.video_region ?
            "Exact one-eye ROI-local source-U field after the limiter. Live renderer authority is this field together with depth_input_region embedding. Text is not in it." :
            "Exact one-eye full-source-U field after the limiter; the live V2 render position authority. Text is not in it.",
          ctx.v2_final_sha256
        );
        ctx.artifacts["v2_state.json"] = hashed_artifact_description(
          true,
          true,
          "parallax-v2 shot calibration and attenuation state",
          "Independent typed state bound to the exact coordinate contract tag.",
          ctx.v2_state_sha256
        );
        ctx.artifacts["v2_frame_stats.json"] = hashed_artifact_description(
          true,
          true,
          "parallax-v2 current-frame moments",
          "Independent mean/std/min/max state bound to the exact coordinate contract tag.",
          ctx.v2_frame_stats_sha256
        );
        ctx.artifacts["warp_map.f32"] = ctx.warp_map_available ?
          hashed_artifact_description(
            true,
            ctx.video_region,
            ctx.video_region ? "exact full-source inverse-warp mapping" :
                           "exact inverse-warp mapping",
            ctx.video_region ?
              "Raw normalized full-source U selected by production Reproject after crop-local field embedding and the outside-only zero-plane collar." :
              "Raw normalized source-U selected by the production Reproject function.",
            ctx.warp_map_sha256
          ) :
          artifact_description(
            false,
            false,
            "exact inverse-warp mapping",
            "Unavailable because the matching dump-only mapping pass could not be created."
          );
        ctx.artifacts["warp_mask.png"] = ctx.warp_mask_available ?
          hashed_artifact_description(
            true,
            ctx.video_region,
            "V2 boundary-extrapolation mask",
            "Red marks inverse samples outside the finite source interval that the live renderer clamps to the nearest boundary column; V2 has no internal owner selection or synthetic fill.",
            ctx.warp_mask_sha256
          ) :
          artifact_description(
            false,
            false,
            "V2 boundary-extrapolation mask",
            "Unavailable because the matching dump-only mask pass could not be created."
          );
        ctx.artifacts["sbs.png"] = artifact_description(
          true,
          true,
          "packed Host-SBS output",
          "Final packed stereo preview using the same matched-frame transfer handling as source.png."
        );
        ctx.artifacts["meta.txt"] = artifact_description(
          true,
          true,
          "human-readable summary",
          "Compact compatibility summary; dump_manifest.json is authoritative."
        );
        ctx.artifacts["dump_manifest.json"] = artifact_description(
          true,
          true,
          "package contract",
          "Authoritative dimensions, formats, settings, stage descriptions, and availability."
        );
      }

      nlohmann::json dimensions_document(const publish_context &ctx) {
        nlohmann::json dimensions {
          {"source", texture_description(ctx.source)},
          {"analysis_source", texture_description(ctx.depth_input_source)},
          {"model_input", {
                            {"width", ctx.completed.model_width},
                            {"height", ctx.completed.model_height},
                            {"channels", 3},
                            {"layout", "NCHW"},
                            {"dtype", "float32-le"},
                          }},
          {"raw_depth", {
                          {"width", ctx.completed.raw_width},
                          {"height", ctx.completed.raw_height},
                          {"format", "float32-le structured buffer"},
                        }},
          {"normalized_depth", nullptr},
          {"packed_sbs", texture_description(ctx.sbs)},
          {"eye", {
                    {"width", ctx.eye_width},
                    {"height", ctx.eye_height},
                  }},
          {"content_fit", {
                            {"scale_x", ctx.content_scale_x},
                            {"scale_y", ctx.content_scale_y},
                          }},
        };
        if (ctx.warp_map_available) {
          dimensions["warp_map"] = texture_description(ctx.warp_map);
        } else {
          dimensions["warp_map"] = nullptr;
        }
        if (ctx.warp_mask_available) {
          dimensions["warp_mask"] = texture_description(ctx.warp_mask);
        } else {
          dimensions["warp_mask"] = nullptr;
        }
        dimensions["v2_coordinate"] = texture_description(ctx.v2_coordinate);
        dimensions["v2_candidate_parallax"] =
          texture_description(ctx.v2_candidate);
        dimensions["v2_vertical_majorant"] =
          texture_description(ctx.v2_vertical);
        dimensions["v2_vertical_conditioned"] =
          texture_description(ctx.v2_vertical_conditioned);
        if (ctx.text_active) {
          dimensions["render_source"] = texture_description(ctx.source);
          dimensions["text_band"] = texture_description(ctx.job.text_band);
          dimensions["text_identity"] = {
            {"word_count", text_identity_word_count},
            {"format", "uint32-le structured buffer"},
          };
        }
        dimensions["v2_final_parallax"] = texture_description(ctx.v2_final);
        return dimensions;
      }

      // Takes the artifact list and the V2 state summary out of the context.
      nlohmann::json manifest_document(publish_context &ctx) {
        nlohmann::json dimensions = dimensions_document(ctx);
        const nlohmann::json state_shader_source =
          parallax_v2_shader_identity_json(
            *ctx.completed.parallax_v2_shader_provenance
          );
        const nlohmann::json warp_map_contract = ctx.warp_map_available ?
          nlohmann::json {
            {"available", true},
            {"schema", 3},
            {"artifact", "warp_map.f32"},
            {"width", ctx.warp_map_stats.width},
            {"height", ctx.warp_map_stats.height},
            {"eye_width", ctx.warp_map_stats.eye_width},
            {"eye_height", ctx.warp_map_stats.eye_height},
            {"source_width", ctx.source.desc.Width},
            {"source_height", ctx.source.desc.Height},
            {"content_scale_x", ctx.warp_map_stats.content_scale_x},
            {"content_scale_y", ctx.warp_map_stats.content_scale_y},
            {"dtype", "float32-le"},
            {"layout", "row-major"},
            {"channels", {"raw_reproject_source_u_normalized"}},
            {"validity", {
              {"content", "derive from content_scale_x/content_scale_y and packed output coordinate"},
              {"inverse", ctx.video_region ?
                "pre-clamp U from crop-local ordinary Base inverse with depth_input_region embedding" :
                "pre-clamp U from ordinary Base inverse"},
              {"mask", "warp_mask.png red marks finite-source boundary extrapolation; V2 has no internal owner or synthetic-fill path"},
            }},
            {"live_sample_source_u_normalized", "clamp(raw_reproject_source_u_normalized, 0, 1)"},
            {"derived_inverse_displacement_output_eye_px", "(raw_reproject_source_u_normalized - aspect_fitted_unwarped_source_u) * content_scale_x * eye_width"},
            {"derived_signed_binocular_disparity_px", "invert both eye maps at common source-U samples; x_right - x_left"},
          } :
          nlohmann::json {
            {"available", false},
            {"schema", 3},
            {"artifact", nullptr},
          };
        auto selected_map = nlohmann::json::parse(models::depth_coordinate_v2::selected_map_contract_json);
        selected_map["render_enabled"] = ctx.completed.subtitle_render_enabled;
        nlohmann::json manifest {
          {"schema", 55},
          {"capture", "one matched, completed Host-SBS frame"},
          {"capture_status", "complete"},
          {"published_atomically", true},
          {"host_sbs_mode", "ai"},
          {"trigger", ctx.trigger_source},
          {"matched_frame_id", ctx.completed.matched_frame_id},
          {"matched_observation_timestamp_us", ctx.completed.matched_observation_timestamp_us},
          {"depth_model", ctx.completed.depth_model},
          {"composite_runtime_provenance", ctx.composite_runtime_provenance},
          {"color_mode", ctx.color_mode},
          {"color_preview_transform", ctx.color_preview_transform},
          {"hdr_preview", ctx.hdr ? ctx.color_preview_transform : "not applied"},
          {"cuda_graph_active", ctx.completed.cuda_graph_active},
          {"float_previews", {
            {"packaged", false},
            {"generator", "tools/sbsbench/generate_dump_previews.py"},
            {"normalization", "finite p2-p98 computed on demand"},
          }},
          {"renderer", {
                         {"authority", ctx.video_region ?
                           "authenticated ordinary Base inverse with depth-input-region embedding" :
                           "authenticated-ordinary-base-inverse"},
                         {"parallax_v2_render_requested", true},
                         {"parallax_v2_render_selected", true},
                         {"mapping_artifacts_match_selected_renderer", ctx.warp_map_available && ctx.warp_mask_available},
                         {"actual_draw_renderer", {
                           {"schema", 2u},
                           {"kind", "ordinary-base-v1"},
                           {"source_closure_sha256", ""},
                           {"mapping_role", "authenticated Base inverse diagnostic"},
                           {"evidence_artifact", "actual_draw_evidence.json"},
                         }},
                         {"parallax_v2_position_field", ctx.video_region ? "ordinary Base inverse + depth_input_region embedding" : "ordinary Base inverse"},
                         {"parallax_v2_coordinate_role", "v2_coordinate is diagnostic only; it has no renderer authority"},
                         {"parallax_v2_vertical_majorant_role", "least column-wise upper envelope v+ >= candidate with adjacent-row source-U change <= max_vertical_shear/content_width; diagnostic evidence only"},
                         {"parallax_v2_vertical_conditioned_role", "fixed 75/25 share of column upper/lower envelopes; may raise or lower candidate and feeds the row majorant"},
                         {"parallax_v2_conditioner_role", "the ordinary inverse samples the slope-limited eye field including any text groups"},
                         {"parallax_v2_inverse", "at-most-11-step authenticated Base inverse; no subtitle selector or synthetic fill"},
                         {"collar_defocus", nlohmann::json {
                              {"enabled", false},
                              {"role", "disabled after live hand-boundary halo regression; live color uses one linear sample at the inverse-warped coordinate"},
                              {"kernel", "none"},
                              {"hdr", "native source sample; no clamp, tone map, or gamma conversion"},
                            }},
                         {"live_shader_source", nlohmann::json {
                              {"source_closure_schema", models::host_sbs_shader_cache::source_closure_schema},
                              {"source_compile_flags", models::host_sbs_shader_cache::shader_compile_flags},
                              {"source_macro_count", 0u},
                              {"source_closure_sha256", ctx.completed.parallax_v2_live_renderer_source_closure_sha256},
                              {"source_file", std::string {models::host_sbs_shader_cache::parallax_v2_live_renderer.filename}},
                              {"entrypoint", std::string {models::host_sbs_shader_cache::parallax_v2_live_renderer.entrypoint}},
                              {"target", std::string {models::host_sbs_shader_cache::parallax_v2_live_renderer.target}},
                              {"diagnostic_source_closure_sha256", std::string {models::host_sbs_shader_cache::parallax_v2_live_diagnostic_source_closure_sha256}},
                              {"mapping_source_file", std::string {models::host_sbs_shader_cache::parallax_v2_live_mapping.filename}},
                              {"mapping_entrypoint", std::string {models::host_sbs_shader_cache::parallax_v2_live_mapping.entrypoint}},
                              {"mask_source_file", std::string {models::host_sbs_shader_cache::parallax_v2_live_mask.filename}},
                              {"mask_entrypoint", std::string {models::host_sbs_shader_cache::parallax_v2_live_mask.entrypoint}},
                            }},
                       }},
          {"dimensions", std::move(dimensions)},
          {"warp_map_contract", warp_map_contract},
          {"selected_map", std::move(selected_map)},
          {"final_parallax", {
            {"contract_schema",
             models::depth_coordinate_v2::final_parallax_contract_schema},
            {"artifact", "v2_final_parallax.f32"},
            {"warp_input_artifact", "v2_final_parallax.f32"},
            {"authority", std::string {
              models::depth_coordinate_v2::final_parallax_authority
            }},
            {"publication_policy", std::string {
              models::depth_coordinate_v2::final_parallax_publication_policy
            }},
            {"reuse_policy", std::string {
              models::depth_coordinate_v2::final_parallax_reuse_policy
            }},
            {"invalid_policy", std::string {
              models::depth_coordinate_v2::final_parallax_invalid_policy
            }},
            {"current_rgb_policy", std::string {
              models::depth_coordinate_v2::final_parallax_current_rgb_policy
            }},
            {"warp_relation", "the scene's field the ordinary mapping reads; text is not in it"},
          }},
          {"normalization", ctx.adaptive_available ?
             nlohmann::json {
               {"role", "comparison-only depth-health state; no live V2 geometry authority"},
               {"effective_lower", ctx.normalization.lower},
               {"effective_upper", ctx.normalization.upper},
               {"initialized", ctx.normalization.initialized > 0.5f},
               {"initialized_value", ctx.normalization.initialized},
               {"frame_state", normalization_frame_state_name(ctx.normalization.frame_state)},
               {"frame_state_value", ctx.normalization.frame_state},
             } : nlohmann::json {nullptr}},
          {"raw_depth_statistics", {
                                     {"finite_count", ctx.raw_stats.finite_count},
                                     {"sample_count", static_cast<std::uint64_t>(ctx.raw_stats.width) * ctx.raw_stats.height},
                                      {"finite_fraction", static_cast<double>(ctx.raw_stats.finite_count) / (static_cast<double>(ctx.raw_stats.width) * ctx.raw_stats.height)},
                                      {"minimum", ctx.raw_stats.minimum},
                                      {"maximum", ctx.raw_stats.maximum},
                                    }},
          {"adaptive_summary", ctx.adaptive_available ? ctx.adaptive["decoded"] :
                                                     nlohmann::json {nullptr}},
          {"depth_input_region", {
            {"available", true},
            {"artifact", "depth_input_region.json"},
            {"mode", ctx.video_region ? "window-region" : "full-source"},
            {"geometry_authority", true},
            {"renderer_authority", true},
          }},
          {"window_region", {
            {"available", ctx.window_region_available},
            {"artifact", ctx.window_region_available ?
              nlohmann::json("window_region.json") : nlohmann::json(nullptr)},
            {"observer_status", ctx.completed.window_region_observer_status},
            {"mapping_status", ctx.completed.window_region_mapping_status},
            {"geometry_authority", false},
            {"renderer_authority", false},
          }},
          {"subtitle_conditioning", ctx.subtitle_conditioning},
          {"gpu_trace", ctx.gpu_trace.available ?
            ctx.gpu_trace.summary :
            nlohmann::json {
              {"available", false},
              {"required", false},
              {"rendering_authority", false},
              {"raw_artifact", nullptr},
              {"decoded_artifact", nullptr},
              {"contract_artifact", nullptr},
            }},
          {"parallax_v2_state", {
                                   {"shader_source", state_shader_source},
                                   {"state", std::move(ctx.v2_summary)},
                                 }},
          {"config", config_json(
                       ctx.cfg,
                       ctx.completed,
                       ctx.completed.depth_model,
                       ctx.completed.raw_model_provenance->depth_model_url
                     )},
          {"artifacts", std::move(ctx.artifacts)},
        };
        manifest[std::string {
            models::depth_coordinate_v2::capture_provenance_manifest_key
          }] = {
            {"schema", models::depth_coordinate_v2::capture_provenance_schema},
            {"binding", std::string {
                          models::depth_coordinate_v2::capture_provenance_binding
                        }},
            {"depth_model", ctx.model_identity.depth_model},
            {"depth_model_url", ctx.model_identity.depth_model_url},
            {"onnx_sha256", ctx.model_identity.onnx_sha256},
            {"preprocess_profile", ctx.model_identity.preprocess_profile},
            {"preprocess_source_closure_sha256",
             ctx.model_identity.preprocess_source_closure_sha256},
            {"raw_depth_sha256", ctx.raw_depth_sha256},
            {"model_input_sha256", ctx.model_input_sha256},
            {"model_input_shape_sha256", ctx.model_input_shape_sha256},
          };
        return manifest;
      }

      // meta.txt is a readable summary; dump_manifest.json stays the authority.
      bool write_summary_and_manifest(const publish_context &ctx, const nlohmann::json &manifest) {
        std::ostringstream meta;
        meta.imbue(std::locale::classic());
        meta << std::setprecision(std::numeric_limits<float>::max_digits10)
             << "depth_model=" << ctx.completed.depth_model << '\n'
             << "color_mode=" << ctx.color_mode << '\n'
             << "trigger=" << ctx.trigger_source << '\n'
             << "matched_frame_id=" << ctx.completed.matched_frame_id << '\n'
             << "source_width=" << ctx.source.desc.Width << '\n'
             << "source_height=" << ctx.source.desc.Height << '\n'
             << "depth_input_mode="
             << (ctx.video_region ? "window-region" : "full-source") << '\n'
             << "depth_input_left=" << ctx.completed.depth_input_region.left << '\n'
             << "depth_input_top=" << ctx.completed.depth_input_region.top << '\n'
             << "depth_input_right=" << ctx.completed.depth_input_region.right << '\n'
             << "depth_input_bottom=" << ctx.completed.depth_input_region.bottom << '\n'
             << "parallax_v2_window_multiplier=" << ctx.completed.parallax_v2_window_multiplier << '\n'
             << "parallax_v2_zero_adjustment=" << ctx.completed.parallax_v2_zero_adjustment << '\n'
             << "parallax_v2_volume_percent=" << ctx.completed.parallax_v2_volume_percent << '\n'
             << "parallax_v2_volume=" << (ctx.completed.parallax_v2_volume ? 1 : 0) << '\n'
             << "parallax_v2_mapping_gain=" << ctx.completed.parallax_v2_requested_gain * ctx.completed.parallax_v2_window_multiplier << '\n'
             << "depth_input_analysis_generation="
             << ctx.completed.depth_input_region.analysis_generation << '\n'
             << "depth_input_domain_reset="
             << (ctx.completed.input_domain_reset ? "true" : "false") << '\n'
             << "depth_input_region_sha256=" << ctx.depth_input_region_sha256 << '\n'
             << "packed_sbs_width=" << ctx.sbs.desc.Width << '\n'
             << "packed_sbs_height=" << ctx.sbs.desc.Height << '\n'
             << "eye_width=" << ctx.eye_width << '\n'
             << "eye_height=" << ctx.eye_height << '\n'
             << "model_input_width=" << ctx.completed.model_width << '\n'
             << "model_input_height=" << ctx.completed.model_height << '\n'
             << "raw_depth_width=" << ctx.raw_stats.width << '\n'
             << "raw_depth_height=" << ctx.raw_stats.height << '\n'
             << "raw_depth_finite_fraction="
             << static_cast<double>(ctx.raw_stats.finite_count) /
                  (static_cast<double>(ctx.raw_stats.width) * ctx.raw_stats.height)
             << '\n'
             << "raw_depth_min=" << ctx.raw_stats.minimum << '\n'
             << "raw_depth_max=" << ctx.raw_stats.maximum << '\n'
             << "depth_health_diagnostics_available="
             << (ctx.adaptive_available ? "true" : "false") << '\n'
             << "normalization_effective_lower=" << ctx.normalization.lower << '\n'
             << "normalization_effective_upper=" << ctx.normalization.upper << '\n'
             << "normalization_initialized=" << ctx.normalization.initialized << '\n'
             << "normalization_frame_state=" << ctx.normalization.frame_state << '\n'
             << "cuda_graph_active="
             << (ctx.completed.cuda_graph_active ? "true" : "false") << '\n'
             << "final_parallax_artifact=v2_final_parallax.f32\n"
             << "warp_map_available=" << (ctx.warp_map_available ? "true" : "false")
             << '\n'
             << "warp_mask_available=" << (ctx.warp_mask_available ? "true" : "false")
             << '\n'
             << "window_region_available="
             << (ctx.window_region_available ? "true" : "false") << '\n'
             << "window_region_observer_status="
             << ctx.completed.window_region_observer_status << '\n'
             << "window_region_mapping_status="
             << ctx.completed.window_region_mapping_status << '\n'
             << "parallax_v2_render_requested=true\n"
             << "parallax_v2_render_selected=true\n"
             << "renderer_authority="
             << (ctx.video_region ?
                   "authenticated ordinary Base inverse with depth-input-region embedding" :
                   "authenticated-ordinary-base-inverse")
             << '\n'
             << "final_parallax_warp_relation=scene-field-read-by-ordinary-mapping\n"
             << "collar_defocus_enabled=false\n"
             << "collar_defocus_kernel=none\n"
             << "parallax_v2_live_renderer_source_closure_sha256="
             << ctx.completed.parallax_v2_live_renderer_source_closure_sha256 << '\n'
             << "raw_model_provenance=authoritative\n"
             << "raw_model_preprocess_profile="
             << ctx.model_identity.preprocess_profile
             << '\n'
             << "raw_model_preprocess_source_closure_sha256="
             << ctx.model_identity.preprocess_source_closure_sha256
             << '\n';
        if (ctx.video_region) {
          // A readable summary of the verified plan. The hashed region document remains
          // authoritative for the actual high-grid content and its placement in the source.
          const auto &plan = *ctx.completed.depth_video_plan;
          meta << "depth_roi_coarse_width=" << plan.tensor_shape.width << '\n'
               << "depth_roi_coarse_height=" << plan.tensor_shape.height << '\n'
               << "depth_roi_padded_area_fraction=" << plan.padded_area_fraction << '\n';
        }
        const auto &shader_identity = *ctx.completed.parallax_v2_shader_provenance;
        meta << "parallax_v2_shader_source_closure_schema="
             << shader_identity.source_closure_schema << '\n'
             << "parallax_v2_shader_source_compile_flags="
             << shader_identity.source_compile_flags << '\n'
             << "parallax_v2_shader_source_macro_count="
             << shader_identity.source_macro_count << '\n'
             << "parallax_v2_shader_source_closure_sha256="
             << shader_identity.source_closure_sha256 << '\n';
        if (
          !write_text(ctx.paths.temporary / "meta.txt", meta.str()) ||
          !write_json(ctx.paths.temporary / "dump_manifest.json", manifest)
        ) {
          return false;
        }
        return true;
      }

      // The package appears under its final name only when it is complete.
      bool publish_atomically(publish_context &ctx) {
        ctx.error.clear();
        std::filesystem::rename(ctx.paths.temporary, ctx.paths.final, ctx.error);
        if (ctx.error) {
          BOOST_LOG(warning) << "SBS debug dump: atomic directory publication failed: "
                             << ctx.error.message();
          return false;
        }
        return true;
      }

      bool write_and_publish_package(publish_context &ctx) {
        describe_subtitle_conditioning(ctx);
        if (!validate_captured_set(ctx)) {
          return false;
        }
        if (!write_text_protection_records(ctx)) {
          return false;
        }
        if (!write_source_and_model_artifacts(ctx)) {
          return false;
        }
        write_optional_diagnostics(ctx);
        if (!hash_model_artifacts(ctx)) {
          return false;
        }
        if (!write_v2_fields(ctx)) {
          return false;
        }
        if (!write_warp_evidence(ctx)) {
          return false;
        }
        if (!write_window_region(ctx)) {
          return false;
        }
        if (!hash_v2_fields(ctx)) {
          return false;
        }
        if (!describe_source_artifacts(ctx)) {
          return false;
        }
        describe_derived_artifacts(ctx);
        const nlohmann::json manifest = manifest_document(ctx);
        if (!write_summary_and_manifest(ctx, manifest)) {
          return false;
        }
        return publish_atomically(ctx);
      }

    }  // namespace

  }  // namespace detail
}  // namespace platf::sbs_debug
