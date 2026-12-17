/**
 * @file src/sbs_bench_subtitle_qualification.h
 * @brief File-fed qualification of the actual completed text mask subtitle draw.
 */
#pragma once

#include "generated/depth_coordinate_v2_contract.h"
#include "host_sbs_resolution.h"
#include "platform/windows/host_sbs_pipeline.h"
#include "platform/windows/host_sbs_v2_renderer.h"
#include "video_depth_estimator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sbs_bench::subtitle_qualification {
  using Microsoft::WRL::ComPtr;
  namespace host_pass = platf::dxgi::host_sbs_pipeline;

  struct producer_stage_spec_t {
    std::size_t slot;
    const char *name;
    const char *role;
    UINT words;
    bool raw;
  };

  /** Diagnostic storage validation only; these aliases never grant draw or model authority. */
  inline bool producer_stage_buffer(ID3D11Device *device, ID3D11ShaderResourceView *view, const producer_stage_spec_t &spec, ComPtr<ID3D11Buffer> &buffer) {
    buffer.Reset();
    if (!device || !view) {
      return false;
    }
    ComPtr<ID3D11Device> actual_device;
    view->GetDevice(&actual_device);
    if (actual_device.Get() != device) {
      return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv {};
    view->GetDesc(&srv);
    const bool full_view = spec.raw ?
                             srv.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX && srv.Format == DXGI_FORMAT_R32_TYPELESS &&
                               srv.BufferEx.FirstElement == 0u && srv.BufferEx.NumElements == spec.words &&
                               srv.BufferEx.Flags == D3D11_BUFFEREX_SRV_FLAG_RAW :
                             srv.ViewDimension == D3D11_SRV_DIMENSION_BUFFER && srv.Format == DXGI_FORMAT_UNKNOWN &&
                               srv.Buffer.FirstElement == 0u && srv.Buffer.NumElements == spec.words;
    if (!full_view) {
      return false;
    }
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    if (FAILED(resource.As(&buffer))) {
      return false;
    }
    D3D11_BUFFER_DESC desc {};
    buffer->GetDesc(&desc);
    const UINT misc = spec.raw ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS : D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    if (desc.ByteWidth != spec.words * sizeof(std::uint32_t) || desc.StructureByteStride != (spec.raw ? 0u : 4u) || desc.MiscFlags != misc || (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0u || desc.Usage != D3D11_USAGE_DEFAULT || desc.CPUAccessFlags != 0u) {
      buffer.Reset();
      return false;
    }
    return true;
  }

  struct evidence_t {
    std::array<std::uint32_t, models::depth_coordinate_v2::text_identity_word_count> identity {};
    models::depth_coordinate_v2::state_words_t state {};
    std::array<std::uint32_t, 8u> subtitle_constants {};
    bool bindings_observed = false;
    models::host_sbs_text_groups::view_t grid;
    ID3D11ShaderResourceView *eyes = nullptr;
  };

  /** Records the qualified draw through the shared pass and reads its exact post-draw evidence. */
  class draw_t {
    ComPtr<ID3D11Device> device_;

    template<std::size_t N>
    bool read_words(ID3D11DeviceContext *context, ID3D11Buffer *source, std::array<std::uint32_t, N> &words) const {
      if (!source) {
        return false;
      }
      D3D11_BUFFER_DESC desc {};
      source->GetDesc(&desc);
      if (desc.ByteWidth != sizeof(words)) {
        return false;
      }
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> staging;
      if (FAILED(device_->CreateBuffer(&desc, nullptr, &staging))) {
        return false;
      }
      context->CopyResource(staging.Get(), source);
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        return false;
      }
      std::memcpy(words.data(), mapped.pData, sizeof(words));
      context->Unmap(staging.Get(), 0u);
      return true;
    }

    template<std::size_t N>
    bool read_words(ID3D11DeviceContext *context, ID3D11ShaderResourceView *view, std::array<std::uint32_t, N> &words) const {
      if (!view) {
        return false;
      }
      ComPtr<ID3D11Resource> resource;
      ComPtr<ID3D11Buffer> buffer;
      view->GetResource(&resource);
      return SUCCEEDED(resource.As(&buffer)) && read_words(context, buffer.Get(), words);
    }

    struct observer_t {
      ID3D11PixelShader *pixel = nullptr;
      std::array<ID3D11ShaderResourceView *, 3u> resources {};
      ID3D11ShaderResourceView *eyes = nullptr;
      ID3D11Buffer *geometry = nullptr, *subtitle = nullptr;
      bool matched = false;

      static void observe(void *opaque, ID3D11DeviceContext *context) noexcept {
        auto &expected = *static_cast<observer_t *>(opaque);
        ComPtr<ID3D11PixelShader> pixel;
        context->PSGetShader(&pixel, nullptr, nullptr);
        expected.matched = pixel.Get() == expected.pixel;
        decltype(expected.resources) actual {};
        context->PSGetShaderResources(0u, UINT(actual.size()), actual.data());
        for (std::size_t i = 0u; i < expected.resources.size(); ++i) {
          expected.matched = expected.matched && actual[i] == expected.resources[i];
          if (actual[i]) actual[i]->Release();
        }
        ComPtr<ID3D11ShaderResourceView> eyes;
        context->PSGetShaderResources(models::host_sbs_eye_field::pixel_slot, 1u, &eyes);
        ID3D11Buffer *constants[2u] {};
        context->PSGetConstantBuffers(2u, 2u, constants);
        expected.matched = expected.matched && eyes.Get() == expected.eyes &&
                           constants[0] == expected.geometry && constants[1] == expected.subtitle;
        for (auto *constant : constants) {
          if (constant) {
            constant->Release();
          }
        }
      }
    };

  public:
    /** `draw` is the shared pass's command for the qualified target, carrying the completed subtitle operands. */
    bool record(ID3D11Device *device, ID3D11DeviceContext *context, host_pass::pass_t &pass, platf::dxgi::host_sbs_v2_draw_command_t draw,
                const models::depth_observation_views_t &result, models::host_sbs_subtitle_render_constants_t &constants,
                evidence_t *evidence, std::string &error) {
      device_ = device;
      if (!device || !context || !evidence || !result.completed_frame_valid ||
          !models::parallax_v2_result_is_authenticated(result) || result.input_region.is_video_region() ||
          result.subtitle_work_suppressed) {
        error = "missing authenticated full-source text observation";
        return false;
      }
      evidence->grid = pass.prepare_group_field(context, draw, constants, host_pass::subtitle_inputs(result), true);
      evidence->eyes = draw.eye_field;
      if (!evidence->grid.groups || !draw.eye_field) {
        error = "group field unavailable";
        return false;
      }
      observer_t observer {draw.pixel_shader, draw.shader_resources, draw.eye_field, draw.geometry_constants, draw.subtitle_constants};
      draw.bound_draw_observer_state = &observer;
      draw.observe_bound_draw = &observer_t::observe;
      if (!platf::dxgi::record_host_sbs_v2_draw(context, draw) || !observer.matched) {
        error = "subtitle qualification did not observe exact grouped scene draw bindings";
        return false;
      }
      evidence->bindings_observed = observer.matched;
      if (!read_words(context, result.text_identity.Get(), evidence->identity) || !read_words(context, result.shadow_state.Get(), evidence->state) || !read_words(context, draw.subtitle_constants, evidence->subtitle_constants)) {
        error = "subtitle qualification cannot read its exact post-draw evidence";
        return false;
      }
      return true;
    }
  };
}  // namespace sbs_bench::subtitle_qualification
