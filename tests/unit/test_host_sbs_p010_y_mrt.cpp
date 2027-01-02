/**
 * @file tests/unit/test_host_sbs_p010_y_mrt.cpp
 * @brief Exact D3D11-WARP parity checks for the optional Host SBS HDR luma MRT.
 */
#include "../tests_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/eye_field.h>
#include <src/host_sbs/shader_cache.h>
#include <src/host_sbs/v2_geometry.h>
#include <src/host_sbs/subtitle_render.h>
#include <src/platform/windows/host_sbs_pipeline.h>
#include <src/video_colorspace.h>
#include <tests/fixtures/host_sbs_depth_state.h>
#include <tests/fixtures/host_sbs_draw_fields.h>

namespace {
  using Microsoft::WRL::ComPtr;
  using host_sbs_test::draw_fields_t;
  using models::host_sbs_v2_geometry_t;

  struct rgba16_bits_t {
    std::uint16_t r;
    std::uint16_t g;
    std::uint16_t b;
    std::uint16_t a;

    bool operator==(const rgba16_bits_t &) const = default;
  };

  struct rotate_constants_t {
    std::int32_t rotate_texture_steps = 0;
    std::array<std::int32_t, 3> padding {};
  };

  static_assert(sizeof(rotate_constants_t) == 16u);

  std::string hresult_string(const HRESULT status) {
    std::ostringstream text;
    text << "0x" << std::hex << std::uppercase
         << static_cast<std::uint32_t>(status);
    return text.str();
  }

  class p010_y_mrt_fixture_t {
  public:
    bool initialize(std::string &error, bool hardware = false) {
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
        error = "D3D11 feature-level 11 creation failed: " +
          hresult_string(status);
        return false;
      }

      const std::filesystem::path shader_root = SUNSHINE_SHADERS_DIR;
      namespace cache = models::host_sbs_shader_cache;
      const auto live_sources = cache::snapshot_sources(
        shader_root,
        cache::parallax_v2_live_renderer_specs
      );
      if (!live_sources) {
        error = "could not snapshot the authenticated live V2 renderer closure";
        return false;
      }
      const auto live_closure = cache::source_closure_sha256(live_sources);
      if (live_closure != cache::parallax_v2_live_renderer_source_closure_sha256) {
        error = "live V2 renderer closure pin mismatch: got " + live_closure;
        return false;
      }
      const auto live_ps_bytecode = cache::get(
        live_sources,
        cache::parallax_v2_live_renderer
      );
      const auto live_vs_bytecode = cache::get(
        live_sources,
        cache::sbs_reprojection_vertex
      );
      if (!live_ps_bytecode || !live_vs_bytecode) {
        error = "could not compile the authenticated live V2 renderer closure";
        return false;
      }
      status = device->CreatePixelShader(
        live_ps_bytecode->data(),
        live_ps_bytecode->size(),
        nullptr,
        &live_pixel_shader
      );
      if (FAILED(status)) {
        error = "could not create the authenticated live V2 pixel shader: " +
          hresult_string(status);
        return false;
      }
      status = device->CreateVertexShader(
        live_vs_bytecode->data(),
        live_vs_bytecode->size(),
        nullptr,
        &fullscreen_vertex_shader
      );
      if (FAILED(status)) {
        error = "could not create the authenticated SBS vertex shader: " +
          hresult_string(status);
        return false;
      }

      const auto mrt_sources = cache::snapshot_sources(
        shader_root,
        cache::parallax_v2_p010_y_specs
      );
      if (!mrt_sources) {
        error = "could not snapshot the optional P010-Y renderer closure";
        return false;
      }
      const auto mrt_closure = cache::source_closure_sha256(mrt_sources);
      if (mrt_closure != cache::parallax_v2_p010_y_source_closure_sha256) {
        error = "P010-Y renderer closure pin mismatch: got " + mrt_closure;
        return false;
      }
      const auto mrt_ps_bytecode = cache::get(
        mrt_sources,
        cache::parallax_v2_p010_y_renderer
      );
      if (!mrt_ps_bytecode) {
        error = "could not compile the optional P010-Y MRT pixel shader";
        return false;
      }
      status = device->CreatePixelShader(
        mrt_ps_bytecode->data(),
        mrt_ps_bytecode->size(),
        nullptr,
        &mrt_pixel_shader
      );
      if (FAILED(status)) {
        error = "could not create the optional P010-Y MRT pixel shader: " +
          hresult_string(status);
        return false;
      }

      if (!compile_shader(
            shader_root / "convert_yuv420_planar_y_vs.hlsl",
            "main_vs",
            "vs_5_0",
            y_vertex_shader,
            error
          ) ||
          !compile_shader(
            shader_root /
              "convert_yuv420_planar_y_ps_perceptual_quantizer.hlsl",
            "main_ps",
            "ps_5_0",
            y_pixel_shader,
            error
          )) {
        return false;
      }

      D3D11_SAMPLER_DESC sampler_desc {};
      sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
      status = device->CreateSamplerState(&sampler_desc, &linear_sampler);
      if (FAILED(status)) {
        error = "could not create the linear-clamp sampler: " +
          hresult_string(status);
        return false;
      }
      return true;
    }

    bool compare_paths(
      const UINT source_width,
      const UINT source_height,
      const std::vector<rgba16_bits_t> &source_pixels,
      const draw_fields_t &fields,
      const host_sbs_v2_geometry_t &geometry,
      const video::sunshine_colorspace_t &colorspace,
      std::vector<rgba16_bits_t> &reference_rgb,
      std::vector<rgba16_bits_t> &mrt_rgb,
      std::vector<std::uint16_t> &reference_y,
      std::vector<std::uint16_t> &mrt_y,
      std::string &error,
      const bool actual_p010 = false,
      bool *p010_unsupported = nullptr,
      const bool with_letters = false
    ) {
      if (p010_unsupported) {
        *p010_unsupported = false;
      }
      if (source_width == 0u || source_height == 0u ||
          source_pixels.size() !=
            static_cast<std::size_t>(source_width) * source_height) {
        error = "invalid P010-Y parity input";
        return false;
      }
      const UINT packed_width = source_width * 2u;

      ComPtr<ID3D11Texture2D> source_texture;
      ComPtr<ID3D11ShaderResourceView> source_srv;
      if (!create_immutable_texture_srv(
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            source_width,
            source_height,
            sizeof(rgba16_bits_t),
            source_pixels.data(),
            source_texture,
            source_srv,
            error
          )) {
        return false;
      }
      ComPtr<ID3D11Texture2D> eyes_texture, rows_texture;
      ComPtr<ID3D11ShaderResourceView> eyes_srv, rows_srv;
      if (!create_immutable_texture_srv(DXGI_FORMAT_R32_FLOAT, fields.width, 2u * fields.height,
            sizeof(float), fields.eyes.data(), eyes_texture, eyes_srv, error) ||
          !create_immutable_texture_srv(DXGI_FORMAT_R32_FLOAT, fields.row_width, fields.row_height,
            sizeof(float), fields.rows.data(), rows_texture, rows_srv, error)) {
        return false;
      }

      ComPtr<ID3D11Buffer> state_buffer;
      ComPtr<ID3D11ShaderResourceView> state_srv;
      if (!create_state_srv(host_sbs_test::depth_state(), state_buffer, state_srv, error)) {
        return false;
      }
      ComPtr<ID3D11Buffer> geometry_buffer;
      if (!create_constant_buffer(geometry, geometry_buffer, error)) {
        return false;
      }
      // Text number one stands in the middle of both eyes and takes its letters from the left there.
      std::array<ComPtr<ID3D11Texture2D>, 3> letter_textures;
      std::array<ComPtr<ID3D11ShaderResourceView>, 4> letter_srvs;
      ComPtr<ID3D11Buffer> shift_buffer, subtitle_buffer;
      if (with_letters) {
        const auto count = static_cast<std::size_t>(source_width) * source_height;
        std::vector<std::uint32_t> map(count / 2u);
        std::vector<float> ink(count);
        const std::vector<std::array<float, 4>> behind(count, {0.0f, 0.25f, 0.0f, 0.5f});
        for (UINT index = 0u; index < count; ++index) {
          const UINT x = index % source_width;
          ink[index] = x < source_width / 4u ? 0.75f : 0.0f;
          if (index < map.size()) {
            map[index] = index % (source_width / 2u) >= source_width / 4u ? 1u : 0u;
          }
        }
        const std::array shift {float(source_width / 2u), 0.0f, float(source_width / 2u), 0.0f};
        const CD3D11_BUFFER_DESC desc {sizeof(shift), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE, 0u, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(shift)};
        const D3D11_SUBRESOURCE_DATA initial {shift.data(), 0u, 0u};
        const models::host_sbs_subtitle_render_constants_t subtitle {
          1u, 2u, 7u, 0u, 0u, 0u, source_width, source_height,
        };
        if (!create_immutable_texture_srv(DXGI_FORMAT_R32_UINT, source_width / 2u, source_height,
              sizeof(std::uint32_t), map.data(), letter_textures[0], letter_srvs[0], error) ||
            !create_immutable_texture_srv(DXGI_FORMAT_R32_FLOAT, source_width, source_height,
              sizeof(float), ink.data(), letter_textures[1], letter_srvs[1], error) ||
            !create_immutable_texture_srv(DXGI_FORMAT_R32G32B32A32_FLOAT, source_width, source_height,
              sizeof(behind[0]), behind.data(), letter_textures[2], letter_srvs[2], error) ||
            FAILED(device->CreateBuffer(&desc, &initial, &shift_buffer)) ||
            FAILED(device->CreateShaderResourceView(shift_buffer.Get(), nullptr, &letter_srvs[3])) ||
            !create_constant_buffer(subtitle, subtitle_buffer, error)) {
          error = "could not create the letters: " + error;
          return false;
        }
      }
      const auto *color_vectors =
        video::color_vectors_from_colorspace(colorspace, true);
      if (!color_vectors) {
        error = "missing HDR color vectors";
        return false;
      }
      ComPtr<ID3D11Buffer> color_buffer;
      if (!create_constant_buffer(*color_vectors, color_buffer, error)) {
        return false;
      }
      const rotate_constants_t rotate_constants {};
      ComPtr<ID3D11Buffer> rotate_buffer;
      if (!create_constant_buffer(rotate_constants, rotate_buffer, error)) {
        return false;
      }
      const video::chroma_sampling_t sampling {
        1.0f / packed_width, 1.0f / source_height, packed_width, source_height, source_width
      };
      ComPtr<ID3D11Buffer> sampling_buffer;
      if (!create_constant_buffer(sampling, sampling_buffer, error)) {
        return false;
      }

      ComPtr<ID3D11Texture2D> reference_rgb_texture;
      ComPtr<ID3D11RenderTargetView> reference_rgb_rtv;
      ComPtr<ID3D11ShaderResourceView> reference_rgb_srv;
      if (!create_render_target(
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            packed_width,
            source_height,
            true,
            reference_rgb_texture,
            reference_rgb_rtv,
            reference_rgb_srv,
            error
          )) {
        return false;
      }
      ComPtr<ID3D11Texture2D> mrt_rgb_texture;
      ComPtr<ID3D11RenderTargetView> mrt_rgb_rtv;
      ComPtr<ID3D11ShaderResourceView> unused_mrt_rgb_srv;
      if (!create_render_target(
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            packed_width,
            source_height,
            false,
            mrt_rgb_texture,
            mrt_rgb_rtv,
            unused_mrt_rgb_srv,
            error
          )) {
        return false;
      }
      ComPtr<ID3D11Texture2D> reference_y_texture;
      ComPtr<ID3D11RenderTargetView> reference_y_rtv;
      ComPtr<ID3D11ShaderResourceView> unused_reference_y_srv;
      ComPtr<ID3D11Texture2D> mrt_y_texture;
      ComPtr<ID3D11RenderTargetView> mrt_y_rtv;
      ComPtr<ID3D11ShaderResourceView> unused_mrt_y_srv;
      if (actual_p010) {
        if (!create_p010_y_render_target(
              packed_width,
              source_height,
              reference_y_texture,
              reference_y_rtv,
              error
            ) ||
            !create_p010_y_render_target(
              packed_width,
              source_height,
              mrt_y_texture,
              mrt_y_rtv,
              error
            )) {
          if (p010_unsupported) {
            *p010_unsupported = true;
          }
          return false;
        }
      } else {
        if (!create_render_target(
              DXGI_FORMAT_R16_UNORM,
              packed_width,
              source_height,
              false,
              reference_y_texture,
              reference_y_rtv,
              unused_reference_y_srv,
              error
            ) ||
            !create_render_target(
              DXGI_FORMAT_R16_UNORM,
              packed_width,
              source_height,
              false,
              mrt_y_texture,
              mrt_y_rtv,
              unused_mrt_y_srv,
              error
            )) {
          return false;
        }
      }

      const D3D11_VIEWPORT viewport {
        0.0f,
        0.0f,
        static_cast<float>(packed_width),
        static_cast<float>(source_height),
        0.0f,
        1.0f,
      };
      context->IASetInputLayout(nullptr);
      context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      context->RSSetViewports(1, &viewport);

      std::array<ID3D11ShaderResourceView *, 16u> live_srvs {source_srv.Get(), nullptr, state_srv.Get()};
      for (std::size_t index = 0u; index < letter_srvs.size(); ++index) {
        live_srvs[8u + index] = letter_srvs[index].Get();
      }
      live_srvs[models::host_sbs_eye_field::rows_pixel_slot] = rows_srv.Get();
      live_srvs[models::host_sbs_eye_field::eyes_pixel_slot] = eyes_srv.Get();
      ID3D11SamplerState *samplers[] = {linear_sampler.Get()};
      ID3D11Buffer *geometry_buffers[] = {geometry_buffer.Get()};
      ID3D11Buffer *subtitle_buffers[] = {subtitle_buffer.Get()};

      // Established reference: authenticated warp into FP16, then a distinct PQ luma draw.
      context->OMSetRenderTargets(1, reference_rgb_rtv.GetAddressOf(), nullptr);
      context->VSSetShader(fullscreen_vertex_shader.Get(), nullptr, 0);
      context->PSSetShader(live_pixel_shader.Get(), nullptr, 0);
      context->PSSetShaderResources(
        0,
        static_cast<UINT>(live_srvs.size()),
        live_srvs.data()
      );
      context->PSSetSamplers(0, 1, samplers);
      context->PSSetConstantBuffers(2, 1, geometry_buffers);
      context->PSSetConstantBuffers(3, 1, subtitle_buffers);
      context->Draw(3, 0);
      unbind_outputs_and_srvs();

      context->OMSetRenderTargets(1, reference_y_rtv.GetAddressOf(), nullptr);
      context->VSSetShader(y_vertex_shader.Get(), nullptr, 0);
      context->PSSetShader(y_pixel_shader.Get(), nullptr, 0);
      ID3D11ShaderResourceView *reference_y_srvs[] = {reference_rgb_srv.Get()};
      ID3D11Buffer *color_buffers[] = {color_buffer.Get()};
      ID3D11Buffer *rotate_buffers[] = {rotate_buffer.Get()};
      context->PSSetShaderResources(0, 1, reference_y_srvs);
      context->PSSetSamplers(0, 1, samplers);
      context->PSSetConstantBuffers(0, 1, color_buffers);
      context->PSSetConstantBuffers(2, 1, sampling_buffer.GetAddressOf());
      context->VSSetConstantBuffers(1, 1, rotate_buffers);
      context->Draw(3, 0);
      unbind_outputs_and_srvs();

      // Candidate: identical authenticated warp with FP16 RGB and R16_UNORM Y bound together.
      ID3D11RenderTargetView *mrt_targets[] = {
        mrt_rgb_rtv.Get(),
        mrt_y_rtv.Get(),
      };
      context->OMSetRenderTargets(
        static_cast<UINT>(std::size(mrt_targets)),
        mrt_targets,
        nullptr
      );
      context->VSSetShader(fullscreen_vertex_shader.Get(), nullptr, 0);
      context->PSSetShader(mrt_pixel_shader.Get(), nullptr, 0);
      context->PSSetShaderResources(
        0,
        static_cast<UINT>(live_srvs.size()),
        live_srvs.data()
      );
      context->PSSetSamplers(0, 1, samplers);
      context->PSSetConstantBuffers(0, 1, color_buffers);
      context->PSSetConstantBuffers(2, 1, geometry_buffers);
      context->PSSetConstantBuffers(3, 1, subtitle_buffers);
      context->Draw(3, 0);
      unbind_outputs_and_srvs();

      if (!readback_texture(
            reference_rgb_texture.Get(),
            packed_width,
            source_height,
            reference_rgb,
            error
          ) ||
          !readback_texture(
            mrt_rgb_texture.Get(),
            packed_width,
            source_height,
            mrt_rgb,
            error
          )) {
        return false;
      }
      if (actual_p010) {
        return readback_p010_y(
                 reference_y_texture.Get(),
                 packed_width,
                 source_height,
                 reference_y,
                 error
               ) &&
               readback_p010_y(
                 mrt_y_texture.Get(),
                 packed_width,
                 source_height,
                 mrt_y,
                 error
               );
      }
      return readback_texture(
               reference_y_texture.Get(),
               packed_width,
               source_height,
               reference_y,
               error
             ) &&
             readback_texture(
               mrt_y_texture.Get(),
               packed_width,
               source_height,
               mrt_y,
               error
             );
    }

  private:
    template <typename ShaderInterface>
    bool compile_shader(
      const std::filesystem::path &path,
      const char *entrypoint,
      const char *target,
      ComPtr<ShaderInterface> &shader,
      std::string &error
    ) {
      ComPtr<ID3DBlob> bytecode;
      ComPtr<ID3DBlob> errors;
      const auto status = D3DCompileFromFile(
        path.c_str(),
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        entrypoint,
        target,
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0,
        &bytecode,
        &errors
      );
      if (FAILED(status) || !bytecode) {
        error = errors ?
          static_cast<const char *>(errors->GetBufferPointer()) :
          "shader compilation failed: " + hresult_string(status);
        return false;
      }
      HRESULT create_status = E_NOINTERFACE;
      if constexpr (std::is_same_v<ShaderInterface, ID3D11VertexShader>) {
        create_status = device->CreateVertexShader(
          bytecode->GetBufferPointer(),
          bytecode->GetBufferSize(),
          nullptr,
          &shader
        );
      } else {
        create_status = device->CreatePixelShader(
          bytecode->GetBufferPointer(),
          bytecode->GetBufferSize(),
          nullptr,
          &shader
        );
      }
      if (FAILED(create_status)) {
        error = "shader creation failed for " + path.string() + ": " +
          hresult_string(create_status);
        return false;
      }
      return true;
    }

    bool create_immutable_texture_srv(
      const DXGI_FORMAT format,
      const UINT width,
      const UINT height,
      const UINT bytes_per_pixel,
      const void *pixels,
      ComPtr<ID3D11Texture2D> &texture,
      ComPtr<ID3D11ShaderResourceView> &srv,
      std::string &error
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
      const D3D11_SUBRESOURCE_DATA data {
        pixels,
        width * bytes_per_pixel,
        0u,
      };
      auto status = device->CreateTexture2D(&desc, &data, &texture);
      if (FAILED(status)) {
        error = "could not create immutable shader texture " +
          std::to_string(static_cast<unsigned>(format)) + ": " +
          hresult_string(status);
        return false;
      }
      status = device->CreateShaderResourceView(texture.Get(), nullptr, &srv);
      if (FAILED(status)) {
        error = "could not create immutable texture SRV: " +
          hresult_string(status);
        return false;
      }
      return true;
    }

    bool create_state_srv(
      const models::depth_coordinate_v2::state_words_t &state,
      ComPtr<ID3D11Buffer> &buffer,
      ComPtr<ID3D11ShaderResourceView> &srv,
      std::string &error
    ) {
      D3D11_BUFFER_DESC buffer_desc {};
      buffer_desc.ByteWidth = sizeof(state);
      buffer_desc.Usage = D3D11_USAGE_IMMUTABLE;
      buffer_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      buffer_desc.StructureByteStride = sizeof(state);
      const D3D11_SUBRESOURCE_DATA data {state.data(), 0u, 0u};
      auto status = device->CreateBuffer(&buffer_desc, &data, &buffer);
      if (FAILED(status)) {
        error = "could not create the authenticated state buffer: " +
          hresult_string(status);
        return false;
      }
      status = device->CreateShaderResourceView(buffer.Get(), nullptr, &srv);
      if (FAILED(status)) {
        error = "could not create the authenticated state SRV: " +
          hresult_string(status);
        return false;
      }
      return true;
    }

    template <typename Constants>
    bool create_constant_buffer(
      const Constants &constants,
      ComPtr<ID3D11Buffer> &buffer,
      std::string &error
    ) {
      static_assert(sizeof(Constants) % 16u == 0u);
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = sizeof(Constants);
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      const D3D11_SUBRESOURCE_DATA data {&constants, 0u, 0u};
      const auto status = device->CreateBuffer(&desc, &data, &buffer);
      if (FAILED(status)) {
        error = "could not create constant buffer: " + hresult_string(status);
        return false;
      }
      return true;
    }

    bool create_render_target(
      const DXGI_FORMAT format,
      const UINT width,
      const UINT height,
      const bool shader_resource,
      ComPtr<ID3D11Texture2D> &texture,
      ComPtr<ID3D11RenderTargetView> &rtv,
      ComPtr<ID3D11ShaderResourceView> &srv,
      std::string &error
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1u;
      desc.ArraySize = 1u;
      desc.Format = format;
      desc.SampleDesc.Count = 1u;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET |
        (shader_resource ? D3D11_BIND_SHADER_RESOURCE : 0u);
      auto status = device->CreateTexture2D(&desc, nullptr, &texture);
      if (FAILED(status)) {
        UINT support = 0u;
        device->CheckFormatSupport(format, &support);
        error = "WARP could not create MRT texture format=" +
          std::to_string(static_cast<unsigned>(format)) + " support=" +
          hresult_string(static_cast<HRESULT>(support)) + " status=" +
          hresult_string(status);
        return false;
      }
      status = device->CreateRenderTargetView(texture.Get(), nullptr, &rtv);
      if (FAILED(status)) {
        error = "WARP could not create MRT render-target view format=" +
          std::to_string(static_cast<unsigned>(format)) + ": " +
          hresult_string(status);
        return false;
      }
      if (shader_resource) {
        status = device->CreateShaderResourceView(texture.Get(), nullptr, &srv);
        if (FAILED(status)) {
          error = "could not create render-target SRV: " +
            hresult_string(status);
          return false;
        }
      }
      return true;
    }

    bool create_p010_y_render_target(
      const UINT width,
      const UINT height,
      ComPtr<ID3D11Texture2D> &texture,
      ComPtr<ID3D11RenderTargetView> &y_rtv,
      std::string &error
    ) {
      if ((width & 1u) != 0u || (height & 1u) != 0u) {
        error = "P010 probe dimensions must be even";
        return false;
      }
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1u;
      desc.ArraySize = 1u;
      desc.Format = DXGI_FORMAT_P010;
      desc.SampleDesc.Count = 1u;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      auto status = device->CreateTexture2D(&desc, nullptr, &texture);
      if (FAILED(status)) {
        UINT support = 0u;
        const auto support_status =
          device->CheckFormatSupport(DXGI_FORMAT_P010, &support);
        error = "WARP does not support an actual P010 render-target texture: status=" +
          hresult_string(status) + " check-status=" +
          hresult_string(support_status) + " support-bits=" +
          hresult_string(static_cast<HRESULT>(support));
        return false;
      }

      D3D11_RENDER_TARGET_VIEW_DESC rtv_desc {};
      rtv_desc.Format = DXGI_FORMAT_R16_UNORM;
      rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
      rtv_desc.Texture2D.MipSlice = 0u;
      status = device->CreateRenderTargetView(
        texture.Get(),
        &rtv_desc,
        &y_rtv
      );
      if (FAILED(status)) {
        error = "WARP cannot expose the actual P010 Y plane as R16_UNORM RTV: " +
          hresult_string(status);
        return false;
      }
      return true;
    }

    template <typename Pixel>
    bool readback_texture(
      ID3D11Texture2D *texture,
      const UINT width,
      const UINT height,
      std::vector<Pixel> &pixels,
      std::string &error
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      texture->GetDesc(&desc);
      auto staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      auto status = device->CreateTexture2D(&staging_desc, nullptr, &staging);
      if (FAILED(status)) {
        error = "could not create parity staging texture: " +
          hresult_string(status);
        return false;
      }
      context->CopyResource(staging.Get(), texture);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      status = context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped);
      if (FAILED(status)) {
        error = "could not map parity staging texture: " +
          hresult_string(status);
        return false;
      }
      pixels.resize(static_cast<std::size_t>(width) * height);
      const std::size_t row_bytes = static_cast<std::size_t>(width) * sizeof(Pixel);
      for (UINT y = 0u; y < height; ++y) {
        std::memcpy(
          pixels.data() + static_cast<std::size_t>(y) * width,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          row_bytes
        );
      }
      context->Unmap(staging.Get(), 0u);
      return true;
    }

    bool readback_p010_y(
      ID3D11Texture2D *texture,
      const UINT width,
      const UINT height,
      std::vector<std::uint16_t> &pixels,
      std::string &error
    ) {
      D3D11_TEXTURE2D_DESC desc {};
      texture->GetDesc(&desc);
      if (desc.Format != DXGI_FORMAT_P010 || desc.Width != width ||
          desc.Height != height) {
        error = "invalid actual P010 texture passed to raw Y-plane readback";
        return false;
      }
      auto staging_desc = desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0u;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      auto status = device->CreateTexture2D(&staging_desc, nullptr, &staging);
      if (FAILED(status)) {
        error = "could not create actual P010 staging texture: " +
          hresult_string(status);
        return false;
      }
      context->CopyResource(staging.Get(), texture);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      status = context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped);
      if (FAILED(status)) {
        error = "could not map actual P010 texture for raw Y readback: " +
          hresult_string(status);
        return false;
      }
      pixels.resize(static_cast<std::size_t>(width) * height);
      const std::size_t row_bytes =
        static_cast<std::size_t>(width) * sizeof(std::uint16_t);
      // D3D11 planar staging maps the full resource with Y first, followed by interleaved UV.
      // Copy only the first `height` rows so this comparison observes raw stored Y-plane bits.
      for (UINT y = 0u; y < height; ++y) {
        std::memcpy(
          pixels.data() + static_cast<std::size_t>(y) * width,
          static_cast<const std::byte *>(mapped.pData) +
            static_cast<std::size_t>(y) * mapped.RowPitch,
          row_bytes
        );
      }
      context->Unmap(staging.Get(), 0u);
      return true;
    }

    void unbind_outputs_and_srvs() {
      std::array<ID3D11RenderTargetView *, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT>
        null_targets {};
      std::array<ID3D11ShaderResourceView *, 16u> null_srvs {};
      context->OMSetRenderTargets(
        static_cast<UINT>(null_targets.size()),
        null_targets.data(),
        nullptr
      );
      context->PSSetShaderResources(
        0,
        static_cast<UINT>(null_srvs.size()),
        null_srvs.data()
      );
      ID3D11Buffer *null_constants = nullptr;
      context->PSSetConstantBuffers(3u, 1u, &null_constants);
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> fullscreen_vertex_shader;
    ComPtr<ID3D11VertexShader> y_vertex_shader;
    ComPtr<ID3D11PixelShader> live_pixel_shader;
    ComPtr<ID3D11PixelShader> mrt_pixel_shader;
    ComPtr<ID3D11PixelShader> y_pixel_shader;
    ComPtr<ID3D11SamplerState> linear_sampler;
  };

  std::vector<rgba16_bits_t> make_hdr_source(
    const UINT width,
    const UINT height
  ) {
    // Exact half-float codes cover negative scRGB, dark values, diffuse white, and highlights.
    constexpr std::array<std::uint16_t, 12> values {
      0xb800u,  // -0.5
      0x0000u,  //  0.0
      0x2c00u,  //  0.0625
      0x3000u,  //  0.125
      0x3400u,  //  0.25
      0x3800u,  //  0.5
      0x3a00u,  //  0.75
      0x3c00u,  //  1.0 / 80 nit
      0x3e00u,  //  1.5
      0x4000u,  //  2.0
      0x4400u,  //  4.0
      0x4800u,  //  8.0
    };
    std::vector<rgba16_bits_t> pixels(
      static_cast<std::size_t>(width) * height
    );
    for (UINT y = 0u; y < height; ++y) {
      for (UINT x = 0u; x < width; ++x) {
        auto &pixel = pixels[static_cast<std::size_t>(y) * width + x];
        pixel = {
          values[(x + 3u * y) % values.size()],
          values[(5u * x + y + 4u) % values.size()],
          values[(7u * x + 2u * y + 7u) % values.size()],
          0x3c00u,
        };
      }
    }
    // High-contrast source edges and the two source columns adjacent to the packed-eye seam
    // make clamping, eye selection, and bilinear interpolation visible in both output planes.
    for (UINT y = 0u; y < height; ++y) {
      pixels[static_cast<std::size_t>(y) * width] = {
        0x0000u, 0x4800u, 0xb800u, 0x3c00u
      };
      pixels[static_cast<std::size_t>(y) * width + width - 1u] = {
        0x4800u, 0xb800u, 0x0000u, 0x3c00u
      };
      pixels[static_cast<std::size_t>(y) * width + width / 2u - 1u] = {
        0x2c00u, 0x4400u, 0x3800u, 0x3c00u
      };
      pixels[static_cast<std::size_t>(y) * width + width / 2u] = {
        0x4400u, 0x2c00u, 0x4000u, 0x3c00u
      };
    }
    return pixels;
  }

  /** In front of the screen everywhere, a little further on one side, with rows that move. */
  draw_fields_t make_spatial_fields(const UINT width, const UINT height) {
    return host_sbs_test::make_draw_fields(
      width,
      height,
      {0u, 0u, width, height},
      [=](const unsigned x, const unsigned y, int) {
        return 0.052f + 0.012f * ((float(x) + 0.5f) / float(width) - 0.5f) - 0.006f * ((float(y) + 0.5f) / float(height) - 0.5f);
      },
      [](const float u, const float v) {
        return 0.1f * std::sin(5.0f * u) * std::sin(4.0f * v);
      }
    );
  }
}  // namespace

TEST(HostSbsP010YMrtGpuTest, MatchesEstablishedFp16ThenPqLumaPathBitForBit) {
  constexpr UINT source_width = 16u;
  constexpr UINT source_height = 10u;
  constexpr UINT depth_width = 8u;
  constexpr UINT depth_height = 6u;
  const auto source = make_hdr_source(source_width, source_height);
  const auto zero = host_sbs_test::constant_draw_fields(depth_width, depth_height, 0.0f);
  const auto spatial = make_spatial_fields(depth_width, depth_height);

  host_sbs_v2_geometry_t aspect_bars {};
  aspect_bars.content_scale_x = 0.75f;
  aspect_bars.content_scale_y = 0.6f;
  host_sbs_v2_geometry_t video_roi {};
  video_roi.video_roi_active = 1.0f;
  video_roi.video_roi_left = 0.1875f;
  video_roi.video_roi_top = 0.2f;
  video_roi.video_roi_right = 0.8125f;
  video_roi.video_roi_bottom = 0.8f;
  video_roi.tensor_content_right = depth_width;
  video_roi.tensor_content_bottom = depth_height;
  auto player = video_roi;
  player.picture_left = video_roi.video_roi_left;
  player.picture_top = video_roi.video_roi_top;
  player.picture_right = video_roi.video_roi_right;
  player.picture_bottom = video_roi.video_roi_bottom;

  struct parity_case_t {
    const char *name;
    const draw_fields_t *fields;
    host_sbs_v2_geometry_t geometry;
    bool full_range;
  };
  const std::array cases {
    parity_case_t {
      "flat picture limited range", &zero, {}, false
    },
    parity_case_t {
      "moved picture limited range", &spatial, {}, false
    },
    parity_case_t {
      "moved picture with aspect bars full range",
      &spatial,
      aspect_bars,
      true
    },
    parity_case_t {
      "analysis crop without a video picture",
      &spatial,
      video_roi,
      false
    },
    parity_case_t {
      "video in a page limited range",
      &spatial,
      player,
      false
    },
  };

  p010_y_mrt_fixture_t fixture;
  std::string error;
  ASSERT_TRUE(fixture.initialize(error)) << error;
  std::vector<rgba16_bits_t> flat_rgb;

  for (const auto &test_case : cases) {
    SCOPED_TRACE(test_case.name);
    std::vector<rgba16_bits_t> reference_rgb;
    std::vector<rgba16_bits_t> mrt_rgb;
    std::vector<std::uint16_t> reference_y;
    std::vector<std::uint16_t> mrt_y;
    ASSERT_TRUE(fixture.compare_paths(
      source_width,
      source_height,
      source,
      *test_case.fields,
      test_case.geometry,
      {video::colorspace_e::bt2020, test_case.full_range, 10u},
      reference_rgb,
      mrt_rgb,
      reference_y,
      mrt_y,
      error
    )) << error;
    ASSERT_EQ(reference_rgb.size(), mrt_rgb.size());
    ASSERT_EQ(reference_y.size(), mrt_y.size());
    ASSERT_EQ(reference_rgb.size(), reference_y.size());
    if (test_case.fields == &zero) {
      flat_rgb = reference_rgb;
    } else {
      EXPECT_NE(reference_rgb, flat_rgb);
    }

    bool observed_nonzero_luma = false;
    for (std::size_t index = 0u; index < reference_rgb.size(); ++index) {
      EXPECT_EQ(reference_rgb[index], mrt_rgb[index])
        << "packed FP16 pixel=" << index;
      EXPECT_EQ(reference_y[index], mrt_y[index])
        << "R16_UNORM luma pixel=" << index;
      observed_nonzero_luma |= reference_y[index] != 0u;
    }
    EXPECT_TRUE(observed_nonzero_luma);
  }
}

TEST(HostSbsP010YMrtGpuTest, SeparatedRowsKeepHdrCoverageAndLumaWhenQuadDerivativesAreZero) {
  constexpr UINT width = 128u, height = 32u, cells = width / 2u;
  // Rows 14 and 15 form a single derivative quad with constant displacement.
  // Only the two-row separation test sees the step from zero to eight cells.
  const auto fields = host_sbs_test::make_draw_fields(
    cells, height, {0u, 0u, cells, height},
    [](unsigned, unsigned y, int) { return (y < 14u ? 0.0f : y < 16u ? 2.0f : 8.0f) / cells; },
    [](float, float) { return 0.0f; }
  );
  // The upper origin is red at 4.0, the lower origin blue at 4.0. Sampling
  // the intermediate displacement would pick the hidden green strip.
  constexpr rgba16_bits_t red {0x4400, 0, 0, 0x3c00}, blue {0, 0, 0x4400, 0x3c00}, green {0, 0x4400, 0, 0x3c00};
  std::vector<rgba16_bits_t> source(width * height, green);
  for (UINT y = 0; y < height; ++y) {
    const auto centre = y * width + width / 2u;
    source[centre] = red;
    source[centre - 16u] = source[centre + 16u] = blue;
  }

  p010_y_mrt_fixture_t fixture;
  std::string error;
  ASSERT_TRUE(fixture.initialize(error)) << error;
  std::vector<rgba16_bits_t> rgb, mrt_rgb;
  std::vector<std::uint16_t> luma, mrt_luma;
  ASSERT_TRUE(fixture.compare_paths(width, height, source, fields, {},
    {video::colorspace_e::bt2020, false, 10u}, rgb, mrt_rgb, luma, mrt_luma, error)) << error;
  ASSERT_EQ(rgb.size(), 2u * width * height);
  ASSERT_EQ(luma.size(), rgb.size());
  EXPECT_EQ(rgb, mrt_rgb);
  EXPECT_EQ(luma, mrt_luma);
  // The intermediate shift is one quarter of the span, giving RGB (3, 0, 1).
  constexpr rgba16_bits_t mixed {0x4200, 0, 0x3c00, 0x3c00};
  for (const UINT y : {14u, 15u}) {
    for (const UINT eye : {0u, 1u}) {
      EXPECT_EQ(rgb[(2u * y + eye) * width + width / 2u], mixed) << "row=" << y << " eye=" << eye;
    }
  }
}

TEST(HostSbsP010YMrtGpuTest, InsetPictureProjectsBeyondBothSidesWithMatchingRgbAndLuma) {
  // Power-of-two extents keep the half- and eighth-pixel probes exact.
  constexpr UINT width = 1024, height = 512;
  constexpr models::depth_source_rect_t roi {128, 96, 896, 416};
  constexpr models::depth_source_rect_t picture {160, 112, 864, 400};
  const auto plan = models::plan_host_sbs_v2_adaptive_video_region(roi, width, height);
  ASSERT_TRUE(plan);
  const auto shape = models::host_sbs_convex2x_field_shape(plan->tensor_shape);
  const auto content = models::host_sbs_convex2x_content_rect(plan->tensor_content, plan->tensor_shape);
  ASSERT_TRUE(shape);
  ASSERT_TRUE(content);
  const models::depth_input_region_t region {
    width, height, roi.left, roi.top, roi.right, roi.bottom, plan->tensor_content, 1,
    models::depth_analysis_authority_e::chromium_video,
  };
  const auto geometry = platf::dxgi::host_sbs_pipeline::geometry_constants(
    1.f, 1.f, &region, &*content,
    {float(picture.left) / width, float(picture.top) / height, float(picture.right) / width, float(picture.bottom) / height}
  );
  ASSERT_TRUE(geometry);
  ASSERT_EQ(geometry->video_roi_active, 1.f);
  ASSERT_LT(geometry->picture_left, geometry->picture_right);
  ASSERT_LT(geometry->picture_top, geometry->picture_bottom);
  // White on a black desktop makes the delivered FP16 intensity the actual
  // projected area. Shift 6.5 pixels sideways and lift by a single row.
  constexpr rgba16_bits_t black {0, 0, 0, 0x3c00}, white {0x3c00, 0x3c00, 0x3c00, 0x3c00};
  std::vector<rgba16_bits_t> source(width * height, black);
  for (UINT y = picture.top; y < picture.bottom; ++y) {
    std::fill_n(source.begin() + y * width + picture.left, picture.width(), white);
  }
  const auto fields = host_sbs_test::make_draw_fields(
    shape->width, shape->height, {content->left, content->top, content->right, content->bottom},
    [=](unsigned, unsigned, int) { return 6.5f / roi.width(); },
    [=](float, float) { return 1.f / roi.height(); }
  );
  const char *enabled = std::getenv("SUNSHINE_TEST_P010_Y_HARDWARE");
  const bool hardware = enabled && std::string_view(enabled) == "1";
  p010_y_mrt_fixture_t fixture;
  std::string error;
  ASSERT_TRUE(fixture.initialize(error, hardware)) << error;
  std::vector<rgba16_bits_t> rgb, mrt_rgb;
  std::vector<std::uint16_t> y, mrt_y;
  ASSERT_TRUE(fixture.compare_paths(width, height, source, fields, *geometry,
    {video::colorspace_e::bt2020, false, 10u}, rgb, mrt_rgb, y, mrt_y, error, hardware)) << error;
  ASSERT_EQ(rgb.size(), 2u * width * height);
  ASSERT_EQ(y.size(), rgb.size());
  EXPECT_EQ(rgb, mrt_rgb);
  EXPECT_EQ(y, mrt_y);
  for (UINT eye : {0u, 1u}) {
    SCOPED_TRACE(eye);
    const auto outside = [=](UINT distance, UINT row) {
      const auto x = eye ? picture.left - 1u - distance : picture.right + distance;
      return (2u * row + eye) * width + x;
    };
    const auto full = outside(0, height / 2), partial = outside(6, height / 2), empty = outside(7, height / 2);
    EXPECT_EQ(rgb[full], white);
    EXPECT_NEAR(int(rgb[partial].r), 0x3800, 2);  // Half coverage in FP16.
    EXPECT_EQ(rgb[empty], black);
    EXPECT_LT(y[empty], y[partial]);
    EXPECT_LT(y[partial], y[full]);
    EXPECT_EQ(rgb[outside(0, picture.bottom - 1)], black);
    EXPECT_EQ(rgb[outside(0, picture.top - 1)], white);
  }
}

TEST(HostSbsP010YMrtGpuTest, LettersReachBothPlanesAlike) {
  constexpr UINT width = 128u, height = 4u;
  const auto source = make_hdr_source(width, height);
  const auto fields = make_spatial_fields(16u, 4u);
  p010_y_mrt_fixture_t fixture;
  std::string error;
  ASSERT_TRUE(fixture.initialize(error)) << error;
  std::array<std::vector<rgba16_bits_t>, 2> reference_rgb, mrt_rgb;
  std::array<std::vector<std::uint16_t>, 2> reference_y, mrt_y;
  for (const bool letters : {false, true}) {
    ASSERT_TRUE(fixture.compare_paths(width, height, source, fields, {}, {video::colorspace_e::bt2020, false, 10u},
      reference_rgb[letters], mrt_rgb[letters], reference_y[letters], mrt_y[letters], error, false, nullptr, letters)) << error;
    EXPECT_EQ(reference_rgb[letters], mrt_rgb[letters]);
    EXPECT_EQ(reference_y[letters], mrt_y[letters]);
  }
  EXPECT_NE(mrt_rgb[0], mrt_rgb[1]);
  EXPECT_NE(mrt_y[0], mrt_y[1]);
}

TEST(HostSbsP010YMrtGpuTest, ActualP010YPlaneMatchesAtProductionPackedWidth) {
  // The short WARP path cannot reproduce the interpolation error on a full
  // hardware triangle. Opt in to the larger GPU allocation on a test machine.
  const char *enabled = std::getenv("SUNSHINE_TEST_P010_Y_HARDWARE");
  const bool hardware = enabled && std::string_view(enabled) == "1";
  constexpr UINT source_width = 3840u;
  const UINT source_height = hardware ? 2160u : 4u;
  constexpr UINT depth_width = 64u;
  constexpr UINT depth_height = 4u;
  const auto source = make_hdr_source(source_width, source_height);
  const auto fields = make_spatial_fields(depth_width, depth_height);

  p010_y_mrt_fixture_t fixture;
  std::string error;
  ASSERT_TRUE(fixture.initialize(error, hardware)) << error;
  std::vector<rgba16_bits_t> reference_rgb;
  std::vector<rgba16_bits_t> mrt_rgb;
  std::vector<std::uint16_t> reference_y;
  std::vector<std::uint16_t> mrt_y;
  bool p010_unsupported = false;
  if (!fixture.compare_paths(
        source_width,
        source_height,
        source,
        fields,
        {},
        {video::colorspace_e::bt2020, false, 10u},
        reference_rgb,
        mrt_rgb,
        reference_y,
        mrt_y,
        error,
        true,
        &p010_unsupported
      )) {
    if (p010_unsupported) {
      GTEST_SKIP() << error;
    }
    FAIL() << error;
  }

  ASSERT_EQ(reference_rgb.size(), mrt_rgb.size());
  ASSERT_EQ(reference_y.size(), mrt_y.size());
  ASSERT_EQ(reference_rgb.size(), reference_y.size());
  ASSERT_FALSE(reference_y.empty());
  const auto rgb = std::mismatch(reference_rgb.begin(), reference_rgb.end(), mrt_rgb.begin());
  EXPECT_TRUE(rgb.first == reference_rgb.end()) << "FP16 pixel=" << rgb.first - reference_rgb.begin();
  const auto y = std::mismatch(reference_y.begin(), reference_y.end(), mrt_y.begin());
  EXPECT_TRUE(y.first == reference_y.end()) << "P010 pixel=" << y.first - reference_y.begin();
  const auto [low, high] = std::minmax_element(reference_y.begin(), reference_y.end());
  EXPECT_LT(*low, *high);
}
