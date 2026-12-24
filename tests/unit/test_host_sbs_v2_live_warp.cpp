/**
 * @file tests/unit/test_host_sbs_v2_live_warp.cpp
 * @brief Executable D3D11-WARP checks for the authenticated Host SBS V2 live renderer.
 */
#include "../tests_common.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <src/crypto.h>
#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/eye_field.h>
#include <src/host_sbs/subtitle_publication.h>
#include <src/host_sbs/shader_cache.h>
#include <src/host_sbs/subtitle_render.h>
#include <src/host_sbs/v2_geometry.h>
#include <src/platform/windows/host_sbs_v2_renderer.h>
#include <src/platform/windows/focus_blur.h>
#include <src/platform/windows/focus_text_diagnostics.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <tests/fixtures/host_sbs_adaptive_camera_state.h>
#include <utility>
#include <optional>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;

  struct rgba32f_t {
    float r;
    float g;
    float b;
    float a;
  };

  struct rgba16_bits_t {
    std::uint16_t r;
    std::uint16_t g;
    std::uint16_t b;
    std::uint16_t a;

    bool operator==(const rgba16_bits_t &) const = default;
  };

  struct bgra8_t {
    std::uint8_t b;
    std::uint8_t g;
    std::uint8_t r;
    std::uint8_t a;

    bool operator==(const bgra8_t &) const = default;
  };

  using models::host_sbs_v2_geometry_t;

  struct direct_parallax_constants_t {
    float source_u_limit = models::depth_coordinate_v2::direct_container_limit;
    float reserved_0 = 0.0f;
    float reserved_1 = 0.0f;
    float reserved_2 = 0.0f;
  };

  static_assert(sizeof(direct_parallax_constants_t) == 16u);

  enum class warp_shader_e {
    live_main,
    focus,
    live_mapping,
    live_mask,
    direct_main,
    direct_mapping,
    flat_main,
  };

  struct subtitle_inputs_t {
    models::host_sbs_subtitle_render_constants_t constants;
    UINT width = 0u;
    UINT height = 0u;
    std::vector<std::uint32_t> matte;
    std::vector<rgba16_bits_t> snapshot;
    std::array<std::uint32_t, 32u> identity {};
  };

  class live_v2_warp_fixture_t {
  public:
    bool initialize(
      std::string &error,
      const warp_shader_e shader = warp_shader_e::live_main,
      const bool fixed_eleven_reference = false,
      const bool hardware = false
    ) {
      if (const auto *cache_root = std::getenv("SUNSHINE_TEST_HOST_SBS_SHADER_CACHE")) {
        models::host_sbs_shader_cache::configure_persistent_cache(cache_root);
      }
      mapping_output =
        shader == warp_shader_e::live_mapping ||
        shader == warp_shader_e::direct_mapping;
      direct_replay =
        shader == warp_shader_e::direct_main ||
        shader == warp_shader_e::direct_mapping;
      constexpr D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
      D3D_FEATURE_LEVEL actual {};
      auto status = D3D11CreateDevice(
        nullptr,
        hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
        nullptr,
        0,
        requested,
        static_cast<UINT>(std::size(requested)),
        D3D11_SDK_VERSION,
        &device,
        &actual,
        &context
      );
      if (FAILED(status) || actual < D3D_FEATURE_LEVEL_11_0) {
        error = "D3D11 feature level 11 initialization failed";
        return false;
      }

      const std::filesystem::path shader_root = SUNSHINE_SHADERS_DIR;
      if (shader == warp_shader_e::flat_main) {
        ComPtr<ID3DBlob> flat_bytecode;
        ComPtr<ID3DBlob> flat_errors;
        status = D3DCompileFromFile(
          (shader_root / "sbs_flat_identity_ps.hlsl").c_str(),
          nullptr,
          D3D_COMPILE_STANDARD_FILE_INCLUDE,
          "main_ps",
          "ps_5_0",
          D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
          0,
          &flat_bytecode,
          &flat_errors
        );
        if (FAILED(status) || !flat_bytecode ||
            FAILED(device->CreatePixelShader(
              flat_bytecode->GetBufferPointer(),
              flat_bytecode->GetBufferSize(),
              nullptr,
              &pixel_shader
            ))) {
          error = flat_errors ?
                    static_cast<const char *>(flat_errors->GetBufferPointer()) :
                    "could not create the independent flat-SBS pixel shader";
          return false;
        }
      } else if (shader == warp_shader_e::live_main && !fixed_eleven_reference) {
        const auto live_sources =
          models::host_sbs_shader_cache::snapshot_sources(
            shader_root,
            models::host_sbs_shader_cache::parallax_v2_live_renderer_specs
          );
        if (!live_sources) {
          error = "could not snapshot the live V2 renderer source closure";
          return false;
        }
        const auto closure =
          models::host_sbs_shader_cache::source_closure_sha256(live_sources);
        if (closure !=
            models::host_sbs_shader_cache::
              parallax_v2_live_renderer_source_closure_sha256) {
          error = "live V2 renderer source closure does not match its authenticated pin";
          return false;
        }
        const auto pixel_bytecode = models::host_sbs_shader_cache::get(
          live_sources,
          models::host_sbs_shader_cache::parallax_v2_live_renderer
        );
        if (!pixel_bytecode ||
            FAILED(device->CreatePixelShader(
              pixel_bytecode->data(),
              pixel_bytecode->size(),
              nullptr,
              &pixel_shader
            ))) {
          error = "could not create the authenticated live V2 pixel shader";
          return false;
        }
      } else if ((shader == warp_shader_e::live_mapping || shader == warp_shader_e::live_mask) && !fixed_eleven_reference) {
        const auto diagnostic_sources =
          models::host_sbs_shader_cache::snapshot_sources(
            shader_root,
            models::host_sbs_shader_cache::parallax_v2_live_diagnostic_specs
          );
        if (!diagnostic_sources) {
          error = "could not snapshot the live V2 diagnostic source closure";
          return false;
        }
        const auto closure =
          models::host_sbs_shader_cache::source_closure_sha256(diagnostic_sources);
        if (closure !=
            models::host_sbs_shader_cache::
              parallax_v2_live_diagnostic_source_closure_sha256) {
          error = "live V2 diagnostic source closure does not match its authenticated pin";
          return false;
        }
        const auto pixel_bytecode = models::host_sbs_shader_cache::get(
          diagnostic_sources,
          shader == warp_shader_e::live_mask ?
            models::host_sbs_shader_cache::parallax_v2_live_mask :
            models::host_sbs_shader_cache::parallax_v2_live_mapping
        );
        if (!pixel_bytecode || FAILED(device->CreatePixelShader(pixel_bytecode->data(), pixel_bytecode->size(), nullptr, &pixel_shader))) {
          error = "could not create the authenticated live V2 mapping pixel shader";
          return false;
        }
      } else {
        const bool mask_output = shader == warp_shader_e::live_mask;
        const auto source_file = shader == warp_shader_e::focus ? "sbs_focus_ps.hlsl" :
                                 direct_replay ?
                                   "sbs_direct_replay_ps.hlsl" :
                                 mapping_output || mask_output ?
                                   "sbs_reprojection_v2_diagnostics_ps.hlsl" :
                                   "sbs_reprojection_v2_live_ps.hlsl";
        const auto entrypoint = mask_output      ? "mask_ps" :
                                mapping_output   ? "mapping_ps" :
                                                   "main_ps";
        constexpr D3D_SHADER_MACRO fixed_eleven_macros[] = {
          {"HOST_SBS_TEST_FIXED_ELEVEN_REFERENCE", "1"},
          {nullptr, nullptr},
        };
        ComPtr<ID3DBlob> reference_bytecode;
        ComPtr<ID3DBlob> reference_errors;
        status = D3DCompileFromFile(
          (shader_root / source_file).c_str(),
          fixed_eleven_reference ? fixed_eleven_macros : nullptr,
          D3D_COMPILE_STANDARD_FILE_INCLUDE,
          entrypoint,
          "ps_5_0",
          D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
          0,
          &reference_bytecode,
          &reference_errors
        );
        if (FAILED(status) || !reference_bytecode ||
            FAILED(device->CreatePixelShader(
              reference_bytecode->GetBufferPointer(),
              reference_bytecode->GetBufferSize(),
              nullptr,
              &pixel_shader
            ))) {
          error = reference_errors ?
                    static_cast<const char *>(reference_errors->GetBufferPointer()) :
                    "could not create the direct or fixed-eleven reference pixel shader";
          return false;
        }
      }

      if (shader == warp_shader_e::focus) {
        ComPtr<ID3DBlob> blur_code, errors;
        const auto blur_path = shader_root / "sbs_focus_blur_cs.hlsl";
        if (FAILED(D3DCompileFromFile(blur_path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
              "main_cs", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &blur_code, &errors))) {
          error = errors ? static_cast<const char *>(errors->GetBufferPointer()) : "Missing blur shader";
          return false;
        }
        if (!focus_blur.initialize(device.Get(), blur_code.Get())) {
          error = "could not create the Focus blur compute shader";
          return false;
        }
      }

      ComPtr<ID3DBlob> vertex_bytecode;
      ComPtr<ID3DBlob> vertex_errors;
      status = D3DCompileFromFile(
        (shader_root / "sbs_reprojection_vs.hlsl").c_str(),
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main_vs",
        "vs_5_0",
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0,
        &vertex_bytecode,
        &vertex_errors
      );
      if (FAILED(status) || !vertex_bytecode ||
          FAILED(device->CreateVertexShader(
            vertex_bytecode->GetBufferPointer(),
            vertex_bytecode->GetBufferSize(),
            nullptr,
            &vertex_shader
          ))) {
        error = vertex_errors ?
                  static_cast<const char *>(vertex_errors->GetBufferPointer()) :
                  "could not create the SBS fullscreen vertex shader";
        return false;
      }

      D3D11_SAMPLER_DESC sampler_desc {};
      sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
      if (FAILED(device->CreateSamplerState(&sampler_desc, &sampler))) {
        error = "could not create the live V2 linear-clamp sampler";
        return false;
      }

      return true;
    }

    nlohmann::json adapter_identity() const {
      ComPtr<IDXGIDevice> dxgi_device;
      ComPtr<IDXGIAdapter> adapter;
      DXGI_ADAPTER_DESC desc {};
      if (FAILED(device.As(&dxgi_device)) || FAILED(dxgi_device->GetAdapter(&adapter)) ||
          FAILED(adapter->GetDesc(&desc))) {
        throw std::runtime_error("Cannot identify replay D3D11 adapter");
      }
      return {{"description", std::filesystem::path(desc.Description).string()},
              {"vendor_id", desc.VendorId}, {"device_id", desc.DeviceId},
              {"adapter_luid_low", desc.AdapterLuid.LowPart},
              {"adapter_luid_high", desc.AdapterLuid.HighPart}};
    }

    bool render(
      const DXGI_FORMAT color_format,
      const UINT color_bytes_per_pixel,
      const UINT source_width,
      const UINT source_height,
      const void *source_pixels,
      const std::vector<float> &final_parallax,
      const std::vector<float> &candidate_parallax,
      const models::depth_coordinate_v2::state_words_t &state,
      const std::array<float, 4> &clear_color,
      std::vector<std::byte> &packed_output,
      std::string &error,
      const UINT depth_width = 0u,
      const UINT depth_height = 0u,
      const host_sbs_v2_geometry_t &geometry = host_sbs_v2_geometry_t {},
      const subtitle_inputs_t *subtitle = nullptr,
      ComPtr<ID3D11Texture2D> *gpu_output = nullptr,
      const bool readback_output = true,
      const UINT focus_mode = 0u,
      const bool hdr_focus = false,
      platf::dxgi::focus_text_diagnostics_t::sample_t *text_sample = nullptr
    ) {
      const UINT resolved_depth_width = depth_width == 0u ? source_width : depth_width;
      const UINT resolved_depth_height = depth_height == 0u ? source_height : depth_height;
      if (!source_pixels || source_width == 0u || source_height == 0u ||
          (depth_width == 0u) != (depth_height == 0u) ||
          final_parallax.size() !=
            static_cast<std::size_t>(resolved_depth_width) * resolved_depth_height ||
          candidate_parallax.size() !=
            static_cast<std::size_t>(resolved_depth_width) * resolved_depth_height) {
        error = "invalid live V2 render input";
        return false;
      }

      ComPtr<ID3D11Texture2D> color_texture;
      ComPtr<ID3D11ShaderResourceView> color_srv;
      if (!create_immutable_texture_srv(
            color_format,
            source_width,
            source_height,
            color_bytes_per_pixel,
            source_pixels,
            color_texture,
            color_srv
          )) {
        error = "could not create the mono color texture";
        return false;
      }

      ComPtr<ID3D11Texture2D> parallax_texture;
      ComPtr<ID3D11ShaderResourceView> parallax_srv;
      if (!create_immutable_texture_srv(
            DXGI_FORMAT_R32_FLOAT,
            resolved_depth_width,
            resolved_depth_height,
            sizeof(float),
            final_parallax.data(),
            parallax_texture,
            parallax_srv
          )) {
        error = "could not create the signed parallax texture";
        return false;
      }

      ComPtr<ID3D11Buffer> state_buffer;
      ComPtr<ID3D11ShaderResourceView> state_srv;
      D3D11_BUFFER_DESC state_desc {};
      state_desc.ByteWidth = sizeof(state);
      state_desc.Usage = D3D11_USAGE_IMMUTABLE;
      state_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      state_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      state_desc.StructureByteStride =
        models::depth_coordinate_v2::state_vector_width * sizeof(float);
      D3D11_SUBRESOURCE_DATA state_data {};
      state_data.pSysMem = state.data();
      D3D11_SHADER_RESOURCE_VIEW_DESC state_srv_desc {};
      state_srv_desc.Format = DXGI_FORMAT_UNKNOWN;
      state_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      state_srv_desc.Buffer.FirstElement = 0;
      state_srv_desc.Buffer.NumElements =
        models::depth_coordinate_v2::state_vector_count;
      if (FAILED(device->CreateBuffer(&state_desc, &state_data, &state_buffer)) ||
          FAILED(device->CreateShaderResourceView(
            state_buffer.Get(),
            &state_srv_desc,
            &state_srv
          ))) {
        error = "could not create the authenticated V2 state buffer";
        return false;
      }

      // Exact 48-byte mirror of HostSbsV2Geometry at b2. Creating one immutable buffer for each
      // draw also proves that ROI geometry belongs to that exact matched render rather than to
      // mutable fixture state retained from an earlier frame.
      ComPtr<ID3D11Buffer> geometry_buffer;
      D3D11_BUFFER_DESC geometry_desc {};
      geometry_desc.ByteWidth = sizeof(geometry);
      geometry_desc.Usage = D3D11_USAGE_IMMUTABLE;
      geometry_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      D3D11_SUBRESOURCE_DATA geometry_data {};
      geometry_data.pSysMem = &geometry;
      if (FAILED(device->CreateBuffer(
            &geometry_desc,
            &geometry_data,
            &geometry_buffer
          ))) {
        error = "could not create live V2 render constants";
        return false;
      }

      ComPtr<ID3D11Texture2D> matte_texture, snapshot_texture;
      ComPtr<ID3D11ShaderResourceView> matte_srv, snapshot_srv, identity_srv;
      ComPtr<ID3D11Buffer> subtitle_buffer, identity_buffer;
      if (subtitle) {
        if (subtitle->matte.size() != static_cast<std::size_t>(subtitle->width) * subtitle->height ||
            subtitle->snapshot.size() != subtitle->matte.size() ||
            !create_immutable_texture_srv(DXGI_FORMAT_R32_UINT, subtitle->width, subtitle->height,
                                         sizeof(std::uint32_t), subtitle->matte.data(), matte_texture, matte_srv) ||
            !create_immutable_texture_srv(DXGI_FORMAT_R16G16B16A16_FLOAT, subtitle->width, subtitle->height,
                                         sizeof(rgba16_bits_t), subtitle->snapshot.data(), snapshot_texture, snapshot_srv)) {
          error = "could not create native glyph matte/snapshot operands";
          return false;
        }
        const auto words_srv = [&](const auto &words, ComPtr<ID3D11Buffer> &buffer,
                                   ComPtr<ID3D11ShaderResourceView> &srv) {
          D3D11_BUFFER_DESC desc {};
          desc.ByteWidth = static_cast<UINT>(sizeof(words));
          desc.Usage = D3D11_USAGE_IMMUTABLE;
          desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
          desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
          desc.StructureByteStride = sizeof(std::uint32_t);
          D3D11_SUBRESOURCE_DATA initial {};
          initial.pSysMem = words.data();
          return SUCCEEDED(device->CreateBuffer(&desc, &initial, &buffer)) &&
            SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), nullptr, &srv));
        };
        D3D11_BUFFER_DESC desc {};
        desc.ByteWidth = sizeof(subtitle->constants);
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA initial {};
        initial.pSysMem = &subtitle->constants;
        const auto &identity = subtitle->identity;
        if (!words_srv(identity, identity_buffer, identity_srv) ||
            FAILED(device->CreateBuffer(&desc, &initial, &subtitle_buffer))) {
          error = "could not create glyph identity/constants operands";
          return false;
        }
      }

      ComPtr<ID3D11Buffer> direct_constants_buffer;
      if (direct_replay) {
        const direct_parallax_constants_t direct_constants {};
        D3D11_BUFFER_DESC direct_desc {};
        direct_desc.ByteWidth = sizeof(direct_constants);
        direct_desc.Usage = D3D11_USAGE_IMMUTABLE;
        direct_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA direct_data {};
        direct_data.pSysMem = &direct_constants;
        if (FAILED(device->CreateBuffer(
              &direct_desc,
              &direct_data,
              &direct_constants_buffer
            ))) {
          error = "could not create direct-parallax constants";
          return false;
        }
      }

      const UINT packed_width = source_width * 2u;
      const DXGI_FORMAT output_format =
        mapping_output ? DXGI_FORMAT_R32_FLOAT : color_format;
      const UINT output_bytes_per_pixel =
        mapping_output ? sizeof(float) : color_bytes_per_pixel;
      D3D11_TEXTURE2D_DESC output_desc {};
      output_desc.Width = packed_width;
      output_desc.Height = source_height;
      output_desc.MipLevels = 1u;
      output_desc.ArraySize = 1u;
      output_desc.Format = output_format;
      output_desc.SampleDesc.Count = 1u;
      output_desc.Usage = D3D11_USAGE_DEFAULT;
      output_desc.BindFlags = D3D11_BIND_RENDER_TARGET |
        (gpu_output ? D3D11_BIND_SHADER_RESOURCE : 0u);
      ComPtr<ID3D11Texture2D> output_texture;
      ComPtr<ID3D11RenderTargetView> output_rtv;
      if (FAILED(device->CreateTexture2D(
            &output_desc,
            nullptr,
            &output_texture
          )) ||
          FAILED(device->CreateRenderTargetView(
            output_texture.Get(),
            nullptr,
            &output_rtv
          ))) {
        error = "could not create the packed V2 render target";
        return false;
      }

      context->ClearRenderTargetView(output_rtv.Get(), clear_color.data());
      const D3D11_VIEWPORT viewport {
        0.0f,
        0.0f,
        static_cast<float>(packed_width),
        static_cast<float>(source_height),
        0.0f,
        1.0f,
      };
      if (direct_constants_buffer) {
        ID3D11Buffer *direct_constants[] = {direct_constants_buffer.Get()};
        context->PSSetConstantBuffers(4, 1, direct_constants);
      }
      platf::dxgi::host_sbs_v2_draw_command_t draw_command {
        .render_targets = {output_rtv.Get(), nullptr},
        .render_target_count = 1u,
        .vertex_shader = vertex_shader.Get(),
        .pixel_shader = pixel_shader.Get(),
        .viewport = viewport,
        .sampler = sampler.Get(),
        .shader_resources = {
          color_srv.Get(),
          parallax_srv.Get(),
          state_srv.Get(),
        },
        .geometry_constants = geometry_buffer.Get(),
        .subtitle_constants = subtitle_buffer.Get(),
      };
      ComPtr<ID3D11Buffer> focus_buffer;
      ComPtr<ID3D11ShaderResourceView> focus_view;
      ComPtr<ID3D11Buffer> focus_constants;
      if (focus_mode) {
        // A zero slope and the supplied per-pixel offset give an exact known alpha.
        const UINT stride = std::max(160u, resolved_depth_width);
        const UINT plane = stride * std::max(160u, resolved_depth_height);
        std::vector<float> coefficients(8u * plane);
        if (focus_mode == 2) {
          std::fill_n(coefficients.data() + 5 * plane, plane, 0.25f);
        }
        for (UINT y = 0; y < resolved_depth_height; ++y) {
          std::copy_n(candidate_parallax.data() + y * resolved_depth_width, resolved_depth_width,
                      coefficients.data() + plane + y * stride);
        }
        D3D11_BUFFER_DESC desc {};
        desc.ByteWidth = static_cast<UINT>(coefficients.size() * sizeof(float));
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = sizeof(float);
        D3D11_SUBRESOURCE_DATA data {coefficients.data()};
        if (FAILED(device->CreateBuffer(&desc, &data, &focus_buffer)) ||
            FAILED(device->CreateShaderResourceView(focus_buffer.Get(), nullptr, &focus_view))) return false;
        UINT params[] = {resolved_depth_width, resolved_depth_height, hdr_focus ? 2u : 0u, 0u};
        geometry_desc.ByteWidth = sizeof(params);
        geometry_data.pSysMem = params;
        if (FAILED(device->CreateBuffer(&geometry_desc, &geometry_data, &focus_constants))) return false;
        draw_command.focus_text = {matte_srv.Get(), snapshot_srv.Get(), identity_srv.Get()};
        draw_command.focus_coefficients = focus_view.Get();
        draw_command.focus_constants = focus_constants.Get();
        if (!focus_blur.prepare(device.Get(), context.Get(), draw_command,
                                resolved_depth_width, resolved_depth_height)) return false;
      }
      if (text_sample) {
        if (!text_diagnostics) {
          ComPtr<ID3DBlob> code, errors;
          const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / "sbs_focus_text_stats_cs.hlsl";
          text_diagnostics.emplace();
          if (FAILED(D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                "main_cs", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors)) ||
              !text_diagnostics->initialize(device.Get(), code.Get())) {
            error = errors ? static_cast<const char *>(errors->GetBufferPointer()) : "Focus stats shader failed";
            return false;
          }
        }
        if (!text_diagnostics->attach(device.Get(), draw_command)) return false;
      }
      const bool submitted = platf::dxgi::record_host_sbs_v2_draw(context.Get(), draw_command);
      if (submitted && text_sample) {
        text_diagnostics->finish(context.Get(), draw_command, 23, 21, "test", true);
      }
      ID3D11Buffer *null_constants = nullptr;
      if (direct_constants_buffer) context->PSSetConstantBuffers(4u, 1u, &null_constants);
      if (!submitted) {
        error = "shared Host SBS V2 draw recorder rejected complete operands";
        return false;
      }

      std::array<ID3D11ShaderResourceView *, 18u> remaining_resources {};
      context->PSGetShaderResources(0u, 8u, remaining_resources.data());
      context->PSGetShaderResources(models::host_sbs_eye_field::pixel_slot - 2u, 3u, remaining_resources.data() + 8u);
      ID3D11Buffer *remaining_constants[5] {};
      context->PSGetConstantBuffers(3u, 2u, remaining_constants);
      if (focus_mode) {
        context->CSGetShaderResources(0u, 7u, remaining_resources.data() + 11u);
        context->CSGetConstantBuffers(2u, 3u, remaining_constants + 2u);
      }
      bool unbound = true;
      for (auto *buffer : remaining_constants) {
        unbound = unbound && buffer == nullptr;
        if (buffer) buffer->Release();
      }
      for (auto *resource : remaining_resources) {
        unbound = unbound && resource == nullptr;
        if (resource) resource->Release();
      }
      if (!unbound) {
        error = "shared renderer left subtitle or Focus resources bound";
        return false;
      }

      if (gpu_output) *gpu_output = output_texture;
      if (!readback_output) { packed_output.clear(); return true; }

      auto staging_desc = output_desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) {
        error = "could not create the packed V2 staging texture";
        return false;
      }
      context->CopyResource(staging.Get(), output_texture.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        error = "could not read the packed V2 render result";
        return false;
      }
      const std::size_t row_bytes =
        static_cast<std::size_t>(packed_width) * output_bytes_per_pixel;
      packed_output.resize(row_bytes * source_height);
      for (UINT y = 0; y < source_height; ++y) {
        std::memcpy(
          packed_output.data() + static_cast<std::size_t>(y) * row_bytes,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          row_bytes
        );
      }
      context->Unmap(staging.Get(), 0);
      if (text_sample && !text_diagnostics->poll(context.Get(), *text_sample)) {
        error = "Missing text statistics after the later packed readback completed";
        return false;
      }
      return true;
    }

  private:
    bool create_immutable_texture_srv(
      const DXGI_FORMAT format,
      const UINT width,
      const UINT height,
      const UINT bytes_per_pixel,
      const void *pixels,
      ComPtr<ID3D11Texture2D> &texture,
      ComPtr<ID3D11ShaderResourceView> &srv
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1u;
      desc.ArraySize = 1u;
      desc.Format = format;
      desc.SampleDesc.Count = 1u;
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      D3D11_SUBRESOURCE_DATA data {};
      data.pSysMem = pixels;
      data.SysMemPitch = width * bytes_per_pixel;
      return SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)) &&
             SUCCEEDED(device->CreateShaderResourceView(
               texture.Get(),
               nullptr,
               &srv
             ));
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vertex_shader;
    ComPtr<ID3D11PixelShader> pixel_shader;
    platf::dxgi::focus_blur_t focus_blur;
    std::optional<platf::dxgi::focus_text_diagnostics_t> text_diagnostics;
    ComPtr<ID3D11SamplerState> sampler;
    bool mapping_output = false;
    bool direct_replay = false;
  };

  template <typename Pixel>
  bool copy_texture_region_exact(
    const DXGI_FORMAT format,
    const UINT source_width,
    const UINT source_height,
    const std::vector<Pixel> &source_pixels,
    const D3D11_BOX &source_box,
    std::vector<Pixel> &cropped_pixels,
    std::string &error
  ) {
    const UINT crop_width = source_box.right - source_box.left;
    const UINT crop_height = source_box.bottom - source_box.top;
    if (source_width == 0u || source_height == 0u || crop_width == 0u ||
        crop_height == 0u || source_box.right > source_width ||
        source_box.bottom > source_height || source_box.front != 0u ||
        source_box.back != 1u ||
        source_pixels.size() !=
          static_cast<std::size_t>(source_width) * source_height) {
      error = "invalid D3D11 crop-copy test input";
      return false;
    }

    constexpr D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actual {};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(
          nullptr,
          D3D_DRIVER_TYPE_WARP,
          nullptr,
          0,
          requested,
          static_cast<UINT>(std::size(requested)),
          D3D11_SDK_VERSION,
          &device,
          &actual,
          &context
        )) ||
        actual < D3D_FEATURE_LEVEL_11_0) {
      error = "D3D11 WARP feature level 11 crop-copy initialization failed";
      return false;
    }

    D3D11_TEXTURE2D_DESC source_desc {};
    source_desc.Width = source_width;
    source_desc.Height = source_height;
    source_desc.MipLevels = 1u;
    source_desc.ArraySize = 1u;
    source_desc.Format = format;
    source_desc.SampleDesc.Count = 1u;
    source_desc.Usage = D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA source_data {};
    source_data.pSysMem = source_pixels.data();
    source_data.SysMemPitch = source_width * sizeof(Pixel);
    ComPtr<ID3D11Texture2D> source_texture;
    if (FAILED(device->CreateTexture2D(
          &source_desc,
          &source_data,
          &source_texture
        ))) {
      error = "could not create the source texture for exact crop copy";
      return false;
    }

    auto crop_desc = source_desc;
    crop_desc.Width = crop_width;
    crop_desc.Height = crop_height;
    ComPtr<ID3D11Texture2D> crop_texture;
    if (FAILED(device->CreateTexture2D(&crop_desc, nullptr, &crop_texture))) {
      error = "could not create the same-format crop texture";
      return false;
    }
    context->CopySubresourceRegion(
      crop_texture.Get(),
      0,
      0,
      0,
      0,
      source_texture.Get(),
      0,
      &source_box
    );

    auto staging_desc = crop_desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging))) {
      error = "could not create the exact crop staging texture";
      return false;
    }
    context->CopyResource(staging.Get(), crop_texture.Get());

    D3D11_MAPPED_SUBRESOURCE mapped {};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
      error = "could not read the exact crop-copy result";
      return false;
    }
    cropped_pixels.resize(static_cast<std::size_t>(crop_width) * crop_height);
    const std::size_t row_bytes = static_cast<std::size_t>(crop_width) * sizeof(Pixel);
    for (UINT y = 0; y < crop_height; ++y) {
      std::memcpy(
        cropped_pixels.data() + static_cast<std::size_t>(y) * crop_width,
        static_cast<const std::byte *>(mapped.pData) +
          static_cast<std::size_t>(y) * mapped.RowPitch,
        row_bytes
      );
    }
    context->Unmap(staging.Get(), 0);
    return true;
  }

  models::depth_coordinate_v2::state_words_t make_live_state(
    const bool frame_valid,
    const bool known_contract
  ) {
    namespace v2 = models::depth_coordinate_v2;
    auto state = v2::state_initial_words;
    const float center_value = 0.25f;
    const float inverse_scale_value =
      1.0f / v2::model_calibrations.front().raw_coordinate_scale;
    state[v2::center] = std::bit_cast<std::uint32_t>(center_value);
    state[v2::inverse_scale] =
      std::bit_cast<std::uint32_t>(inverse_scale_value);
    state[v2::convergence_curve] =
      std::bit_cast<std::uint32_t>(v2::convergence_curve_default);
    state[v2::container_scale] = std::bit_cast<std::uint32_t>(1.0f);
    state[v2::calibration_revision] = 1u;
    state[v2::frame_valid] =
      std::bit_cast<std::uint32_t>(frame_valid ? 1.0f : 0.0f);
    state[v2::contract_tag_bits] =
      known_contract ? v2::contract_tag : (v2::contract_tag ^ 1u);
    state[v2::renderer_authorization_bits] = frame_valid ?
      (known_contract ? v2::contract_tag : (v2::contract_tag ^ 1u)) : 0u;
    state[v2::joint_plane_mode_bits] = v2::adaptive_policy_id;
    state[v2::mapping_state_reserved_2] = 0u;
    host_sbs_test::seal_adaptive_camera(state);
    return state;
  }

  subtitle_inputs_t make_subtitle_inputs(
    const UINT width, const UINT height,
    const models::depth_coordinate_v2::state_words_t &state,
    const UINT field_width = 0u, const UINT field_height = 0u
  ) {
    namespace v2 = models::depth_coordinate_v2;
    subtitle_inputs_t input;
    input.width = width;
    input.height = height;
    input.constants = {1u, 0u, 7u, 0u, 0u, 0u, width, height};
    input.matte.resize(static_cast<std::size_t>(width) * height);
    input.snapshot.resize(input.matte.size(), {0u, 0u, 0u, 0x3c00u});
    auto &id = input.identity;
    id[0] = v2::text_identity_schema;
    id[1] = v2::text_identity_tag;
    id[2] = 1u;
    id[3] = 0u;
    id[4] = 1u;
    id[6] = 7u;
    id[8] = width;
    id[9] = height;
    id[11] = height;
    id[12] = field_width == 0u ? width : field_width;
    id[13] = field_height == 0u ? height : field_height;
    id[18] = id[12];
    id[19] = id[13];
    id[20] = state[v2::gain_last_observation_low];
    id[21] = state[v2::gain_last_observation_high];
    id[22] = v2::text_identity_recipe;
    id[23] = 1u;
    id[24] = id[20]; id[25] = id[21]; id[26] = 1u;
    return input;
  }

  std::vector<rgba32f_t> unpack_rgba32f(const std::vector<std::byte> &bytes) {
    std::vector<rgba32f_t> result(bytes.size() / sizeof(rgba32f_t));
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
  }

  std::vector<rgba16_bits_t> unpack_rgba16(const std::vector<std::byte> &bytes) {
    std::vector<rgba16_bits_t> result(bytes.size() / sizeof(rgba16_bits_t));
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
  }

  void expect_flat_identity(
    const std::vector<rgba32f_t> &source,
    const std::vector<rgba32f_t> &packed,
    const UINT width
  ) {
    ASSERT_EQ(source.size(), width);
    ASSERT_EQ(packed.size(), width * 2u);
    for (UINT eye = 0; eye < 2u; ++eye) {
      for (UINT x = 0; x < width; ++x) {
        const auto &expected = source[x];
        const auto &actual = packed[eye * width + x];
        EXPECT_NEAR(actual.r, expected.r, 2.0e-6f)
          << "eye=" << eye << ", x=" << x;
        EXPECT_NEAR(actual.g, expected.g, 2.0e-6f)
          << "eye=" << eye << ", x=" << x;
        EXPECT_NEAR(actual.b, expected.b, 2.0e-6f)
          << "eye=" << eye << ", x=" << x;
        EXPECT_NEAR(actual.a, expected.a, 2.0e-6f)
          << "eye=" << eye << ", x=" << x;
      }
    }
  }

  rgba32f_t lerp_rgba(const rgba32f_t &a, const rgba32f_t &b, const float t) {
    return {
      a.r + t * (b.r - a.r),
      a.g + t * (b.g - a.g),
      a.b + t * (b.b - a.b),
      a.a + t * (b.a - a.a),
    };
  }

  rgba32f_t sample_linear_clamp(
    const std::vector<rgba32f_t> &source,
    const UINT width,
    const UINT height,
    const float u,
    const float v
  ) {
    const float x = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(width) - 0.5f;
    const float y = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(height) - 0.5f;
    const int x0_unclamped = static_cast<int>(std::floor(x));
    const int y0_unclamped = static_cast<int>(std::floor(y));
    const UINT x0 = static_cast<UINT>(std::clamp(x0_unclamped, 0, static_cast<int>(width) - 1));
    const UINT x1 = static_cast<UINT>(std::clamp(x0_unclamped + 1, 0, static_cast<int>(width) - 1));
    const UINT y0 = static_cast<UINT>(std::clamp(y0_unclamped, 0, static_cast<int>(height) - 1));
    const UINT y1 = static_cast<UINT>(std::clamp(y0_unclamped + 1, 0, static_cast<int>(height) - 1));
    const float tx = x - std::floor(x);
    const float ty = y - std::floor(y);
    const auto at = [&](const UINT sx, const UINT sy) -> const rgba32f_t & {
      return source[static_cast<std::size_t>(sy) * width + sx];
    };
    return lerp_rgba(
      lerp_rgba(at(x0, y0), at(x1, y0), tx),
      lerp_rgba(at(x0, y1), at(x1, y1), tx),
      ty
    );
  }

  float sample_linear_clamp(
    const std::vector<float> &source,
    const UINT width,
    const UINT height,
    const float u,
    const float v
  ) {
    const float x = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(width) - 0.5f;
    const float y = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(height) - 0.5f;
    const int x0_unclamped = static_cast<int>(std::floor(x));
    const int y0_unclamped = static_cast<int>(std::floor(y));
    const UINT x0 = static_cast<UINT>(std::clamp(x0_unclamped, 0, static_cast<int>(width) - 1));
    const UINT x1 = static_cast<UINT>(std::clamp(x0_unclamped + 1, 0, static_cast<int>(width) - 1));
    const UINT y0 = static_cast<UINT>(std::clamp(y0_unclamped, 0, static_cast<int>(height) - 1));
    const UINT y1 = static_cast<UINT>(std::clamp(y0_unclamped + 1, 0, static_cast<int>(height) - 1));
    const float tx = x - std::floor(x);
    const float ty = y - std::floor(y);
    const auto at = [&](const UINT sx, const UINT sy) {
      return source[static_cast<std::size_t>(sy) * width + sx];
    };
    const float top = at(x0, y0) + tx * (at(x1, y0) - at(x0, y0));
    const float bottom = at(x0, y1) + tx * (at(x1, y1) - at(x0, y1));
    return top + ty * (bottom - top);
  }

  float sample_effective_parallax(
    const std::vector<float> &roi_local_parallax,
    const UINT depth_width,
    const UINT depth_height,
    const float source_u,
    const float source_v,
    const host_sbs_v2_geometry_t &geometry
  ) {
    if (geometry.video_roi_active == 0.0f) {
      return sample_linear_clamp(
        roi_local_parallax,
        depth_width,
        depth_height,
        source_u,
        source_v
      );
    }

    const float projected_u = std::clamp(
      source_u,
      geometry.video_roi_left,
      geometry.video_roi_right
    );
    const float projected_v = std::clamp(
      source_v,
      geometry.video_roi_top,
      geometry.video_roi_bottom
    );
    const float roi_width = geometry.video_roi_right - geometry.video_roi_left;
    const float roi_height = geometry.video_roi_bottom - geometry.video_roi_top;
    const float local_u =
      (projected_u - geometry.video_roi_left) / roi_width;
    const float local_v =
      (projected_v - geometry.video_roi_top) / roi_height;
    const float tensor_u =
      (static_cast<float>(geometry.tensor_content_left) +
       local_u * static_cast<float>(
         geometry.tensor_content_right - geometry.tensor_content_left)) /
      static_cast<float>(depth_width);
    const float tensor_v =
      (static_cast<float>(geometry.tensor_content_top) +
       local_v * static_cast<float>(
         geometry.tensor_content_bottom - geometry.tensor_content_top)) /
      static_cast<float>(depth_height);
    const float local_parallax = sample_linear_clamp(
      roi_local_parallax,
      depth_width,
      depth_height,
      tensor_u,
      tensor_v
    );
    const float full_source_parallax = roi_width * local_parallax;
    const float vertical_budget_per_source_v =
      models::depth_coordinate_v2::max_vertical_shear * (roi_width / roi_height) *
      (static_cast<float>(
         geometry.tensor_content_bottom - geometry.tensor_content_top) /
       static_cast<float>(
         geometry.tensor_content_right - geometry.tensor_content_left));
    const float collar_budget =
      models::depth_coordinate_v2::max_horizontal_slope *
        std::abs(source_u - projected_u) +
      vertical_budget_per_source_v * std::abs(source_v - projected_v);
    const float magnitude = std::abs(full_source_parallax);
    if (collar_budget >= magnitude) {
      return 0.0f;
    }
    return std::copysign(magnitude - collar_budget, full_source_parallax);
  }

  rgba32f_t one_tap_reference(
    const std::vector<rgba32f_t> &source,
    const UINT width,
    const UINT height,
    const float u,
    const float v
  ) {
    return sample_linear_clamp(source, width, height, u, v);
  }

  void expect_rgba_near(
    const rgba32f_t &actual,
    const rgba32f_t &expected,
    const float tolerance,
    const std::string &where
  ) {
    EXPECT_NEAR(actual.r, expected.r, tolerance) << where << " r";
    EXPECT_NEAR(actual.g, expected.g, tolerance) << where << " g";
    EXPECT_NEAR(actual.b, expected.b, tolerance) << where << " b";
    EXPECT_NEAR(actual.a, expected.a, tolerance) << where << " a";
  }

}  // namespace

TEST(HostSbsVideoRegionCropGpuTest, CopySubresourceRegionPreservesExactBgra8Pixels) {
  constexpr UINT source_width = 11u;
  constexpr UINT source_height = 8u;
  constexpr D3D11_BOX crop_box {
    2u, 1u, 0u,
    9u, 7u, 1u,
  };
  constexpr UINT crop_width = crop_box.right - crop_box.left;
  constexpr UINT crop_height = crop_box.bottom - crop_box.top;
  constexpr bgra8_t outside_sentinel {0xdeu, 0xadu, 0xbeu, 0x4du};
  std::vector<bgra8_t> source(
    static_cast<std::size_t>(source_width) * source_height,
    outside_sentinel
  );
  std::vector<bgra8_t> expected;
  expected.reserve(static_cast<std::size_t>(crop_width) * crop_height);
  for (UINT y = crop_box.top; y < crop_box.bottom; ++y) {
    for (UINT x = crop_box.left; x < crop_box.right; ++x) {
      const bgra8_t pixel {
        static_cast<std::uint8_t>(3u + 17u * x + 11u * y),
        static_cast<std::uint8_t>(5u + 7u * x + 29u * y),
        static_cast<std::uint8_t>(9u + 31u * x + 13u * y),
        0xffu,
      };
      source[static_cast<std::size_t>(y) * source_width + x] = pixel;
      expected.push_back(pixel);
    }
  }

  std::string error;
  std::vector<bgra8_t> cropped;
  ASSERT_TRUE(copy_texture_region_exact(
    DXGI_FORMAT_B8G8R8A8_UNORM,
    source_width,
    source_height,
    source,
    crop_box,
    cropped,
    error
  )) << error;
  ASSERT_EQ(cropped.size(), expected.size());
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_EQ(cropped[index], expected[index]) << "crop pixel " << index;
    EXPECT_NE(cropped[index], outside_sentinel) << "crop pixel " << index;
  }
}

TEST(HostSbsVideoRegionCropGpuTest, CopySubresourceRegionPreservesExactRgba16fBits) {
  constexpr UINT source_width = 10u;
  constexpr UINT source_height = 9u;
  constexpr D3D11_BOX crop_box {
    1u, 2u, 0u,
    8u, 7u, 1u,
  };
  constexpr UINT crop_width = crop_box.right - crop_box.left;
  constexpr UINT crop_height = crop_box.bottom - crop_box.top;
  constexpr rgba16_bits_t outside_sentinel {
    0x7bffu,
    0xfbffu,
    0x0001u,
    0x0000u,
  };
  std::vector<rgba16_bits_t> source(
    static_cast<std::size_t>(source_width) * source_height,
    outside_sentinel
  );
  std::vector<rgba16_bits_t> expected;
  expected.reserve(static_cast<std::size_t>(crop_width) * crop_height);
  for (UINT y = crop_box.top; y < crop_box.bottom; ++y) {
    for (UINT x = crop_box.left; x < crop_box.right; ++x) {
      const rgba16_bits_t pixel {
        static_cast<std::uint16_t>(0x3000u + 13u * x + 7u * y),
        static_cast<std::uint16_t>(0x3400u + 5u * x + 17u * y),
        static_cast<std::uint16_t>(0x3800u + 19u * x + 3u * y),
        0x3c00u,
      };
      source[static_cast<std::size_t>(y) * source_width + x] = pixel;
      expected.push_back(pixel);
    }
  }

  std::string error;
  std::vector<rgba16_bits_t> cropped;
  ASSERT_TRUE(copy_texture_region_exact(
    DXGI_FORMAT_R16G16B16A16_FLOAT,
    source_width,
    source_height,
    source,
    crop_box,
    cropped,
    error
  )) << error;
  ASSERT_EQ(cropped.size(), expected.size());
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_EQ(cropped[index], expected[index]) << "crop pixel " << index;
    EXPECT_NE(cropped[index], outside_sentinel) << "crop pixel " << index;
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FocusRemovesOriginalBackgroundFromMixedPixelsOnly) {
  constexpr UINT w = 64, h = 32;
  std::vector<rgba32f_t> source(w * h, {0.25f, 0.f, 0.f, 1.f});
  std::vector<float> alpha(w * h);
  alpha[16 * w + 12] = 1.f;
  alpha[16 * w + 32] = 0.5f;
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error, warp_shader_e::focus)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(warp.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t), w, h, source.data(),
    std::vector<float>(w * h), alpha, make_live_state(true, true), {}, bytes, error,
    w, h, {}, nullptr, nullptr, true, 2u, false)) << error;
  const auto out = unpack_rgba32f(bytes);
  for (UINT eye : {0u, w}) {
    auto at = [&](UINT x) { return out[16 * 2 * w + eye + x]; };
    EXPECT_NEAR(at(12).r, 0.25f, 0.002f);
    EXPECT_NEAR(at(32).r, 0.375f, 0.002f);
    EXPECT_NEAR(at(52).r, 0.25f, 0.002f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FocusKeepsHdrForegroundAndBlendsSoftCoverageOverBlur) {
  // Odd dimensions exercise the partial tile. The background retains scRGB highlights.
  constexpr UINT w = 67, h = 35;
  std::vector<rgba32f_t> source(w * h, {2.f, 0.f, 0.5f, 0.f});
  std::vector<float> alpha(w * h);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < 32; ++x) {
      source[y * w + x] = {-0.125f, 9.f, 1.5f, 0.f};
      alpha[y * w + x] = 1.f;
    }
  }
  // One partially transparent sample, surrounded by a known background.
  constexpr UINT row = 17;
  source[row * w + 50] = {0.f, 4.f, 0.5f, 0.f};
  alpha[row * w + 50] = 0.5f;
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error, warp_shader_e::focus)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(warp.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t), w, h, source.data(),
    std::vector<float>(w * h), alpha, make_live_state(true, true), {}, bytes, error,
    w, h, {}, nullptr, nullptr, true, 1u, true)) << error;
  const auto out = unpack_rgba32f(bytes);
  for (UINT eye : {0u, w}) {
    auto at = [&](UINT x) { return out[row * 2 * w + eye + x]; };
    EXPECT_NEAR(at(16).r, -0.125f, 0.001f);
    EXPECT_NEAR(at(16).g, 9.f, 0.001f);
    EXPECT_NEAR(at(32).g, 0.f, 0.002f);
    EXPECT_NEAR(at(32).r, 2.f, 0.002f);
    EXPECT_NEAR(at(50).r, 1.f, 0.01f);
    EXPECT_NEAR(at(50).g, 2.f, 0.01f);
    EXPECT_NEAR(at(66).r, 2.f, 0.002f);
    EXPECT_FLOAT_EQ(at(50).a, 1.f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FocusSoftensCheckerboardOnlyBehindPerson) {
  constexpr UINT w = 96, h = 48;
  std::vector<rgba32f_t> source(w * h);
  std::vector<float> alpha(w * h);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      float value = static_cast<float>((x + y) % 2);
      source[y * w + x] = {value, value, value, 1.f};
      alpha[y * w + x] = x < w / 2 ? 1.f : 0.f;
    }
  }
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error, warp_shader_e::focus)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(warp.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t), w, h, source.data(),
    std::vector<float>(w * h), alpha, make_live_state(true, true), {}, bytes, error,
    w, h, {}, nullptr, nullptr, true, 1u)) << error;
  const auto out = unpack_rgba32f(bytes);
  for (UINT eye : {0u, w}) {
    const auto row = 24 * 2 * w + eye;
    EXPECT_NEAR(out[row + 24].r, 0.f, 0.001f);
    EXPECT_NEAR(out[row + 25].r, 1.f, 0.001f);
    // Equal black and white in linear light converts back to sRGB at ~0.735.
    EXPECT_NEAR(out[row + 71].r, 0.735f, 0.005f);
    EXPECT_NEAR(out[row + 72].r, 0.735f, 0.005f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FocusProtectsOnlyCurrentSubtitleSamplesInBothEyes) {
  constexpr UINT w = 128, h = 32, y = 24, x = 48;
  const auto state = make_live_state(true, true);
  auto text = make_subtitle_inputs(w, h, state);
  std::vector<rgba32f_t> source(w * h, {0, 0, 0, 1});
  source[y * w + x] = source[y * w + 96] = {1, 1, 1, 1};
  text.matte[y * w + x] = 1;
  text.snapshot[y * w + x] = {0x3c00, 0x3c00, 0x3c00, 0x3c00};
  const std::vector<float> base(w * h, 1.5f / w), alpha(w * h);
  std::string error;
  live_v2_warp_fixture_t focus, ordinary;
  ASSERT_TRUE(focus.initialize(error, warp_shader_e::focus)) << error;
  ASSERT_TRUE(ordinary.initialize(error)) << error;
  platf::dxgi::focus_text_diagnostics_t::sample_t sample {};
  const auto render = [&](live_v2_warp_fixture_t &warp, UINT mode, const subtitle_inputs_t *mask, bool capture = false) {
    std::vector<std::byte> bytes;
    EXPECT_TRUE(warp.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t), w, h, source.data(),
      base, alpha, state, {}, bytes, error, w, h, {}, mask, nullptr, true, mode, false, capture ? &sample : nullptr)) << error;
    return unpack_rgba32f(bytes);
  };
  const auto sharp = render(ordinary, 0, nullptr);
  const auto blurred = render(focus, 1, nullptr);
  const auto unobserved = render(focus, 1, &text);
  const auto protected_frame = render(focus, 1, &text, true);
  EXPECT_EQ(sample.frame, 23u);
  EXPECT_EQ(sample.model, 21u);
  EXPECT_EQ(sample.counts, (std::array<UINT, 10> {1, 1, 0, 0, 2, 0, 0, 2, 1, 1}));
  ASSERT_EQ(unobserved.size(), protected_frame.size());
  EXPECT_EQ(std::memcmp(unobserved.data(), protected_frame.data(), unobserved.size() * sizeof(rgba32f_t)), 0);
  ASSERT_EQ(protected_frame.size(), 2 * w * h);
  ASSERT_EQ(sharp.size(), protected_frame.size());
  ASSERT_EQ(blurred.size(), protected_frame.size());
  for (UINT eye : {0u, w}) {
    const UINT row = 2 * w * y + eye;
    float sum = 0;
    for (UINT i = x - 10; i <= x + 10; ++i) {
      // Subpixel edges stay sharp without a diffuse halo around the stroke.
      EXPECT_NEAR(protected_frame[row + i].r, sharp[row + i].r, 0.001f);
      sum += protected_frame[row + i].r;
    }
    EXPECT_NEAR(sum, 1.f, 0.001f);
    EXPECT_LT(protected_frame[row + 96].r, 0.2f);
    EXPECT_GT(protected_frame[row + 96].r, 0.01f);
    EXPECT_GT(blurred[row + x].r, 0.01f);
  }
  for (UINT failure : {0u, 1u, 2u}) {
    auto invalid = text;
    if (failure == 0) invalid.constants.enabled = 0;
    if (failure == 1) invalid.identity[20] ^= 1u;
    if (failure == 2) invalid.snapshot[y * w + x].r = 0;
    const auto actual = render(focus, 1, &invalid, true);
    constexpr std::array<UINT, 10> expected[] {
      {}, {1, 0, 2, 0, 0, 2, 0, 0, 1, 0}, {1, 0, 0, 2, 0, 0, 2, 0, 1, 1}
    };
    EXPECT_EQ(sample.counts, expected[failure]);
    ASSERT_EQ(actual.size(), blurred.size());
    EXPECT_EQ(std::memcmp(actual.data(), blurred.data(), blurred.size() * sizeof(rgba32f_t)), 0);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FocusKeepsNativeHdrTextInCroppedBrowserBand) {
  constexpr UINT w = 128, h = 64, x = 30, y = 40;
  const host_sbs_v2_geometry_t roi {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f, .video_roi_top = 0.25f,
    .video_roi_right = 0.75f, .video_roi_bottom = 0.75f,
    .tensor_content_right = w, .tensor_content_bottom = h,
  };
  const auto state = make_live_state(true, true);
  auto text = make_subtitle_inputs(64, 32, state, w, h);
  text.constants.source_left = 32;
  text.constants.source_top = 16;
  text.constants.color_mode = 2;
  text.identity[10] = 24;
  text.height = text.identity[11] = 8;
  text.matte.resize(64 * 8);
  text.snapshot.resize(64 * 8);
  text.matte[x] = 2;
  text.snapshot[x] = {0x3b40, 0x3b40, 0x3b40, 0x3c00};  // display guide for scRGB 4
  std::vector<rgba32f_t> source(w * h, {0, 0, 0, 1});
  source[y * w + 32 + x] = {4, 4, 4, 1};
  platf::dxgi::focus_text_diagnostics_t::sample_t sample {};
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error, warp_shader_e::focus)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(warp.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t), w, h, source.data(),
    std::vector<float>(w * h), std::vector<float>(w * h, 0.5f), state, {}, bytes, error,
    w, h, roi, &text, nullptr, true, 2u, true, &sample)) << error;
  EXPECT_EQ(sample.counts, (std::array<UINT, 10> {1, 1, 0, 0, 1, 0, 0, 1, 1, 1}));
  const auto out = unpack_rgba32f(bytes);
  for (UINT eye : {0u, w}) {
    const auto &pixel = out[2 * w * y + eye + 32 + x];
    EXPECT_NEAR(pixel.r, 4.f, 0.001f);
    EXPECT_NEAR(pixel.g, 4.f, 0.001f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FocusClipsBrowserAndPreservesGreenInBothEyes) {
  constexpr UINT w = 64, h = 64;
  constexpr host_sbs_v2_geometry_t roi {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f, .video_roi_top = 0.25f,
    .video_roi_right = 0.75f, .video_roi_bottom = 0.75f,
    .tensor_content_right = w, .tensor_content_bottom = h,
  };
  std::vector<rgba32f_t> source(w * h, {1, 0, 0, 1});  // red webpage
  std::vector<float> depth(w * h, 0.f);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      if (x >= 16 && x < 48 && y >= 16 && y < 48) {
        source[y * w + x] = x < 32 ? rgba32f_t {0, 1, 0, 1} : rgba32f_t {0, 0, 1, 1};
      }
      if (x < 32) depth[y * w + x] = 1.f;
    }
  }
  {
    std::string error;
    live_v2_warp_fixture_t warp;
    ASSERT_TRUE(warp.initialize(error, warp_shader_e::focus)) << error;
    std::vector<std::byte> bytes;
    ASSERT_TRUE(warp.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t), w, h, source.data(),
      std::vector<float>(w * h), depth, make_live_state(true, true), {}, bytes, error,
      w, h, roi, nullptr, nullptr, true, 1u)) << error;
    const auto out = unpack_rgba32f(bytes);
    for (UINT eye : {0u, w}) {
      auto at = [&](UINT x, UINT y) { return out[y * 2 * w + eye + x]; };
      EXPECT_FLOAT_EQ(at(8, 32).r, 0.f);
      EXPECT_FLOAT_EQ(at(8, 32).a, 1.f);
      EXPECT_NEAR(at(40, 32).b, 1.f, 0.002f);
      EXPECT_NEAR(at(47, 32).r, 0.f, 0.002f);
      EXPECT_NEAR(at(47, 32).b, 1.f, 0.002f);
      EXPECT_FLOAT_EQ(at(24, 32).g, 1.f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, ExecutesAuthenticatedPixelContract) {
  constexpr UINT width = 8u;
  constexpr UINT height = 1u;
  const std::array<float, 4> sentinel_clear {0.91f, 0.13f, 0.77f, 0.42f};
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error)) << error;

  std::vector<rgba32f_t> source(width);
  for (UINT x = 0; x < width; ++x) {
    source[x] = {
      (static_cast<float>(x) + 0.5f) / static_cast<float>(width),
      0.15f + 0.02f * static_cast<float>(x),
      0.8f - 0.03f * static_cast<float>(x),
      1.0f,
    };
  }

  // A valid zero field must preserve the current mono frame independently in both eyes.
  std::vector<std::byte> packed_bytes;
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(width, 0.0f),
    std::vector<float>(width, 0.0f),
    make_live_state(true, true),
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  const auto zero_output = unpack_rgba32f(packed_bytes);
  expect_flat_identity(source, zero_output, width);

  // Positive signed parallax looks up a lower source U in the left eye and a higher source U in
  // the right eye. With an increasing red ramp this directly proves the production eye signs.
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(width, 0.10f),
    std::vector<float>(width, 0.10f),
    make_live_state(true, true),
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  const auto signed_output = unpack_rgba32f(packed_bytes);
  constexpr UINT probe_x = 3u;
  ASSERT_EQ(signed_output.size(), width * 2u);
  EXPECT_LT(signed_output[probe_x].r, zero_output[probe_x].r - 0.08f);
  EXPECT_GT(
    signed_output[width + probe_x].r,
    zero_output[width + probe_x].r + 0.08f
  );

  // Invalid depth retains only the camera, not stale color or geometry. The live renderer must
  // overwrite the sentinel target with the current matched color through flat identity.
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(width, 0.10f),
    std::vector<float>(width, -3.0f),
    make_live_state(false, true),
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  expect_flat_identity(source, unpack_rgba32f(packed_bytes), width);

  // An unknown same-sized state contract is equally untrusted and must fail to deterministic
  // current-color identity rather than retaining whatever happened to be in the target.
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(width, 0.10f),
    std::vector<float>(width, -3.0f),
    make_live_state(true, false),
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  expect_flat_identity(source, unpack_rgba32f(packed_bytes), width);

  // The renderer consumes the compact authorization sealed by state resolve. A missing or
  // corrupt seal must fail to current-color identity without repeating the full camera checksum
  // for every output pixel.
  auto corrupt_authorization_state = make_live_state(true, true);
  corrupt_authorization_state[models::depth_coordinate_v2::renderer_authorization_bits] ^= 1u;
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(width, 0.10f),
    std::vector<float>(width, -3.0f),
    corrupt_authorization_state,
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  expect_flat_identity(source, unpack_rgba32f(packed_bytes), width);

  // The V2 warp is geometry-only. FP16 linear scRGB values, including negative and >1 channels,
  // must pass through byte-for-byte at zero parallax; tone mapping belongs only to model input.
  constexpr rgba16_bits_t scrgb_pixel {
    0xb800u,  // -0.5
    0x3800u,  //  0.5
    0x4400u,  //  4.0
    0x3c00u,  //  1.0
  };
  const std::vector<rgba16_bits_t> scrgb_source(width, scrgb_pixel);
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R16G16B16A16_FLOAT,
    sizeof(rgba16_bits_t),
    width,
    height,
    scrgb_source.data(),
    std::vector<float>(width, 0.0f),
    std::vector<float>(width, -3.0f),
    make_live_state(true, true),
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  const auto scrgb_output = unpack_rgba16(packed_bytes);
  ASSERT_EQ(scrgb_output.size(), width * 2u);
  for (std::size_t index = 0; index < scrgb_output.size(); ++index) {
    EXPECT_EQ(scrgb_output[index], scrgb_pixel) << "packed pixel " << index;
  }
}

TEST(HostSbsV2LiveWarpGpuTest, RoiLocalFieldUsesMinimumSlopeConstrainedOutsideCollar) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT source_width = 512u;
  constexpr UINT depth_width = 64u;
  constexpr UINT depth_height = 32u;
  constexpr float local_parallax = 0.04f;
  constexpr host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f,
    .video_roi_top = 0.25f,
    .video_roi_right = 0.75f,
    .video_roi_bottom = 0.75f,
    .tensor_content_right = depth_width,
    .tensor_content_bottom = depth_height,
  };
  const std::vector<float> positive_field(
    static_cast<std::size_t>(depth_width) * depth_height,
    local_parallax
  );
  const std::vector<float> negative_field(
    positive_field.size(),
    -local_parallax
  );

  const auto effective = [&](const std::vector<float> &field, float u, float v) {
    return sample_effective_parallax(
      field,
      depth_width,
      depth_height,
      u,
      v,
      geometry
    );
  };

  constexpr float roi_width = 0.5f;
  constexpr float expected_full_source_parallax =
    roi_width * local_parallax;
  // ROI-local q is not tapered or otherwise changed. Only the coordinate-unit conversion from
  // local video U to full-source U scales its renderer displacement.
  EXPECT_FLOAT_EQ(effective(positive_field, 0.50f, 0.50f), expected_full_source_parallax);
  EXPECT_FLOAT_EQ(
    effective(positive_field, geometry.video_roi_left, 0.50f),
    expected_full_source_parallax
  );
  EXPECT_FLOAT_EQ(
    effective(positive_field, 0.50f, 0.50f) / roi_width,
    local_parallax
  );
  EXPECT_FLOAT_EQ(
    effective(negative_field, 0.50f, 0.50f),
    -expected_full_source_parallax
  );

  auto narrow_geometry = geometry;
  narrow_geometry.video_roi_left = 0.375f;
  narrow_geometry.video_roi_right = 0.625f;
  EXPECT_FLOAT_EQ(
    sample_effective_parallax(
      positive_field,
      depth_width,
      depth_height,
      0.50f,
      0.50f,
      narrow_geometry
    ),
    0.25f * local_parallax
  );

  // The left/right collar is the fastest continuous decay admitted by the authenticated 0.5
  // row slope. At |p|=0.02 its exact support is 0.04 full-source U beyond either ROI edge.
  constexpr float left_zero =
    geometry.video_roi_left -
    expected_full_source_parallax / v2::max_horizontal_slope;
  constexpr float right_zero =
    geometry.video_roi_right +
    expected_full_source_parallax / v2::max_horizontal_slope;
  EXPECT_NEAR(effective(positive_field, left_zero, 0.50f), 0.0f, 1.0e-7f);
  EXPECT_NEAR(effective(negative_field, left_zero, 0.50f), 0.0f, 1.0e-7f);
  EXPECT_NEAR(effective(positive_field, right_zero, 0.50f), 0.0f, 1.0e-7f);
  EXPECT_FLOAT_EQ(effective(positive_field, left_zero - 0.001f, 0.50f), 0.0f);
  EXPECT_FLOAT_EQ(effective(negative_field, right_zero + 0.001f, 0.50f), 0.0f);
  EXPECT_NEAR(
    effective(positive_field, geometry.video_roi_left - 0.01f, 0.50f),
    expected_full_source_parallax - 0.01f * v2::max_horizontal_slope,
    1.0e-7f
  );
  EXPECT_NEAR(
    effective(negative_field, geometry.video_roi_left - 0.01f, 0.50f),
    -expected_full_source_parallax + 0.01f * v2::max_horizontal_slope,
    1.0e-7f
  );

  // Dense finite differences cover both ROI boundaries and both zero joins. They prove that the
  // local-to-full conversion plus signed collar never exceeds the same global row slope that
  // makes the production fixed-point inverse contractive.
  constexpr float sample_step = 1.0f / 4096.0f;
  for (const auto *field : {&positive_field, &negative_field}) {
    float previous = effective(*field, 0.0f, 0.50f);
    for (float u = sample_step; u <= 1.0f; u += sample_step) {
      const float current = effective(*field, u, 0.50f);
      EXPECT_LE(
        std::abs(current - previous),
        v2::max_horizontal_slope * sample_step + 2.0e-7f
      ) << "u=" << u;
      previous = current;
    }
  }

  // Top/bottom use source-width units just like the producer's vertical shear. With this 2:1
  // tensor-content aspect, 0.02 parallax reaches zero 0.02 source-V outside the edge. A corner
  // spends the horizontal and vertical budgets together, producing the minimum anisotropic diamond.
  constexpr float top_zero = geometry.video_roi_top - 0.02f;
  EXPECT_NEAR(effective(positive_field, 0.50f, top_zero), 0.0f, 1.0e-7f);
  EXPECT_FLOAT_EQ(effective(positive_field, 0.50f, top_zero - 0.001f), 0.0f);
  EXPECT_FLOAT_EQ(effective(positive_field, 0.229f, 0.239f), 0.0f);

  // Run the real GPU shader against a source-U color ramp. The complete packed output must match
  // an independent CPU inverse using the same ROI-local texture and effective collar field.
  constexpr UINT render_height = 1u;
  std::vector<rgba32f_t> source(source_width);
  for (UINT x = 0; x < source_width; ++x) {
    const float u = (static_cast<float>(x) + 0.5f) /
                    static_cast<float>(source_width);
    source[x] = {u, 0.2f + 0.3f * u, 0.8f - 0.2f * u, 1.0f};
  }
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error)) << error;
  std::vector<std::byte> packed_bytes;
  const std::array<float, 4> sentinel_clear {0.91f, 0.13f, 0.77f, 0.42f};
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    source_width,
    render_height,
    source.data(),
    positive_field,
    std::vector<float>(positive_field.size(), 0.0f),
    make_live_state(true, true),
    sentinel_clear,
    packed_bytes,
    error,
    depth_width,
    depth_height,
    geometry
  )) << error;
  const auto packed = unpack_rgba32f(packed_bytes);
  ASSERT_EQ(packed.size(), source_width * 2u);
  for (UINT eye = 0; eye < 2u; ++eye) {
    const float eye_sign = eye == 0u ? -1.0f : 1.0f;
    for (UINT x = 0; x < source_width; ++x) {
      const float destination_u =
        (static_cast<float>(x) + 0.5f) / static_cast<float>(source_width);
      float source_u = destination_u;
      for (int iteration = 0; iteration < 11; ++iteration) {
        source_u = destination_u + eye_sign * sample_effective_parallax(
          positive_field,
          depth_width,
          depth_height,
          source_u,
          0.5f,
          geometry
        );
      }
      const auto expected = sample_linear_clamp(
        source,
        source_width,
        render_height,
        std::clamp(source_u, 0.0f, 1.0f),
        0.5f
      );
      const std::size_t packed_index = eye * source_width + x;
      expect_rgba_near(
        packed[packed_index],
        expected,
        3.0e-5f,
        "ROI collar eye=" + std::to_string(eye) + ", x=" + std::to_string(x)
      );
    }
  }

  constexpr UINT center_x = source_width / 2u - 1u;
  const float center_destination_u =
    (static_cast<float>(center_x) + 0.5f) / static_cast<float>(source_width);
  EXPECT_NEAR(
    (center_destination_u - packed[center_x].r) / roi_width,
    local_parallax,
    4.0e-5f
  );
  EXPECT_NEAR(
    (packed[source_width + center_x].r - center_destination_u) / roi_width,
    local_parallax,
    4.0e-5f
  );
  constexpr UINT identity_x = 48u;
  expect_rgba_near(
    packed[identity_x],
    source[identity_x],
    3.0e-6f,
    "left eye beyond collar"
  );
  expect_rgba_near(
    packed[source_width + identity_x],
    source[identity_x],
    3.0e-6f,
    "right eye beyond collar"
  );
}

TEST(HostSbsV2LiveWarpGpuTest, RoiMapsOnlyTheIntegerTensorContentRectangle) {
  constexpr UINT source_width = 128u;
  constexpr UINT source_height = 64u;
  constexpr UINT depth_width = 64u;
  constexpr UINT depth_height = 32u;
  constexpr host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f,
    .video_roi_top = 0.0f,
    .video_roi_right = 0.75f,
    .video_roi_bottom = 1.0f,
    .tensor_content_left = 16u,
    .tensor_content_top = 0u,
    .tensor_content_right = 48u,
    .tensor_content_bottom = 32u,
  };

  // The synthetic pillarbox is the exact nearest-boundary extension produced by the real map
  // pipeline. A varying interior makes sampling the whole tensor observably wrong even though no
  // invalid padding value is present.
  std::vector<float> field(static_cast<std::size_t>(depth_width) * depth_height);
  for (UINT y = 0u; y < depth_height; ++y) {
    for (UINT x = 0u; x < depth_width; ++x) {
      const UINT content_x = std::clamp(x, 16u, 47u);
      field[static_cast<std::size_t>(y) * depth_width + x] =
        0.004f + 0.006f * static_cast<float>(content_x - 16u) / 31.0f;
    }
  }
  std::vector<rgba32f_t> source(
    static_cast<std::size_t>(source_width) * source_height
  );
  for (UINT y = 0u; y < source_height; ++y) {
    for (UINT x = 0u; x < source_width; ++x) {
      const float u = (static_cast<float>(x) + 0.5f) / source_width;
      const float v = (static_cast<float>(y) + 0.5f) / source_height;
      source[static_cast<std::size_t>(y) * source_width + x] =
        {u, v, 0.25f + 0.5f * u, 1.0f};
    }
  }

  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error)) << error;
  std::vector<std::byte> packed_bytes;
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    source_width,
    source_height,
    source.data(),
    field,
    std::vector<float>(field.size(), 0.0f),
    make_live_state(true, true),
    {0.91f, 0.13f, 0.77f, 0.42f},
    packed_bytes,
    error,
    depth_width,
    depth_height,
    geometry
  )) << error;
  const auto packed = unpack_rgba32f(packed_bytes);
  ASSERT_EQ(packed.size(), source.size() * 2u);
  constexpr UINT y = source_height / 2u;
  const float destination_v = (static_cast<float>(y) + 0.5f) / source_height;
  for (UINT eye = 0u; eye < 2u; ++eye) {
    const float eye_sign = eye == 0u ? -1.0f : 1.0f;
    for (UINT x = 8u; x + 8u < source_width; x += 7u) {
      const float destination_u = (static_cast<float>(x) + 0.5f) / source_width;
      float source_u = destination_u;
      for (int iteration = 0; iteration < 11; ++iteration) {
        source_u = destination_u + eye_sign * sample_effective_parallax(
          field,
          depth_width,
          depth_height,
          source_u,
          destination_v,
          geometry
        );
      }
      const auto expected = sample_linear_clamp(
        source,
        source_width,
        source_height,
        std::clamp(source_u, 0.0f, 1.0f),
        destination_v
      );
      const auto packed_index = static_cast<std::size_t>(y) * source_width * 2u +
                                eye * source_width + x;
      expect_rgba_near(
        packed[packed_index],
        expected,
        4.0e-5f,
        "letterbox content mapping eye=" + std::to_string(eye) +
          ", x=" + std::to_string(x)
      );
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, AdaptiveContinuousCollarSamplesGradientAndPreservesSignedSpill) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT width = 512u;
  constexpr UINT height = 64u;
  constexpr UINT depth_width = 64u;
  constexpr UINT depth_height = 32u;
  constexpr host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f,
    .video_roi_top = 0.25f,
    .video_roi_right = 0.75f,
    .video_roi_bottom = 0.75f,
    .tensor_content_right = depth_width,
    .tensor_content_bottom = depth_height,
  };
  std::vector<rgba32f_t> source(static_cast<std::size_t>(width) * height);
  for (UINT y = 0u; y < height; ++y) {
    for (UINT x = 0u; x < width; ++x) {
      const float u = (static_cast<float>(x) + 0.5f) / width;
      const float v = (static_cast<float>(y) + 0.5f) / height;
      source[static_cast<std::size_t>(y) * width + x] = rgba32f_t {u, v, 3.0f + u - v, 1.0f};
    }
  }
  auto state = make_live_state(true, true);
  state[v2::joint_plane_mode_bits] = 3u;
  state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
  std::string error;
  live_v2_warp_fixture_t color;
  live_v2_warp_fixture_t mapping;
  ASSERT_TRUE(color.initialize(error)) << error;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  for (const float sign : {1.0f, -1.0f}) {
    SCOPED_TRACE(sign);
    const std::vector<float> field(static_cast<std::size_t>(depth_width) * depth_height,
      sign * 0.03125f);
    const auto render = [&](live_v2_warp_fixture_t &fixture) {
      std::vector<std::byte> bytes;
      EXPECT_TRUE(fixture.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t),
        width, height, source.data(), field, field, state, {0.9f, 0.1f, 0.7f, 0.4f},
        bytes, error, depth_width, depth_height, geometry)) << error;
      return bytes;
    };
    const auto pixels = unpack_rgba32f(render(color));
    const auto map_bytes = render(mapping);
    std::vector<float> map(map_bytes.size() / sizeof(float));
    std::memcpy(map.data(), map_bytes.data(), map_bytes.size());
    ASSERT_EQ(map.size(), source.size() * 2u);
    ASSERT_EQ(pixels.size(), map.size());
    const auto at = [&](UINT eye, UINT x, UINT y) {
      return static_cast<std::size_t>(y) * width * 2u + eye * width + x;
    };
    for (UINT eye = 0u; eye < 2u; ++eye) {
      for (UINT y = 0u; y < height; ++y) {
        for (UINT x = 0u; x < width; ++x) {
          const auto index = at(eye, x, y);
          const auto expected = sample_linear_clamp(source, width, height, map[index],
            (static_cast<float>(y) + 0.5f) / height);
          expect_rgba_near(pixels[index], expected, 3.0e-5f, "one full-capture sample");
          // Both signs, horizontal joins, top/bottom joins and their corners. The inverse of
          // a 0.5-Lipschitz row is increasing and has adjacent slope between 2/3 and 2.
          if (x > 0u) {
            const float step = (map[index] - map[index - 1u]) * width;
            EXPECT_GE(step, 0.665f);
            EXPECT_LE(step, 2.001f);
          }
          if (y > 0u) {
            EXPECT_LE(std::abs(map[index] - map[at(eye, x, y - 1u)]),
              2.0f / height + 2.0e-6f);
          }
        }
      }
      for (const UINT x : {32u, 480u}) {
        EXPECT_NEAR(map[at(eye, x, 32u)], (static_cast<float>(x) + 0.5f) / width, 2.0e-7f);
        expect_rgba_near(pixels[at(eye, x, 32u)], source[32u * width + x],
          3.0e-6f, "far outside collar");
      }
      for (const UINT y : {2u, 61u}) {
        EXPECT_NEAR(map[at(eye, 256u, y)], 256.5f / width, 2.0e-7f);
      }
    }
    // The source ROI still projects beyond its rectangle. Near positive geometry moves right
    // in the left eye and left in the right eye; negative geometry has the opposite direction.
    const UINT right_spill_eye = sign > 0.0f ? 0u : 1u;
    const UINT left_spill_eye = 1u - right_spill_eye;
    EXPECT_LT(map[at(right_spill_eye, 386u, 32u)], geometry.video_roi_right);
    EXPECT_GE(map[at(right_spill_eye, 386u, 32u)], geometry.video_roi_left);
    EXPECT_GT(map[at(left_spill_eye, 125u, 32u)], geometry.video_roi_left);
    // The retracted right-side band samples distinct captured browser columns. The old one
    // adjacent-column fill would make every U and ramp color in this interval identical.
    const UINT retract_eye = 1u - right_spill_eye;
    EXPECT_GT(map[at(retract_eye, 378u, 32u)], geometry.video_roi_right);
    for (UINT x = 379u; x < 384u; ++x) {
      EXPECT_GT(map[at(retract_eye, x, 32u)], map[at(retract_eye, x - 1u, 32u)]);
      EXPECT_GT(pixels[at(retract_eye, x, 32u)].r, pixels[at(retract_eye, x - 1u, 32u)].r);
    }
    EXPECT_GT((map[at(retract_eye, 383u, 32u)] - map[at(retract_eye, 378u, 32u)]) * width, 3.0f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, AdaptiveContinuousMaskHasOnlyFiniteImageBoundaryAuthority) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT width = 64u;
  constexpr UINT height = 32u;
  constexpr host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_right = 1.0f,
    .video_roi_bottom = 1.0f,
    .tensor_content_right = width,
    .tensor_content_bottom = height,
  };
  const std::vector<bgra8_t> source(static_cast<std::size_t>(width) * height, {192u,128u,64u,255u});
  const std::vector<float> field(source.size(), 0.03125f);
  auto state = make_live_state(true, true);
  state[v2::joint_plane_mode_bits] = 3u;
  state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
  std::string error;
  live_v2_warp_fixture_t mask;
  live_v2_warp_fixture_t mapping;
  ASSERT_TRUE(mask.initialize(error, warp_shader_e::live_mask)) << error;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  const auto render = [&](live_v2_warp_fixture_t &fixture) {
    std::vector<std::byte> bytes;
    EXPECT_TRUE(fixture.render(DXGI_FORMAT_B8G8R8A8_UNORM, sizeof(bgra8_t),
      width, height, source.data(), field, field, state, {0,0,0,0},
      bytes, error, width, height, geometry)) << error;
    return bytes;
  };
  const auto mask_bytes = render(mask);
  const auto map_bytes = render(mapping);
  std::vector<bgra8_t> encoded(mask_bytes.size() / sizeof(bgra8_t));
  std::vector<float> selected(map_bytes.size() / sizeof(float));
  std::memcpy(encoded.data(), mask_bytes.data(), mask_bytes.size());
  std::memcpy(selected.data(), map_bytes.data(), map_bytes.size());
  ASSERT_EQ(encoded.size(), source.size() * 2u);
  ASSERT_EQ(selected.size(), encoded.size());
  std::size_t boundary_count = 0u;
  for (std::size_t index = 0u; index < encoded.size(); ++index) {
    const bool outside = selected[index] < 0.0f || selected[index] > 1.0f;
    EXPECT_EQ(encoded[index].r, outside ? 255u : 0u);
    EXPECT_EQ(encoded[index].g, 0u);
    EXPECT_EQ(encoded[index].b, 0u);
    EXPECT_EQ(encoded[index].a, 255u);
    boundary_count += outside ? 1u : 0u;
  }
  EXPECT_GT(boundary_count, 0u);
}

TEST(HostSbsV2LiveWarpGpuTest, AdaptiveContinuousRoiUsesDeclaredPaddedFieldEmbedding) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT width = 256u;
  constexpr UINT height = 64u;
  constexpr UINT depth_width = 64u;
  constexpr UINT depth_height = 32u;
  constexpr host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f,
    .video_roi_top = 0.25f,
    .video_roi_right = 0.75f,
    .video_roi_bottom = 0.75f,
    .tensor_content_left = 16u,
    .tensor_content_top = 8u,
    .tensor_content_right = 48u,
    .tensor_content_bottom = 24u,
  };
  // The production sampler maps the real-content rectangle boundary, preserving its native
  // bilinear footprint there. Padding is slope-valid, so a half-tap at that boundary does not
  // fabricate an impossible sign cliff or assert the removed mode3 texel-center clamp.
  std::vector<float> field(static_cast<std::size_t>(depth_width) * depth_height);
  for (UINT y = 0u; y < depth_height; ++y) {
    for (UINT x = 0u; x < depth_width; ++x) {
      field[static_cast<std::size_t>(y) * depth_width + x] =
        0.001f * (static_cast<float>(x) - 31.5f);
    }
  }
  const std::vector<rgba32f_t> source(static_cast<std::size_t>(width) * height,
    {0.25f, 0.5f, 0.75f, 1});
  std::string error;
  live_v2_warp_fixture_t mapping;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  const auto render = [&](std::uint32_t mode, const host_sbs_v2_geometry_t &placement) {
    auto state = make_live_state(true, true);
    state[v2::joint_plane_mode_bits] = mode;
    state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
    std::vector<std::byte> bytes;
    EXPECT_TRUE(mapping.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t),
      width, height, source.data(), field, field, state, {0, 0, 0, 0},
      bytes, error, depth_width, depth_height, placement)) << error;
    return bytes;
  };
  const auto adaptive_bytes = render(3u, geometry);
  ASSERT_EQ(adaptive_bytes.size(), source.size() * 2u * sizeof(float));
  // Declaring padding as real content changes its spatial embedding. Comparing two actual GPU
  // maps makes this observable independently of mode parity and needs no CPU inverse oracle.
  auto wrong_embedding = geometry;
  wrong_embedding.tensor_content_left = 0u;
  wrong_embedding.tensor_content_top = 0u;
  wrong_embedding.tensor_content_right = depth_width;
  wrong_embedding.tensor_content_bottom = depth_height;
  const auto wrong_bytes = render(3u, wrong_embedding);
  ASSERT_EQ(wrong_bytes.size(), adaptive_bytes.size());
  std::vector<float> selected(adaptive_bytes.size() / sizeof(float));
  std::vector<float> wrong(wrong_bytes.size() / sizeof(float));
  std::memcpy(selected.data(), adaptive_bytes.data(), adaptive_bytes.size());
  std::memcpy(wrong.data(), wrong_bytes.data(), wrong_bytes.size());
  float maximum_difference_pixels = 0.0f;
  for (std::size_t index = 0u; index < selected.size(); ++index) {
    maximum_difference_pixels = std::max(maximum_difference_pixels,
      std::abs(selected[index] - wrong[index]) * width);
  }
  EXPECT_GT(maximum_difference_pixels, 1.0f);
}

TEST(HostSbsV2LiveWarpGpuTest, AdaptiveRoiInvalidGeometryAndMissingAuthorityStayIdentity) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT width = 64u;
  constexpr UINT height = 32u;
  constexpr UINT depth_width = 16u;
  constexpr UINT depth_height = 8u;
  constexpr host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f,
    .video_roi_top = 0.25f,
    .video_roi_right = 0.75f,
    .video_roi_bottom = 0.75f,
    .tensor_content_right = depth_width,
    .tensor_content_bottom = depth_height,
  };
  std::vector<rgba32f_t> source(static_cast<std::size_t>(width) * height);
  for (UINT y = 0u; y < height; ++y) {
    for (UINT x = 0u; x < width; ++x) {
      source[static_cast<std::size_t>(y) * width + x] = {
        (static_cast<float>(x) + 0.5f) / width,
        (static_cast<float>(y) + 0.5f) / height,
        0.625f,
        1.0f
      };
    }
  }
  auto state = make_live_state(true, true);
  state[v2::joint_plane_mode_bits] = 3u;
  state[v2::camera_center_integrity_bits] =
    v2::camera_center_integrity_for_state_words(state);
  const std::vector<float> field(static_cast<std::size_t>(depth_width) * depth_height, 0.04f);
  std::string error;
  live_v2_warp_fixture_t color;
  ASSERT_TRUE(color.initialize(error)) << error;
  const auto expect_identity = [&](const host_sbs_v2_geometry_t &tested_geometry, const v2::state_words_t &tested_state) {
    std::vector<std::byte> bytes;
    ASSERT_TRUE(color.render(
      DXGI_FORMAT_R32G32B32A32_FLOAT,
      sizeof(rgba32f_t),
      width,
      height,
      source.data(),
      field,
      field,
      tested_state,
      {0.91f, 0.13f, 0.77f, 0.42f},
      bytes,
      error,
      depth_width,
      depth_height,
      tested_geometry
    )) << error;
    const auto packed = unpack_rgba32f(bytes);
    ASSERT_EQ(packed.size(), source.size() * 2u);
    for (UINT y = 0u; y < height; ++y) {
      for (UINT eye = 0u; eye < 2u; ++eye) {
        for (UINT x = 0u; x < width; ++x) {
          expect_rgba_near(
            packed[static_cast<std::size_t>(y) * width * 2u + eye * width + x],
            source[static_cast<std::size_t>(y) * width + x],
            3.0e-6f,
            "invalid adaptive ROI identity"
          );
        }
      }
    }
  };
  auto invalid = geometry;
  invalid.video_roi_left = std::numeric_limits<float>::quiet_NaN();
  expect_identity(invalid, state);
  invalid = geometry;
  invalid.video_roi_right = 1.125f;
  expect_identity(invalid, state);
  invalid = geometry;
  invalid.video_roi_bottom = invalid.video_roi_top;
  expect_identity(invalid, state);
  invalid = geometry;
  invalid.tensor_content_right = depth_width + 1u;
  expect_identity(invalid, state);
  invalid = geometry;
  invalid.tensor_content_bottom = 0u;
  expect_identity(invalid, state);
  invalid = geometry;
  invalid.video_roi_active = 0.5f;
  expect_identity(invalid, state);
  invalid = geometry;
  invalid.reserved = 1.0f;
  expect_identity(invalid, state);
  auto unauthenticated = state;
  unauthenticated[v2::renderer_authorization_bits] = 0u;
  expect_identity(geometry, unauthenticated);
}

TEST(HostSbsV2LiveWarpGpuTest, CandidateFieldCannotBlurOrAlterLiveColor) {
  constexpr UINT width = 67u;
  constexpr UINT height = 53u;
  const std::array<float, 4> sentinel_clear {0.91f, 0.13f, 0.77f, 0.42f};
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error)) << error;

  // Prime-sized, non-periodic, spatially varying values expose any accidental extra color tap.
  // Negative and >1 values also exercise the active linear-scRGB policy.
  std::vector<rgba32f_t> source(static_cast<std::size_t>(width) * height);
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      source[static_cast<std::size_t>(y) * width + x] = {
        static_cast<float>((17u * x + 29u * y + 3u) % 113u) / 37.0f - 0.8f,
        static_cast<float>((31u * x + 11u * y + 7u) % 127u) / 41.0f - 0.6f,
        static_cast<float>((13u * x + 43u * y + 5u) % 109u) / 35.0f - 0.7f,
        1.0f,
      };
    }
  }

  const std::vector<float> zero_final(source.size(), 0.0f);
  auto render_candidate = [&](const float deviation_source_px) {
    std::vector<std::byte> bytes;
    const std::vector<float> candidate(
      source.size(),
      -deviation_source_px / static_cast<float>(width)
    );
    EXPECT_TRUE(warp.render(
      DXGI_FORMAT_R32G32B32A32_FLOAT,
      sizeof(rgba32f_t),
      width,
      height,
      source.data(),
      zero_final,
      candidate,
      make_live_state(true, true),
      sentinel_clear,
      bytes,
      error
    )) << error;
    return unpack_rgba32f(bytes);
  };

  const auto inactive = render_candidate(0.0f);
  const auto onset = render_candidate(4.0f);
  const auto quarter_response = render_candidate(8.0f);
  const auto active = render_candidate(20.0f);
  const auto saturated = render_candidate(40.0f);
  ASSERT_EQ(inactive.size(), source.size() * 2u);
  ASSERT_EQ(inactive.size(), active.size());
  ASSERT_EQ(inactive.size(), onset.size());
  ASSERT_EQ(inactive.size(), quarter_response.size());
  ASSERT_EQ(active.size(), saturated.size());

  float active_max_difference = 0.0f;
  // smoothstep(4, 20, 8) = smoothstep(0, 1, 0.25) = 0.15625.
  constexpr float expected_quarter_response = 0.15625f;
  for (UINT eye = 0; eye < 2u; ++eye) {
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const std::size_t packed_index =
          static_cast<std::size_t>(y) * width * 2u + eye * width + x;
        const std::size_t source_index = static_cast<std::size_t>(y) * width + x;
        const std::string where =
          "eye=" + std::to_string(eye) + ", x=" + std::to_string(x) +
          ", y=" + std::to_string(y);
        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
        const auto exact_blur = one_tap_reference(
          source, width, height, u, v);
        expect_rgba_near(inactive[packed_index], source[source_index], 3.0e-6f, where);
        expect_rgba_near(onset[packed_index], inactive[packed_index], 3.0e-6f, where);
        // Candidate displacement is diagnostic geometry evidence only. It must not soften or
        // otherwise alter the one-tap live color sample at any deviation magnitude.
        expect_rgba_near(active[packed_index], exact_blur, 1.0e-3f, where);
        expect_rgba_near(saturated[packed_index], exact_blur, 1.0e-3f, where);
        expect_rgba_near(
          quarter_response[packed_index],
          lerp_rgba(inactive[packed_index], exact_blur, expected_quarter_response),
          1.0e-3f,
          where
        );
        active_max_difference = std::max(
          active_max_difference,
          std::abs(active[packed_index].r - inactive[packed_index].r)
        );
      }
    }
  }
  EXPECT_LT(active_max_difference, 3.0e-6f);

  // A negative final-minus-candidate deviation is foreground compression and remains on the
  // exact one-tap path even when its magnitude is above the positive collar threshold.
  std::vector<std::byte> negative_bytes;
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    zero_final,
    std::vector<float>(source.size(), 20.0f / static_cast<float>(width)),
    make_live_state(true, true),
    sentinel_clear,
    negative_bytes,
    error
  )) << error;
  const auto negative = unpack_rgba32f(negative_bytes);
  ASSERT_EQ(negative.size(), inactive.size());
  for (std::size_t index = 0; index < inactive.size(); ++index) {
    expect_rgba_near(negative[index], inactive[index], 3.0e-6f, "negative mask");
  }

  // Validate mask/filter sampling after a real, nonzero inverse warp. A constant one-pixel
  // parallax has an exact inverse: left samples x-1 and right samples x+1.
  const float one_pixel_parallax = 1.0f / static_cast<float>(width);
  std::vector<std::byte> shifted_bytes;
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(source.size(), one_pixel_parallax),
    std::vector<float>(
      source.size(), one_pixel_parallax - 20.0f / static_cast<float>(width)),
    make_live_state(true, true),
    sentinel_clear,
    shifted_bytes,
    error
  )) << error;
  const auto shifted = unpack_rgba32f(shifted_bytes);
  ASSERT_EQ(shifted.size(), inactive.size());
  for (UINT eye = 0; eye < 2u; ++eye) {
    const float eye_sign = eye == 0u ? -1.0f : 1.0f;
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const std::size_t packed_index =
          static_cast<std::size_t>(y) * width * 2u + eye * width + x;
        const float u = std::clamp(
          (static_cast<float>(x) + 0.5f) / static_cast<float>(width) +
            eye_sign * one_pixel_parallax,
          0.0f,
          1.0f
        );
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
        expect_rgba_near(
          shifted[packed_index],
          one_tap_reference(source, width, height, u, v),
          1.5e-3f,
          "nonzero inverse warp"
        );
      }
    }
  }

  // Production binds the depth fields at the smaller DAV2 resolution. Exercise nonconstant
  // geometry and a spatially varying candidate delta so coordinate normalization, bilinear depth
  // sampling, the 11-step inverse, and source-pixel mask scaling are all independently checked.
  constexpr UINT depth_width = 19u;
  constexpr UINT depth_height = 13u;
  std::vector<rgba32f_t> smooth_source(source.size());
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
      const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
      smooth_source[static_cast<std::size_t>(y) * width + x] = {
        0.15f + 0.55f * u + 0.12f * std::sin(12.5663706f * u),
        0.20f + 0.45f * v + 0.10f * std::cos(9.4247780f * v),
        0.10f + 0.30f * u + 0.25f * v +
          0.08f * std::sin(6.2831853f * (u + v)),
        1.0f,
      };
    }
  }
  std::vector<float> final_depth(static_cast<std::size_t>(depth_width) * depth_height);
  std::vector<float> candidate_depth(final_depth.size());
  for (UINT y = 0; y < depth_height; ++y) {
    for (UINT x = 0; x < depth_width; ++x) {
      const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(depth_width);
      const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(depth_height);
      const std::size_t index = static_cast<std::size_t>(y) * depth_width + x;
      final_depth[index] = 0.008f * (u - 0.5f) + 0.003f * (v - 0.5f);
      const float deviation_source_px = 2.0f + 24.0f * u * (1.0f - 0.35f * v);
      candidate_depth[index] =
        final_depth[index] - deviation_source_px / static_cast<float>(width);
    }
  }
  std::vector<std::byte> production_ratio_bytes;
  ASSERT_TRUE(warp.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    smooth_source.data(),
    final_depth,
    candidate_depth,
    make_live_state(true, true),
    sentinel_clear,
    production_ratio_bytes,
    error,
    depth_width,
    depth_height
  )) << error;
  const auto production_ratio = unpack_rgba32f(production_ratio_bytes);
  ASSERT_EQ(production_ratio.size(), inactive.size());
  float production_max_defocus = 0.0f;
  for (UINT eye = 0; eye < 2u; ++eye) {
    const float eye_sign = eye == 0u ? -1.0f : 1.0f;
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const std::size_t packed_index =
          static_cast<std::size_t>(y) * width * 2u + eye * width + x;
        const float destination_u =
          (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
        float source_u = destination_u;
        for (int iteration = 0; iteration < 11; ++iteration) {
          source_u = destination_u + eye_sign * sample_linear_clamp(
            final_depth, depth_width, depth_height, source_u, v);
        }
        source_u = std::clamp(source_u, 0.0f, 1.0f);
        const float final_sample = sample_linear_clamp(
          final_depth, depth_width, depth_height, source_u, v);
        const float candidate_sample = sample_linear_clamp(
          candidate_depth, depth_width, depth_height, source_u, v);
        const float deviation_source_px =
          std::max(final_sample - candidate_sample, 0.0f) * static_cast<float>(width);
        const float response_t = std::clamp((deviation_source_px - 4.0f) / 16.0f, 0.0f, 1.0f);
        const float response = response_t * response_t * (3.0f - 2.0f * response_t);
        const auto center = sample_linear_clamp(
          smooth_source, width, height, source_u, v);
        const auto blur = one_tap_reference(
          smooth_source, width, height, source_u, v);
        production_max_defocus = std::max(
          production_max_defocus,
          std::abs(blur.r - center.r)
        );
        expect_rgba_near(
          production_ratio[packed_index],
          lerp_rgba(center, blur, response),
          8.0e-4f,
          "production depth/color ratio"
        );
      }
    }
  }
  EXPECT_LT(production_max_defocus, 3.0e-6f);
}

TEST(HostSbsV2LiveWarpGpuTest, ExactEarlyExitMatchesUnconditionalElevenIterationsBitForBit) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT source_width = 32u;
  constexpr UINT source_height = 12u;
  constexpr UINT depth_width = 16u;
  constexpr UINT depth_height = 8u;
  const std::array<float, 4> sentinel_clear {0.91f, 0.13f, 0.77f, 0.42f};

  std::vector<bgra8_t> source(
    static_cast<std::size_t>(source_width) * source_height
  );
  for (UINT y = 0; y < source_height; ++y) {
    for (UINT x = 0; x < source_width; ++x) {
      source[static_cast<std::size_t>(y) * source_width + x] = {
        static_cast<std::uint8_t>((17u * x + 31u * y + 11u) & 0xffu),
        static_cast<std::uint8_t>((47u * x + 13u * y + 23u) & 0xffu),
        static_cast<std::uint8_t>((29u * x + 53u * y + 37u) & 0xffu),
        0xffu,
      };
    }
  }

  const std::size_t depth_elements =
    static_cast<std::size_t>(depth_width) * depth_height;
  const std::vector<float> zero_field(depth_elements, 0.0f);
  const std::vector<float> constant_field(depth_elements, 0.011f);
  std::vector<float> complex_field(depth_elements);
  std::vector<float> worst_slope_field(depth_elements);
  for (UINT y = 0; y < depth_height; ++y) {
    for (UINT x = 0; x < depth_width; ++x) {
      const float u = (static_cast<float>(x) + 0.5f) /
        static_cast<float>(depth_width);
      const float v = (static_cast<float>(y) + 0.5f) /
        static_cast<float>(depth_height);
      complex_field[static_cast<std::size_t>(y) * depth_width + x] =
        0.014f * (u - 0.5f) + 0.005f * (v - 0.5f) +
        0.002f * std::sin(6.2831853f * (u + v));
      worst_slope_field[static_cast<std::size_t>(y) * depth_width + x] =
        std::clamp(0.5f * (u - 0.5f), -0.04f, 0.04f);
    }
  }

  host_sbs_v2_geometry_t roi_geometry {};
  roi_geometry.video_roi_active = 1.0f;
  roi_geometry.video_roi_left = 0.1875f;
  roi_geometry.video_roi_top = 1.0f / 6.0f;
  roi_geometry.video_roi_right = 0.8125f;
  roi_geometry.video_roi_bottom = 5.0f / 6.0f;
  roi_geometry.tensor_content_left = 2u;
  roi_geometry.tensor_content_top = 1u;
  roi_geometry.tensor_content_right = 14u;
  roi_geometry.tensor_content_bottom = 7u;

  live_v2_warp_fixture_t live_main;
  live_v2_warp_fixture_t live_main_reference;
  live_v2_warp_fixture_t live_mapping;
  live_v2_warp_fixture_t live_mapping_reference;
  live_v2_warp_fixture_t direct_main;
  live_v2_warp_fixture_t direct_main_reference;
  live_v2_warp_fixture_t direct_mapping;
  live_v2_warp_fixture_t direct_mapping_reference;
  std::string error;
  ASSERT_TRUE(live_main.initialize(error, warp_shader_e::live_main)) << error;
  ASSERT_TRUE(live_main_reference.initialize(
    error, warp_shader_e::live_main, true
  )) << error;
  ASSERT_TRUE(live_mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  ASSERT_TRUE(live_mapping_reference.initialize(
    error, warp_shader_e::live_mapping, true
  )) << error;
  ASSERT_TRUE(direct_main.initialize(error, warp_shader_e::direct_main)) << error;
  ASSERT_TRUE(direct_main_reference.initialize(
    error, warp_shader_e::direct_main, true
  )) << error;
  ASSERT_TRUE(direct_mapping.initialize(
    error, warp_shader_e::direct_mapping
  )) << error;
  ASSERT_TRUE(direct_mapping_reference.initialize(
    error, warp_shader_e::direct_mapping, true
  )) << error;

  const auto compare_exact_and_reference = [&] (
    live_v2_warp_fixture_t &exact,
    live_v2_warp_fixture_t &reference,
    const std::vector<float> &field,
    const host_sbs_v2_geometry_t &geometry,
    const std::string &where,
    const std::uint32_t mode = v2::adaptive_policy_id
  ) {
    SCOPED_TRACE(where);
    auto state = make_live_state(true, true);
    state[v2::joint_plane_mode_bits] = mode;
    state[v2::camera_center_integrity_bits] = v2::camera_center_integrity_for_state_words(state);
    std::vector<std::byte> exact_bytes;
    std::vector<std::byte> reference_bytes;
    ASSERT_TRUE(exact.render(
      DXGI_FORMAT_B8G8R8A8_UNORM,
      sizeof(bgra8_t),
      source_width,
      source_height,
      source.data(),
      field,
      zero_field,
      state,
      sentinel_clear,
      exact_bytes,
      error,
      depth_width,
      depth_height,
      geometry
    )) << error;
    ASSERT_TRUE(reference.render(
      DXGI_FORMAT_B8G8R8A8_UNORM,
      sizeof(bgra8_t),
      source_width,
      source_height,
      source.data(),
      field,
      zero_field,
      state,
      sentinel_clear,
      reference_bytes,
      error,
      depth_width,
      depth_height,
      geometry
    )) << error;
    EXPECT_EQ(exact_bytes, reference_bytes);
  };

  // Compare both the packed color and the R32 inverse coordinate. The R32 mapping witnesses
  // coordinate bits directly, so a texture sample cannot hide a difference at a flat color or
  // within one bilinear footprint. Zero and constant fields settle early; the spatial field
  // exercises ordinary varying geometry, and the clamped 0.5-slope ramp covers the authenticated
  // worst contraction where the hard 11-step cap remains necessary.
  const std::array<std::pair<const char *, const std::vector<float> *>, 4>
    signed_fields {{
      {"zero", &zero_field},
      {"constant", &constant_field},
      {"complex", &complex_field},
      {"worst-slope", &worst_slope_field},
    }};
  for (const auto &[name, field] : signed_fields) {
    compare_exact_and_reference(
      live_main,
      live_main_reference,
      *field,
      host_sbs_v2_geometry_t {},
      std::string("live full packed ") + name
    );
    compare_exact_and_reference(
      live_mapping,
      live_mapping_reference,
      *field,
      host_sbs_v2_geometry_t {},
      std::string("live full mapping ") + name
    );
    compare_exact_and_reference(
      live_main,
      live_main_reference,
      *field,
      roi_geometry,
      std::string("live ROI packed ") + name
    );
    compare_exact_and_reference(
      live_mapping,
      live_mapping_reference,
      *field,
      roi_geometry,
      std::string("live ROI mapping ") + name
    );
  }

  for (const auto &[name, field] : signed_fields) {
    compare_exact_and_reference(live_main, live_main_reference, *field,
      host_sbs_v2_geometry_t {}, std::string("mode3 full packed ") + name, 3u);
    compare_exact_and_reference(live_mapping, live_mapping_reference, *field,
      host_sbs_v2_geometry_t {}, std::string("mode3 full mapping ") + name, 3u);
    compare_exact_and_reference(live_main, live_main_reference, *field,
      roi_geometry, std::string("mode3 ROI packed ") + name, 3u);
    compare_exact_and_reference(live_mapping, live_mapping_reference, *field,
      roi_geometry, std::string("mode3 ROI mapping ") + name, 3u);
  }

  const auto direct_encode = [] (const std::vector<float> &field) {
    std::vector<float> encoded(field.size());
    for (std::size_t index = 0; index < field.size(); ++index) {
      encoded[index] = 0.5f + field[index] /
        (2.0f * v2::direct_container_limit);
    }
    return encoded;
  };
  for (const auto &[name, signed_field] : signed_fields) {
    const auto encoded_field = direct_encode(*signed_field);
    compare_exact_and_reference(
      direct_main,
      direct_main_reference,
      encoded_field,
      host_sbs_v2_geometry_t {},
      std::string("direct packed ") + name
    );
    compare_exact_and_reference(
      direct_mapping,
      direct_mapping_reference,
      encoded_field,
      host_sbs_v2_geometry_t {},
      std::string("direct mapping ") + name
    );
  }
}

TEST(HostSbsV2LiveWarpGpuTest, GeometryFastPathPreservesDormantAndFailFlatSemantics) {
  constexpr UINT source_width = 32u;
  constexpr UINT source_height = 8u;
  constexpr UINT depth_width = 16u;
  constexpr UINT depth_height = 8u;
  const std::size_t depth_elements =
    static_cast<std::size_t>(depth_width) * depth_height;
  const std::vector<float> parallax(depth_elements, 0.011f);
  const std::vector<float> candidate(depth_elements, 0.0f);
  std::vector<bgra8_t> source(
    static_cast<std::size_t>(source_width) * source_height
  );
  for (UINT y = 0u; y < source_height; ++y) {
    for (UINT x = 0u; x < source_width; ++x) {
      source[static_cast<std::size_t>(y) * source_width + x] = {
        static_cast<std::uint8_t>((17u * x + 31u * y + 11u) & 0xffu),
        static_cast<std::uint8_t>((47u * x + 13u * y + 23u) & 0xffu),
        static_cast<std::uint8_t>((29u * x + 53u * y + 37u) & 0xffu),
        0xffu,
      };
    }
  }

  host_sbs_v2_geometry_t valid_roi {};
  valid_roi.video_roi_active = 1.0f;
  valid_roi.video_roi_left = 0.1875f;
  valid_roi.video_roi_top = 0.125f;
  valid_roi.video_roi_right = 0.8125f;
  valid_roi.video_roi_bottom = 0.875f;
  valid_roi.tensor_content_left = 2u;
  valid_roi.tensor_content_top = 1u;
  valid_roi.tensor_content_right = 14u;
  valid_roi.tensor_content_bottom = 7u;

  struct geometry_case_t {
    const char *name;
    host_sbs_v2_geometry_t geometry;
    bool full_warp;
    bool flat_identity;
  };
  std::array<geometry_case_t, 12u> cases;
  cases[0] = {"valid full", host_sbs_v2_geometry_t {}, true, false};
  auto dormant_malformed = host_sbs_v2_geometry_t {};
  dormant_malformed.video_roi_active = std::bit_cast<float>(0x80000000u);
  dormant_malformed.reserved = std::bit_cast<float>(0x80000000u);
  dormant_malformed.video_roi_left = std::numeric_limits<float>::quiet_NaN();
  dormant_malformed.video_roi_top = std::numeric_limits<float>::infinity();
  dormant_malformed.video_roi_right = -std::numeric_limits<float>::infinity();
  dormant_malformed.video_roi_bottom = std::numeric_limits<float>::quiet_NaN();
  dormant_malformed.tensor_content_left = UINT32_MAX;
  dormant_malformed.tensor_content_top = UINT32_MAX;
  dormant_malformed.tensor_content_right = 0u;
  dormant_malformed.tensor_content_bottom = 0u;
  cases[1] = {"dormant malformed signed-zero full", dormant_malformed, true, false};
  cases[2] = {"valid ROI", valid_roi, false, false};
  auto invalid_mode = valid_roi;
  invalid_mode.video_roi_active = 0.5f;
  cases[3] = {"invalid mode", invalid_mode, false, true};
  auto invalid_mode_nan = valid_roi;
  invalid_mode_nan.video_roi_active = std::numeric_limits<float>::quiet_NaN();
  cases[4] = {"invalid mode NaN", invalid_mode_nan, false, true};
  auto invalid_reserved = valid_roi;
  invalid_reserved.reserved = std::numeric_limits<float>::quiet_NaN();
  cases[5] = {"invalid reserved NaN", invalid_reserved, false, true};
  auto invalid_roi_nan = valid_roi;
  invalid_roi_nan.video_roi_left = std::numeric_limits<float>::quiet_NaN();
  cases[6] = {"invalid ROI NaN", invalid_roi_nan, false, true};
  auto invalid_roi_inf = valid_roi;
  invalid_roi_inf.video_roi_bottom = std::numeric_limits<float>::infinity();
  cases[7] = {"invalid ROI infinity", invalid_roi_inf, false, true};
  auto invalid_roi_bounds = valid_roi;
  invalid_roi_bounds.video_roi_left = -0.01f;
  invalid_roi_bounds.video_roi_right = 1.01f;
  cases[8] = {"invalid ROI bounds", invalid_roi_bounds, false, true};
  auto invalid_roi_degenerate = valid_roi;
  invalid_roi_degenerate.video_roi_right = invalid_roi_degenerate.video_roi_left;
  cases[9] = {"invalid ROI degenerate", invalid_roi_degenerate, false, true};
  auto invalid_content_degenerate = valid_roi;
  invalid_content_degenerate.tensor_content_right =
    invalid_content_degenerate.tensor_content_left;
  cases[10] = {
    "invalid content degenerate", invalid_content_degenerate, false, true
  };
  auto invalid_content_extent = valid_roi;
  invalid_content_extent.tensor_content_right = depth_width + 1u;
  invalid_content_extent.tensor_content_bottom = UINT32_MAX;
  cases[11] = {"invalid content extent", invalid_content_extent, false, true};

  std::string error;
  live_v2_warp_fixture_t main_warp;
  live_v2_warp_fixture_t mapping_warp;
  ASSERT_TRUE(main_warp.initialize(error, warp_shader_e::live_main)) << error;
  ASSERT_TRUE(mapping_warp.initialize(error, warp_shader_e::live_mapping)) << error;
  const auto state = make_live_state(true, true);
  const std::array<float, 4> sentinel_clear {0.91f, 0.13f, 0.77f, 0.42f};
  const auto render_case = [&] (
    live_v2_warp_fixture_t &warp,
    const host_sbs_v2_geometry_t &geometry
  ) {
    std::vector<std::byte> bytes;
    EXPECT_TRUE(warp.render(
      DXGI_FORMAT_B8G8R8A8_UNORM,
      sizeof(bgra8_t),
      source_width,
      source_height,
      source.data(),
      parallax,
      candidate,
      state,
      sentinel_clear,
      bytes,
      error,
      depth_width,
      depth_height,
      geometry
    )) << error;
    return bytes;
  };

  const auto full_main = render_case(main_warp, cases[0].geometry);
  const auto full_mapping = render_case(mapping_warp, cases[0].geometry);
  const auto roi_main = render_case(main_warp, valid_roi);
  const auto roi_mapping = render_case(mapping_warp, valid_roi);
  const auto identity_main = render_case(main_warp, invalid_mode);
  const auto identity_mapping = render_case(mapping_warp, invalid_mode);
  ASSERT_FALSE(full_main.empty());
  ASSERT_FALSE(full_mapping.empty());
  EXPECT_NE(full_main, identity_main);
  EXPECT_NE(full_mapping, identity_mapping);
  EXPECT_NE(roi_main, identity_main);
  EXPECT_NE(roi_mapping, identity_mapping);

  for (const auto &test_case : cases) {
    SCOPED_TRACE(test_case.name);
    const auto actual_main = render_case(main_warp, test_case.geometry);
    const auto actual_mapping = render_case(mapping_warp, test_case.geometry);
    if (test_case.full_warp) {
      EXPECT_EQ(actual_main, full_main);
      EXPECT_EQ(actual_mapping, full_mapping);
    } else if (test_case.flat_identity) {
      EXPECT_EQ(actual_main, identity_main);
      EXPECT_EQ(actual_mapping, identity_mapping);
    } else {
      EXPECT_EQ(actual_main, roi_main);
      EXPECT_EQ(actual_mapping, roi_mapping);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, FullFrameBytecodeSkipsTheRoiDimensionQuery) {
  const auto shader_path = std::filesystem::path(SUNSHINE_SHADERS_DIR) /
    "sbs_reprojection_v2_live_ps.hlsl";
  ComPtr<ID3DBlob> bytecode;
  ComPtr<ID3DBlob> errors;
  auto status = D3DCompileFromFile(
    shader_path.c_str(),
    nullptr,
    D3D_COMPILE_STANDARD_FILE_INCLUDE,
    "main_ps",
    "ps_5_0",
    D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
    0,
    &bytecode,
    &errors
  );
  ASSERT_TRUE(SUCCEEDED(status) && bytecode) << (errors ?
    static_cast<const char *>(errors->GetBufferPointer()) : "compile failed");
  ComPtr<ID3DBlob> disassembly;
  ASSERT_TRUE(SUCCEEDED(D3DDisassemble(
    bytecode->GetBufferPointer(), bytecode->GetBufferSize(), 0, nullptr, &disassembly
  )));
  const std::string assembly(
    static_cast<const char *>(disassembly->GetBufferPointer()),
    disassembly->GetBufferSize()
  );
  std::vector<std::string> lines;
  std::istringstream stream(assembly);
  for (std::string line; std::getline(stream, line);) {
    const auto first = line.find_first_not_of(" \t\r");
    const auto last = line.find_last_not_of(" \t\r");
    lines.push_back(first == std::string::npos ?
      std::string {} : line.substr(first, last - first + 1u));
  }
  std::size_t active_compare = std::string::npos;
  std::string active_zero_register;
  for (std::size_t index = 0u; index < lines.size(); ++index) {
    const auto &line = lines[index];
    if (line.starts_with("eq ") && line.find("cb2[0].z") != std::string::npos &&
        line.find("l(0.000000, 1.000000") != std::string::npos) {
      const auto destination_end = line.find(',');
      ASSERT_NE(destination_end, std::string::npos);
      const auto destination = line.substr(3u, destination_end - 3u);
      const auto component = destination.find('.');
      ASSERT_NE(component, std::string::npos);
      ASSERT_GT(destination.size(), component + 1u);
      active_zero_register = destination.substr(0u, component + 1u) +
        destination[component + 1u];
      active_compare = index;
      break;
    }
  }
  ASSERT_NE(active_compare, std::string::npos);

  std::size_t full_branch = std::string::npos;
  for (std::size_t index = active_compare + 1u; index < lines.size(); ++index) {
    if (lines[index] == "if_nz " + active_zero_register) {
      full_branch = index;
      break;
    }
  }
  ASSERT_NE(full_branch, std::string::npos);
  int branch_depth = 0;
  bool roi_else = false;
  std::size_t full_resinfo = 0u;
  std::size_t roi_resinfo = 0u;
  std::size_t source_resinfo = 0u;
  std::size_t full_source_resinfo = 0u;
  std::size_t base_divisions = 0u;
  std::size_t full_base_samples = 0u;
  std::size_t roi_base_samples = 0u;
  for (std::size_t index = full_branch; index < lines.size(); ++index) {
    const auto &line = lines[index];
    if (line.starts_with("if_") || line.starts_with("loop")) {
      ++branch_depth;
    } else if (line == "else" && branch_depth == 1) {
      roi_else = true;
    } else if (line == "endif" || line == "endloop") {
      --branch_depth;
      if (branch_depth == 0) break;
    }
    base_divisions += line.starts_with("div ") ? 1u : 0u;
    if (line.starts_with("sample_l") && line.find("t1.") != std::string::npos) {
      if (roi_else) {
        ++roi_base_samples;
      } else {
        ++full_base_samples;
      }
    }
    if (line.find("resinfo") != std::string::npos &&
        line.find("t1.") != std::string::npos) {
      if (roi_else) {
        ++roi_resinfo;
      } else {
        ++full_resinfo;
      }
    }
    if (line.find("resinfo") != std::string::npos &&
        line.find("t0.") != std::string::npos) {
      ++source_resinfo;
      full_source_resinfo += roi_else ? 0u : 1u;
    }
  }
  EXPECT_TRUE(roi_else);
  EXPECT_EQ(full_resinfo, 0u);
  EXPECT_EQ(roi_resinfo, 1u);
  EXPECT_EQ(full_source_resinfo, 0u);
  EXPECT_EQ(source_resinfo, 0u);
  // Inspect the ordinary Base inverse. Current-glyph authority and display/HDR
  // revocation belong to the separately tested shared subtitle renderer.
  EXPECT_LE(base_divisions, 8u);
  EXPECT_GE(full_base_samples, 1u);
  EXPECT_LE(full_base_samples, 11u);
  EXPECT_GE(roi_base_samples, 1u);
  EXPECT_LE(roi_base_samples, 11u);
}

TEST(HostSbsV2LiveWarpGpuTest, OrdinaryShaderBytecodeHasNoSubtitleBindings) {
  namespace fs = std::filesystem;
  for (const auto &[file, entry] : {
         std::pair {"sbs_reprojection_v2_live_ps.hlsl", "main_ps"},
         std::pair {"sbs_reprojection_v2_diagnostics_ps.hlsl", "mapping_ps"},
         std::pair {"sbs_reprojection_v2_diagnostics_ps.hlsl", "mask_ps"},
         std::pair {"sbs_reprojection_v2_p010_y_ps.hlsl", "main_p010_y_ps"},
       }) {
    SCOPED_TRACE(std::string(file) + ":" + entry);
    ComPtr<ID3DBlob> bytecode, errors;
    const auto status = D3DCompileFromFile((fs::path(SUNSHINE_SHADERS_DIR) / file).c_str(),
      nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, "ps_5_0",
      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &bytecode, &errors);
    ASSERT_TRUE(SUCCEEDED(status) && bytecode) << (errors ?
      static_cast<const char *>(errors->GetBufferPointer()) : "ordinary shader compile failed");
    ComPtr<ID3D11ShaderReflection> reflection;
    ASSERT_TRUE(SUCCEEDED(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
      IID_ID3D11ShaderReflection, reinterpret_cast<void **>(reflection.GetAddressOf()))));
    D3D11_SHADER_DESC desc {};
    ASSERT_TRUE(SUCCEEDED(reflection->GetDesc(&desc)));
    for (UINT i = 0u; i < desc.BoundResources; ++i) {
      D3D11_SHADER_INPUT_BIND_DESC resource {};
      ASSERT_TRUE(SUCCEEDED(reflection->GetResourceBindingDesc(i, &resource)));
      if (resource.Type == D3D_SIT_CBUFFER) {
        EXPECT_NE(resource.BindPoint, 3u) << resource.Name;
      } else if (resource.Type != D3D_SIT_SAMPLER) {
        // Only the ordinary scene and the sparse eye fields are visible to
        // the inverse. No matte, reference colour or text identity may leak in.
        constexpr UINT eyes = models::host_sbs_eye_field::pixel_slot;
        const std::string_view name {resource.Name};
        EXPECT_TRUE(resource.BindPoint < 3u ||
                    (resource.BindPoint == eyes - 2u && name == "NativeRows" && resource.Dimension == D3D_SRV_DIMENSION_BUFFER) ||
                    (resource.BindPoint == eyes - 1u && name == "SceneEyes" && resource.Dimension == D3D_SRV_DIMENSION_TEXTURE2D) ||
                    (resource.BindPoint == eyes && name == "EyeParallax" && resource.Dimension == D3D_SRV_DIMENSION_TEXTURE2D))
          << resource.Name;
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, IndependentFlatShaderIgnoresV2Geometry) {
  constexpr UINT width = 8u;
  constexpr UINT height = 1u;
  const std::array<float, 4> sentinel_clear {0.91f, 0.13f, 0.77f, 0.42f};
  std::string error;
  live_v2_warp_fixture_t flat;
  ASSERT_TRUE(flat.initialize(error, warp_shader_e::flat_main)) << error;

  std::vector<rgba32f_t> source(width);
  for (UINT x = 0; x < width; ++x) {
    source[x] = {
      (static_cast<float>(x) + 0.5f) / static_cast<float>(width),
      0.2f,
      0.7f,
      1.0f,
    };
  }
  std::vector<std::byte> packed_bytes;
  ASSERT_TRUE(flat.render(
    DXGI_FORMAT_R32G32B32A32_FLOAT,
    sizeof(rgba32f_t),
    width,
    height,
    source.data(),
    std::vector<float>(width, 0.4f),
    std::vector<float>(width, -3.0f),
    make_live_state(true, true),
    sentinel_clear,
    packed_bytes,
    error
  )) << error;
  expect_flat_identity(source, unpack_rgba32f(packed_bytes), width);
}


TEST(HostSbsV2LiveWarpGpuTest, OrdinaryRendererUsesBaseWithValidSubtitleInputs) {
  constexpr UINT width = 128u, height = 4u, row = 2u, glyph_x = 64u;
  const auto state = make_live_state(true, true);
  const std::vector<float> base(width * height, -2.0f / width);
  std::vector<rgba32f_t> source(width * height, {0.0f, 0.0f, 0.0f, 1.0f});
  source[row * width + glyph_x] = {1.0f, 1.0f, 1.0f, 1.0f};
  std::string error;
  live_v2_warp_fixture_t color, mapping, flat;
  ASSERT_TRUE(color.initialize(error)) << error;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  ASSERT_TRUE(flat.initialize(error, warp_shader_e::flat_main)) << error;
  const auto render = [&](live_v2_warp_fixture_t &fixture, const subtitle_inputs_t *subtitle) {
    std::vector<std::byte> output;
    EXPECT_TRUE(fixture.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t),
      width, height, source.data(), base, base, state, {}, output, error,
      0u, 0u, {}, subtitle)) << error;
    return output;
  };
  const auto base_color = render(color, nullptr), base_map = render(mapping, nullptr);
  EXPECT_NE(base_color, render(flat, nullptr)) << "Usable Base depth must survive without subtitle rendering";
  auto subtitle = make_subtitle_inputs(width, height, state);
  subtitle.matte[row * width + glyph_x] = 1u;
  subtitle.snapshot[row * width + glyph_x] = {0x3c00u, 0x3c00u, 0x3c00u, 0x3c00u};
  EXPECT_EQ(render(color, &subtitle), base_color);
  EXPECT_EQ(render(mapping, &subtitle), base_map);
}

TEST(HostSbsV2LiveWarpGpuTest, OrdinaryRendererIgnoresInvalidSubtitleInputs) {
  constexpr UINT width = 128u, height = 4u, row = 2u, glyph_x = 64u;
  const auto state = make_live_state(true, true);
  const std::array<float, 4> clear {};
  const std::vector<float> base(width * height, -2.0f / width);
  std::vector<rgba32f_t> source(width * height, {0.0f, 0.0f, 0.0f, 1.0f});
  source[row * width + glyph_x] = {1.0f, 1.0f, 1.0f, 1.0f};
  auto original = make_subtitle_inputs(width, height, state);
  original.matte[row * width + glyph_x] = 1u;
  original.snapshot[row * width + glyph_x] = {0x3c00u, 0x3c00u, 0x3c00u, 0x3c00u};
  std::string error;
  live_v2_warp_fixture_t color, mapping;
  ASSERT_TRUE(color.initialize(error)) << error;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  const auto render = [&](live_v2_warp_fixture_t &fixture, const subtitle_inputs_t *subtitle) {
    std::vector<std::byte> output;
    EXPECT_TRUE(fixture.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t),
      width, height, source.data(), base, base, state, clear, output, error,
      0u, 0u, {}, subtitle)) << error;
    return output;
  };
  for (UINT fault = 0u; fault < 12u; ++fault) {
    SCOPED_TRACE(fault);
    auto subtitle = original;
    source[row * width + glyph_x] = {1.0f, 1.0f, 1.0f, 1.0f};
    switch (fault) {
      case 0u: subtitle.constants.enabled = 0u; break;
      case 1u: subtitle.identity[26] = 0u; break;
      case 2u: subtitle.identity[2] = 0u; break;
      case 3u: subtitle.identity[3] ^= 1u; break;
      case 4u: subtitle.constants.analysis_generation_low ^= 1u; break;
      case 5u: subtitle.identity[20] ^= 1u; break;
      case 6u: subtitle.snapshot[row * width + glyph_x].a = 0u; break;
      case 7u: subtitle.identity[22] ^= 1u; break;
      case 8u: subtitle.identity[24] = 1u; break;
      case 9u: subtitle.identity[24] = 0u; break;
      case 10u: subtitle.matte[row * width + glyph_x] = 0u; break;
      case 11u: source[row * width + glyph_x] = {0.2f, 0.0f, 0.0f, 1.0f}; break;
    }
    EXPECT_EQ(render(color, &subtitle), render(color, nullptr));
    EXPECT_EQ(render(mapping, &subtitle), render(mapping, nullptr));
  }
}

TEST(HostSbsV2LiveWarpGpuTest, OrdinaryRoiRendererIgnoresSubtitleCropAndPlane) {
  constexpr UINT width = 128u, height = 16u, field_width = 16u, field_height = 4u;
  constexpr UINT glyph_x = 64u, glyph_y = 10u;
  const auto state = make_live_state(true, true);
  const std::vector<float> base(field_width * field_height, 0.025f);
  std::vector<rgba32f_t> source(width * height, {0.0f, 0.0f, 0.0f, 1.0f});
  source[glyph_y * width + glyph_x] = {1.0f, 1.0f, 1.0f, 1.0f};
  host_sbs_v2_geometry_t geometry {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f, .video_roi_top = 0.25f,
    .video_roi_right = 0.75f, .video_roi_bottom = 0.75f,
    .tensor_content_right = field_width, .tensor_content_bottom = field_height,
  };
  auto subtitle = make_subtitle_inputs(64u, 8u, state, field_width, field_height);
  subtitle.constants.source_left = 32u;
  subtitle.constants.source_top = 4u;
  subtitle.height = 4u;
  subtitle.identity[10u] = 4u;
  subtitle.identity[11u] = 4u;
  subtitle.matte.resize(64u * 4u);
  subtitle.snapshot.resize(64u * 4u);
  const auto native_index = (glyph_y - 8u) * 64u + (glyph_x - 32u);
  subtitle.matte[native_index] = 1u;
  subtitle.snapshot[native_index] = {0x3c00u, 0x3c00u, 0x3c00u, 0x3c00u};
  std::string error;
  live_v2_warp_fixture_t color, mapping;
  ASSERT_TRUE(color.initialize(error)) << error;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::live_mapping)) << error;
  const auto render = [&](live_v2_warp_fixture_t &fixture, const subtitle_inputs_t *input) {
    std::vector<std::byte> bytes;
    EXPECT_TRUE(fixture.render(DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(rgba32f_t),
      width, height, source.data(), base, base, state, {}, bytes, error,
      field_width, field_height, geometry, input)) << error;
    return bytes;
  };
  EXPECT_EQ(render(color, &subtitle), render(color, nullptr));
  EXPECT_EQ(render(mapping, &subtitle), render(mapping, nullptr));
}

TEST(HostSbsV2LiveWarpGpuTest, OrdinaryRendererIgnoresSubtitleSnapshotsInEveryColourMode) {
  constexpr UINT width = 128u, height = 2u, glyph_x = 64u, row = 1u;
  const auto state = make_live_state(true, true);
  const std::vector<float> base(width * height, -2.0f / width);
  std::string error;
  live_v2_warp_fixture_t warp;
  ASSERT_TRUE(warp.initialize(error)) << error;
  for (UINT mode = 0u; mode < 3u; ++mode) {
    SCOPED_TRACE(mode);
    auto subtitle = make_subtitle_inputs(width, height, state);
    subtitle.constants.color_mode = mode;
    // For encoded SDR, native .5 stays .5. Linear .5 and scRGB1 both map to
    // display-sRGB OETF(.5), whose stored FP16 is 0x39e2.
    const std::uint16_t native = mode == 2u ? 0x3c00u : 0x3800u;
    const std::uint16_t display = mode == 0u ? 0x3800u : 0x39e2u;
    std::vector<rgba16_bits_t> source(width * height, {0u, 0u, 0u, 0x3c00u});
    source[row * width + glyph_x] = {native, native, native, 0x3c00u};
    subtitle.matte[row * width + glyph_x] = 1u;
    subtitle.snapshot[row * width + glyph_x] = {display, display, display, 0x3c00u};
    std::vector<std::byte> bytes;
    ASSERT_TRUE(warp.render(DXGI_FORMAT_R16G16B16A16_FLOAT, sizeof(rgba16_bits_t),
      width, height, source.data(), base, base, state, {}, bytes, error,
      0u, 0u, {}, &subtitle)) << error;
    std::vector<std::byte> baseline;
    ASSERT_TRUE(warp.render(DXGI_FORMAT_R16G16B16A16_FLOAT, sizeof(rgba16_bits_t),
      width, height, source.data(), base, base, state, {}, baseline, error)) << error;
    EXPECT_EQ(bytes, baseline);
  }
}

// Small GPU-reference checks, independent of authored segmentation or scores.
