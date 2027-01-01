/**
 * @file src/platform/windows/host_sbs_pipeline.cpp
 * @brief The production Host SBS V2 pass shared by live Host 3D and the offline native pass.
 */
#include "host_sbs_pipeline.h"

#include <algorithm>
#include <utility>

namespace platf::dxgi::host_sbs_pipeline {

  renderer_bytecode_t load_renderer(const std::filesystem::path &shader_root) {
    namespace cache = models::host_sbs_shader_cache;
    renderer_bytecode_t result;
    const auto sources = cache::snapshot_sources(shader_root, cache::parallax_v2_live_renderer_specs);
    result.observed_closure = cache::source_closure_sha256(sources);
    result.authenticated = sources && result.observed_closure == cache::parallax_v2_live_renderer_source_closure_sha256;
    if (result.authenticated) {
      result.pixel = cache::get(sources, cache::parallax_v2_live_renderer);
      result.vertex = cache::get(sources, cache::sbs_reprojection_vertex);
      result.soft_edges = cache::get(sources, cache::sbs_soft_edge);
    }
    return result;
  }

  D3D11_SAMPLER_DESC sampler_desc() noexcept {
    D3D11_SAMPLER_DESC desc {};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MinLOD = 0;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    return desc;
  }

  subtitle_programs_t prepare_subtitle_programs(
    models::video_depth_estimator &estimator,
    ID3D11Device *device,
    const models::text_protection_configuration_t &configuration
  ) {
    subtitle_programs_t result;
    if (!result.groups.initialize(device, configuration.shader_root)) {
      result.error = "GPU text group program initialization failed";
      return result;
    }
    result.ready = estimator.configure_text_protection(configuration, result.error);
    return result;
  }

  std::optional<models::host_sbs_v2_geometry_t> geometry_constants(
    const float content_scale_x,
    const float content_scale_y,
    const models::depth_input_region_t *input_region,
    const models::depth_tensor_content_rect_t *field_content,
    const video_dom::normalized_rect_t video_picture
  ) noexcept {
    auto geometry = models::make_host_sbs_v2_full_frame_geometry(content_scale_x, content_scale_y);
    if (input_region && input_region->is_video_region() && input_region->valid()) {
      const auto &renderer_content = field_content ? *field_content : input_region->tensor_content;
      if (!renderer_content.valid()) {
        return std::nullopt;
      }
      const auto source_width = static_cast<float>(input_region->source_width);
      const auto source_height = static_cast<float>(input_region->source_height);
      geometry.video_roi_active = 1.0f;
      geometry.video_roi_left = static_cast<float>(input_region->left) / source_width;
      geometry.video_roi_top = static_cast<float>(input_region->top) / source_height;
      geometry.video_roi_right = static_cast<float>(input_region->right) / source_width;
      geometry.video_roi_bottom = static_cast<float>(input_region->bottom) / source_height;
      geometry.tensor_content_left = renderer_content.left;
      geometry.tensor_content_top = renderer_content.top;
      geometry.tensor_content_right = renderer_content.right;
      geometry.tensor_content_bottom = renderer_content.bottom;
    }
    if (video_picture != video_dom::normalized_rect_t {}) {
      if (!video_picture.valid() || video_picture.left < geometry.video_roi_left ||
          video_picture.top < geometry.video_roi_top || video_picture.right > geometry.video_roi_right ||
          video_picture.bottom > geometry.video_roi_bottom) {
        return std::nullopt;
      }
      geometry.picture_left = video_picture.left;
      geometry.picture_top = video_picture.top;
      geometry.picture_right = video_picture.right;
      geometry.picture_bottom = video_picture.bottom;
    }
    return geometry;
  }

  models::host_sbs_subtitle_render_constants_t subtitle_constants(
    const bool enabled,
    const models::input_color_space color_space,
    const models::depth_input_region_t &region
  ) noexcept {
    models::host_sbs_subtitle_render_constants_t constants;
    constants.enabled = enabled ? 1u : 0u;
    constants.color_mode = static_cast<std::uint32_t>(color_space);
    constants.analysis_generation_low = static_cast<std::uint32_t>(region.analysis_generation);
    constants.analysis_generation_high = static_cast<std::uint32_t>(region.analysis_generation >> 32u);
    constants.source_left = region.left;
    constants.source_top = region.top;
    constants.source_width = region.width();
    constants.source_height = region.height();
    return constants;
  }

  subtitle_inputs_t subtitle_inputs(const models::depth_observation_views_t &completed) noexcept {
    return {
      .clock_us = completed.publication.observation_timestamp_us,
      .text_matte = completed.text_matte.Get(),
      .display_band = completed.text_band.Get(),
      .text_identity = completed.text_identity.Get(),
      .field = {completed.field_width, completed.field_height},
      .content = completed.field_content,
    };
  }

  void pass_t::adopt(subtitle_programs_t programs) {
    groups_ = std::move(programs.groups);
    subtitles_ready_ = programs.ready;
  }

  namespace {
    constexpr auto edge_format = DXGI_FORMAT_R16G16B16A16_FLOAT;

    // The row probe spans 2 * 1.78 field cells. Keep its spacing at most three cells
    // even in a small window. Six exact halvings prevent a thin break from being
    // skipped by the hardware mip filter at an odd dimension.
    constexpr UINT edge_extent(UINT pixels, UINT cells) noexcept {
      constexpr UINT block = 1u << 6;
      return block * (1u + std::max((pixels - 1u) / (4u * block), (cells - 1u) / (3u * block)));
    }
  }

  bool pass_t::initialize_soft_edges(ID3D11Device *device, const models::host_sbs_shader_cache::bytecode_t &code) {
    reset_soft_edges();
    // GenerateMips silently does nothing on formats without automatic generation.
    UINT support = 0u;
    return device && code && SUCCEEDED(device->CheckFormatSupport(edge_format, &support)) &&
           (support & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN) != 0u &&
           SUCCEEDED(device->CreatePixelShader(code->data(), code->size(), nullptr, &edges_.shader));
  }

  HRESULT pass_t::prepare_soft_edges(
    ID3D11Device *device, ID3D11DeviceContext *context, host_sbs_v2_draw_command_t &draw,
    const models::depth_input_region_t &region, ID3D11Buffer *display_transform,
    ID3D11Buffer **observed_display, std::chrono::steady_clock::time_point now
  ) {
    draw.soft_edges = nullptr;
    if (observed_display) *observed_display = nullptr;
    if (!edges_.shader || now < edges_.retry_after || draw.focus_coefficients || !region.valid() ||
        !draw.shader_resources[1] || !draw.shader_resources[2]) {
      return S_FALSE;
    }
    if (!device || !context || !draw.subtitle_constants) {
      return E_INVALIDARG;
    }
    const auto retry = [&](HRESULT reason) {
      edges_.view.Reset();
      edges_.target.Reset();
      edges_.width = edges_.height = 0u;
      edges_.retry_after = now + std::chrono::milliseconds(250);
      return reason;
    };
    // The viewport covers the analysed picture only. Moving it needs no reallocation.
    const UINT width = edge_extent(region.width(), region.tensor_content.width());
    const UINT height = edge_extent(region.height(), region.tensor_content.height());
    if (width != edges_.width || height != edges_.height) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 0u;
      desc.ArraySize = 1u;
      desc.Format = edge_format;
      desc.SampleDesc.Count = 1u;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
      Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
      Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
      HRESULT result = device->CreateTexture2D(&desc, nullptr, &texture);
      if (SUCCEEDED(result)) result = device->CreateRenderTargetView(texture.Get(), nullptr, &target);
      if (SUCCEEDED(result)) result = device->CreateShaderResourceView(texture.Get(), nullptr, &view);
      if (FAILED(result)) return retry(result);
      edges_.target = std::move(target);
      edges_.view = std::move(view);
      edges_.width = width;
      edges_.height = height;
    }
    // Use the same colour, transfer domain (b3), geometry and attached eye fields as the
    // final draw. Do not write the P010 plane or notify a diagnostic observer here.
    auto probe = draw;
    probe.pixel_shader = edges_.shader.Get();
    probe.render_targets = {edges_.target.Get(), nullptr};
    probe.render_target_count = 1u;
    probe.viewport = {0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
    probe.observe_bound_draw = nullptr;
    // Bind the white level explicitly, even for offline draws without a display.
    // The colour converter binds its own b1 before use.
    context->PSSetConstantBuffers(1u, 1u, &display_transform);
    const bool recorded = record_host_sbs_v2_draw(context, probe);
    if (recorded && observed_display) context->PSGetConstantBuffers(1u, 1u, observed_display);
    ID3D11Buffer *empty = nullptr;
    context->PSSetConstantBuffers(1u, 1u, &empty);
    if (!recorded) {
      return retry(E_FAIL);
    }
    context->GenerateMips(edges_.view.Get());
    draw.soft_edges = edges_.view.Get();
    return S_OK;
  }

  namespace {
    // A value-cached DEFAULT constant buffer: created with its first value, then rewritten only
    // when the value changes.
    template<class T>
    HRESULT upload_constants(
      ID3D11Device *device,
      ID3D11DeviceContext *context,
      Microsoft::WRL::ComPtr<ID3D11Buffer> &buffer,
      std::optional<T> &uploaded,
      const T &value
    ) {
      static_assert(sizeof(T) % 16u == 0u, "cbuffer must be 16-byte aligned");
      if (!buffer) {
        D3D11_BUFFER_DESC desc {};
        desc.ByteWidth = sizeof(T);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA initial {};
        initial.pSysMem = &value;
        Microsoft::WRL::ComPtr<ID3D11Buffer> created;
        const auto status = device ? device->CreateBuffer(&desc, &initial, &created) : E_INVALIDARG;
        if (FAILED(status)) {
          return status;
        }
        buffer = std::move(created);
        uploaded = value;
      } else if (!uploaded || !(*uploaded == value)) {
        context->UpdateSubresource(buffer.Get(), 0u, nullptr, &value, 0u, 0u);
        uploaded = value;
      }
      return S_OK;
    }
  }  // namespace

  HRESULT pass_t::upload_geometry(
    ID3D11Device *device,
    ID3D11DeviceContext *context,
    const models::host_sbs_v2_geometry_t &geometry
  ) {
    return upload_constants(device, context, geometry_buffer_, geometry_value_, geometry);
  }

  HRESULT pass_t::upload_subtitle_constants(
    ID3D11Device *device,
    ID3D11DeviceContext *context,
    const models::host_sbs_subtitle_render_constants_t &constants
  ) {
    return upload_constants(device, context, subtitle_buffer_, subtitle_value_, constants);
  }

  host_sbs_v2_draw_command_t pass_t::command(
    const output_t &output,
    const frame_t &frame,
    const subtitle_inputs_t *subtitles
  ) const noexcept {
    return {
      .render_targets = {output.target, nullptr},
      .render_target_count = 1u,
      .vertex_shader = output.vertex_shader,
      .pixel_shader = output.pixel_shader,
      .viewport = output.viewport,
      .sampler = output.sampler,
      .shader_resources = {
        frame.source,
        frame.base,
        frame.state,
      },
      .geometry_constants = geometry_buffer_.Get(),
      .subtitle_constants = subtitles ? subtitle_buffer_.Get() : nullptr,
    };
  }

  models::host_sbs_text_groups::view_t pass_t::prepare_letters(
    ID3D11DeviceContext *context, host_sbs_v2_draw_command_t &draw,
    const models::host_sbs_subtitle_render_constants_t &constants, const subtitle_inputs_t &inputs
  ) {
    draw.letters = {};
    if (!subtitles_ready_ || !inputs.complete() ||
        constants.enabled != 1u || !draw.sampler || !draw.geometry_constants || !draw.subtitle_constants ||
        !draw.shader_resources[0] || !draw.shader_resources[1] || !draw.shader_resources[2]) {
      return {};
    }
    const auto &scene = draw.shader_resources;
    const models::host_sbs_text_groups::draw_t operands {
      .inputs = {scene[0], scene[1], scene[2], inputs.text_matte, inputs.display_band, inputs.text_identity},
      .geometry = draw.geometry_constants,
      .subtitle = draw.subtitle_constants,
      .sampler = draw.sampler,
      .clock_us = inputs.clock_us,
      .colour_mode = constants.color_mode,
    };
    const auto grid = groups_.dispatch(context, inputs.text_matte, constants.source_width, constants.source_height,
                                       inputs.field, inputs.content, &operands);
    if (grid.groups) {
      draw.letters = groups_.letters();
    }
    return grid;
  }

}  // namespace platf::dxgi::host_sbs_pipeline
