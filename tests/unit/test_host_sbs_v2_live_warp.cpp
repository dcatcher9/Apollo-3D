/**
 * @file tests/unit/test_host_sbs_v2_live_warp.cpp
 * @brief Runs the Host SBS draw, Focus and the draw's letters on D3D11 WARP.
 */
#include "../tests_common.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/eye_field.h>
#include <src/host_sbs/shader_cache.h>
#include <src/host_sbs/subtitle_publication.h>
#include <src/host_sbs/subtitle_render.h>
#include <src/host_sbs/v2_geometry.h>
#include <src/platform/windows/focus_blur.h>
#include <src/platform/windows/focus_text_diagnostics.h>
#include <src/platform/windows/host_sbs_pipeline.h>
#include <src/platform/windows/host_sbs_v2_renderer.h>
#include <string>
#include <string_view>
#include <tests/fixtures/host_sbs_depth_state.h>
#include <tests/fixtures/host_sbs_draw_fields.h>
#include <utility>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;
  using host_sbs_test::draw_fields_t;
  using models::host_sbs_v2_geometry_t;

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

  struct place_t {
    float u;
    float v;
  };

  enum class warp_shader_e {
    live,
    focus,
    mapping,
    mask,
    flat,
  };

  struct subtitle_inputs_t {
    models::host_sbs_subtitle_render_constants_t constants;
    UINT width = 0u;
    UINT height = 0u;
    std::vector<std::uint32_t> matte;
    std::vector<rgba16_bits_t> snapshot;
    std::array<std::uint32_t, 32u> identity {};
  };

  /** Texts to lay over the scene, in the layout of include/host_sbs_letters.hlsl, for a picture
   * that is analysed whole. */
  struct letters_t {
    models::host_sbs_subtitle_render_constants_t constants;
    std::vector<std::uint32_t> map;  ///< half the picture's size, left eye above right eye
    std::vector<float> ink;
    std::vector<rgba32f_t> behind;
    std::vector<std::array<float, 4>> shifts;
  };

  struct draw_t {
    DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    UINT width = 0u;
    UINT height = 0u;
    const void *pixels = nullptr;
    const draw_fields_t *fields = nullptr;
    bool attach_fields = true;
    models::depth_coordinate_v2::state_words_t state = host_sbs_test::depth_state();
    host_sbs_v2_geometry_t geometry {};
    const letters_t *letters = nullptr;
    const subtitle_inputs_t *subtitle = nullptr;
    const std::vector<float> *alpha = nullptr;  ///< Focus: how much of each source pixel is person
    UINT focus_mode = 0u;
    bool hdr = false;
    platf::dxgi::focus_text_diagnostics_t::sample_t *text_sample = nullptr;
    const std::vector<float> *scene_shift = nullptr;  ///< Vary the base independently of the projected fields.
    bool produce_eyes = false;  ///< Run the production eye pass from the supplied base and rows, with zero pull-in.
  };

  UINT pixel_bytes(const DXGI_FORMAT format) {
    switch (format) {
      case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return 16u;
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
      case DXGI_FORMAT_R32G32_FLOAT:
        return 8u;
      default:
        return 4u;
    }
  }

  class live_v2_warp_fixture_t {
  public:
    bool initialize(std::string &error, const warp_shader_e shader = warp_shader_e::live,
                    const models::host_sbs_shader_cache::shader_spec *tap = nullptr) {
      namespace cache = models::host_sbs_shader_cache;
      if (const auto *cache_root = std::getenv("SUNSHINE_TEST_HOST_SBS_SHADER_CACHE")) {
        cache::configure_persistent_cache(cache_root);
      }
      constexpr D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
      if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, &requested, 1u, D3D11_SDK_VERSION, &device, nullptr, &context))) {
        error = "D3D11 feature level 11 initialization failed";
        return false;
      }
      output_format = shader == warp_shader_e::mapping ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_UNKNOWN;

      const std::filesystem::path root = SUNSHINE_SHADERS_DIR;
      const auto load = [&](const auto &specs, const std::string_view pin, const cache::shader_spec &spec) -> cache::bytecode_t {
        const auto sources = cache::snapshot_sources(root, specs);
        if (!sources || cache::source_closure_sha256(sources) != pin) {
          error = "source closure does not match its pin: " + std::string {spec.filename};
          return {};
        }
        return cache::get(sources, spec);
      };
      const auto create_pixel_shader = [&](const void *data, const std::size_t size) {
        return SUCCEEDED(device->CreatePixelShader(data, size, nullptr, &pixel_shader));
      };
      if (tap) {
        output_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        const auto code = load(cache::parallax_v2_live_diagnostic_specs, cache::parallax_v2_live_diagnostic_source_closure_sha256, *tap);
        if (!code || !create_pixel_shader(code->data(), code->size())) {
          error = "could not create the sampling diagnostic: " + error;
          return false;
        }
      } else if (shader == warp_shader_e::focus) {
        const auto pixel = compile("sbs_focus_ps.hlsl", "main_ps", "ps_5_0", error);
        const auto blur = compile("sbs_focus_blur_cs.hlsl", "main_cs", "cs_5_0", error);
        if (!pixel || !blur || !create_pixel_shader(pixel->GetBufferPointer(), pixel->GetBufferSize()) || !focus_blur.initialize(device.Get(), blur.Get())) {
          error = "could not create the Focus shaders: " + error;
          return false;
        }
      } else {
        const auto code =
          shader == warp_shader_e::live ? load(cache::parallax_v2_live_renderer_specs, cache::parallax_v2_live_renderer_source_closure_sha256, cache::parallax_v2_live_renderer) :
          shader == warp_shader_e::flat ? load(cache::sbs_flat_fallback_specs, cache::sbs_flat_fallback_source_closure_sha256, cache::sbs_flat_identity) :
                                          load(cache::parallax_v2_live_diagnostic_specs, cache::parallax_v2_live_diagnostic_source_closure_sha256, shader == warp_shader_e::mask ? cache::parallax_v2_live_mask : cache::parallax_v2_live_mapping);
        if (!code || !create_pixel_shader(code->data(), code->size())) {
          error = "could not create the pixel shader: " + error;
          return false;
        }
      }
      const auto vertex = load(cache::parallax_v2_live_renderer_specs, cache::parallax_v2_live_renderer_source_closure_sha256, cache::sbs_reprojection_vertex);
      if (!vertex || FAILED(device->CreateVertexShader(vertex->data(), vertex->size(), nullptr, &vertex_shader))) {
        error = "could not create the vertex shader: " + error;
        return false;
      }

      D3D11_SAMPLER_DESC sampler_desc {};
      sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
      if (FAILED(device->CreateSamplerState(&sampler_desc, &sampler))) {
        error = "could not create the linear sampler";
        return false;
      }
      return true;
    }

    using prepare_draw_t = std::function<void(ID3D11Device *, ID3D11DeviceContext *, platf::dxgi::host_sbs_v2_draw_command_t &)>;

    bool render(const draw_t &draw, std::vector<std::byte> &packed_output, std::string &error,
                const prepare_draw_t &prepare = {}) {
      const auto &fields = *draw.fields;
      const std::size_t source_pixels = std::size_t {draw.width} * draw.height;
      const auto color = texture(draw.format, draw.width, draw.height, draw.pixels);
      // The base carries the attached fields even when its values do not affect the draw.
      const std::vector<float> scene(std::size_t {fields.width} * fields.height, 0.1f);
      const auto base = texture(DXGI_FORMAT_R32_FLOAT, fields.width, fields.height,
                                draw.scene_shift ? draw.scene_shift->data() : scene.data());
      const auto rows = texture(DXGI_FORMAT_R32_FLOAT, fields.row_width, fields.row_height, fields.rows.data());
      const auto eyes = draw.produce_eyes ? produce_eyes(fields, base.Get(), rows.Get()) :
                                            texture(DXGI_FORMAT_R32_FLOAT, fields.width, 2u * fields.height, fields.eyes.data());
      const auto state = structured(draw.state.data(), sizeof(draw.state), sizeof(draw.state));
      const auto geometry = constants(draw.geometry);
      if (!color || !base || !eyes || !rows || !state || !geometry ||
          (draw.attach_fields && !models::host_sbs_eye_field::attach(base.Get(), eyes.Get(), rows.Get()))) {
        error = "could not create the operands of the draw";
        return false;
      }

      D3D11_TEXTURE2D_DESC output_desc {};
      output_desc.Width = 2u * draw.width;
      output_desc.Height = draw.height;
      output_desc.MipLevels = output_desc.ArraySize = output_desc.SampleDesc.Count = 1u;
      output_desc.Format = output_format == DXGI_FORMAT_UNKNOWN ? draw.format : output_format;
      output_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11RenderTargetView> target;
      if (FAILED(device->CreateTexture2D(&output_desc, nullptr, &output)) || FAILED(device->CreateRenderTargetView(output.Get(), nullptr, &target))) {
        error = "could not create the packed render target";
        return false;
      }
      constexpr float untouched[4] {0.91f, 0.13f, 0.77f, 0.42f};
      context->ClearRenderTargetView(target.Get(), untouched);

      platf::dxgi::host_sbs_v2_draw_command_t command {
        .render_targets = {target.Get(), nullptr},
        .vertex_shader = vertex_shader.Get(),
        .pixel_shader = pixel_shader.Get(),
        .viewport = {0.0f, 0.0f, float(output_desc.Width), float(output_desc.Height), 0.0f, 1.0f},
        .sampler = sampler.Get(),
        .shader_resources = {color.Get(), base.Get(), state.Get()},
        .geometry_constants = geometry.Get(),
      };
      ComPtr<ID3D11Buffer> text_constants;
      std::array<ComPtr<ID3D11ShaderResourceView>, 4> letters;
      if (draw.letters) {
        const auto &text = *draw.letters;
        text_constants = constants(text.constants);
        letters = {
          texture(DXGI_FORMAT_R32_UINT, draw.width / 2u, draw.height, text.map.data()),
          texture(DXGI_FORMAT_R32_FLOAT, draw.width, draw.height, text.ink.data()),
          texture(DXGI_FORMAT_R32G32B32A32_FLOAT, draw.width, draw.height, text.behind.data()),
          structured(text.shifts.data(), text.shifts.size() * sizeof(text.shifts[0]), sizeof(text.shifts[0])),
        };
        for (std::size_t index = 0u; index < letters.size(); ++index) {
          command.letters[index] = letters[index].Get();
        }
      }
      std::array<ComPtr<ID3D11ShaderResourceView>, 3> subtitle;
      if (draw.subtitle) {
        const auto &text = *draw.subtitle;
        text_constants = constants(text.constants);
        subtitle = {
          texture(DXGI_FORMAT_R32_UINT, text.width, text.height, text.matte.data()),
          texture(DXGI_FORMAT_R16G16B16A16_FLOAT, text.width, text.height, text.snapshot.data()),
          structured(text.identity.data(), sizeof(text.identity), sizeof(std::uint32_t)),
        };
      }
      command.subtitle_constants = text_constants.Get();

      ComPtr<ID3D11ShaderResourceView> focus_view;
      ComPtr<ID3D11Buffer> focus_constants;
      if (draw.focus_mode) {
        // A zero slope and the supplied offset for each pixel give an exactly known coverage.
        const UINT stride = std::max(160u, draw.width);
        const UINT plane = stride * std::max(160u, draw.height);
        std::vector<float> coefficients(8u * plane);
        if (draw.focus_mode == 2u) {
          std::fill_n(coefficients.data() + 5 * plane, plane, 0.25f);
        }
        for (UINT y = 0; y < draw.height; ++y) {
          std::copy_n(draw.alpha->data() + y * draw.width, draw.width, coefficients.data() + plane + y * stride);
        }
        focus_view = structured(coefficients.data(), coefficients.size() * sizeof(float), sizeof(float));
        focus_constants = constants(std::array {draw.width, draw.height, draw.hdr ? 2u : 0u, 0u});
        command.focus_text = {subtitle[0].Get(), subtitle[1].Get(), subtitle[2].Get()};
        command.focus_coefficients = focus_view.Get();
        command.focus_constants = focus_constants.Get();
        if (!focus_blur.prepare(device.Get(), context.Get(), command, draw.width, draw.height)) {
          error = "could not prepare the Focus background";
          return false;
        }
      }
      if (draw.text_sample) {
        if (!text_diagnostics) {
          const auto code = compile("sbs_focus_text_stats_cs.hlsl", "main_cs", "cs_5_0", error);
          text_diagnostics.emplace();
          if (!code || !text_diagnostics->initialize(device.Get(), code.Get())) {
            return false;
          }
        }
        if (!text_diagnostics->attach(device.Get(), command)) {
          return false;
        }
      }
      if (prepare) {
        prepare(device.Get(), context.Get(), command);
      }
      if (!platf::dxgi::record_host_sbs_v2_draw(context.Get(), command)) {
        error = "the draw recorder rejected complete operands";
        return false;
      }
      if (draw.text_sample) {
        text_diagnostics->finish(context.Get(), command, 23, 21, "test", true);
      }
      if (!everything_unbound(draw.focus_mode != 0u)) {
        error = "the draw left resources bound";
        return false;
      }

      output_desc.Usage = D3D11_USAGE_STAGING;
      output_desc.BindFlags = 0u;
      output_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Texture2D> staging;
      D3D11_MAPPED_SUBRESOURCE mapped {};
      if (FAILED(device->CreateTexture2D(&output_desc, nullptr, &staging))) {
        error = "could not create the staging texture";
        return false;
      }
      context->CopyResource(staging.Get(), output.Get());
      if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        error = "could not read the packed picture";
        return false;
      }
      const std::size_t row_bytes = std::size_t {output_desc.Width} * pixel_bytes(output_desc.Format);
      packed_output.resize(row_bytes * draw.height);
      for (UINT y = 0; y < draw.height; ++y) {
        std::memcpy(packed_output.data() + y * row_bytes, static_cast<const std::byte *>(mapped.pData) + std::size_t {y} * mapped.RowPitch, row_bytes);
      }
      context->Unmap(staging.Get(), 0);
      if (draw.text_sample && !text_diagnostics->poll(context.Get(), *draw.text_sample)) {
        error = "Missing text statistics after the later packed readback completed";
        return false;
      }
      return packed_output.size() == 2u * source_pixels * pixel_bytes(output_desc.Format);
    }

  private:
    ComPtr<ID3D11ShaderResourceView> produce_eyes(const draw_fields_t &fields, ID3D11ShaderResourceView *base, ID3D11ShaderResourceView *rows) {
      namespace cache = models::host_sbs_shader_cache;
      const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::parallax_v2_producer_specs);
      if (!base || !rows || !sources || cache::source_closure_sha256(sources) != cache::parallax_v2_producer_source_closure_sha256) {
        return {};
      }
      const auto code = cache::get(sources, cache::depth_field_eyes);
      const UINT w = fields.width, h = fields.height;
      // Full picture, no padding. The first two uint2s are cells and field_cells.
      const auto picture = constants(std::array<UINT, 16> {w, h, w, h});
      const auto pull = texture(DXGI_FORMAT_R32_FLOAT, w, h, std::vector<float>(w * h).data());
      const CD3D11_TEXTURE2D_DESC desc {DXGI_FORMAT_R32_FLOAT, w, 2u * h, 1u, 1u, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
      ComPtr<ID3D11ComputeShader> shader;
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11UnorderedAccessView> target;
      ComPtr<ID3D11ShaderResourceView> eyes;
      if (!code || !pull || !picture || FAILED(device->CreateComputeShader(code->data(), code->size(), nullptr, &shader)) ||
          FAILED(device->CreateTexture2D(&desc, nullptr, &output)) || FAILED(device->CreateUnorderedAccessView(output.Get(), nullptr, &target)) ||
          FAILED(device->CreateShaderResourceView(output.Get(), nullptr, &eyes))) {
        return {};
      }
      ID3D11ShaderResourceView *inputs[] {base, pull.Get(), rows};
      context->CSSetShader(shader.Get(), nullptr, 0u);
      context->CSSetConstantBuffers(0u, 1u, picture.GetAddressOf());
      context->CSSetSamplers(0u, 1u, sampler.GetAddressOf());
      context->CSSetShaderResources(0u, 3u, inputs);
      context->CSSetUnorderedAccessViews(0u, 1u, target.GetAddressOf(), nullptr);
      context->Dispatch(h, 1u, 1u);
      context->ClearState();
      return eyes;
    }

    /** Focus is compiled here, once for all tests. */
    ComPtr<ID3DBlob> compile(const char *file, const char *entry, const char *target, std::string &error) {
      static std::map<std::string, ComPtr<ID3DBlob>> compiled;
      auto &code = compiled[file];
      if (code) {
        return code;
      }
      ComPtr<ID3DBlob> errors;
      const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / file;
      if (FAILED(D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
        error = errors ? static_cast<const char *>(errors->GetBufferPointer()) : "missing shader";
      }
      return code;
    }

    ComPtr<ID3D11ShaderResourceView> texture(const DXGI_FORMAT format, const UINT width, const UINT height, const void *pixels) {
      const CD3D11_TEXTURE2D_DESC desc {format, width, height, 1u, 1u, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE};
      const D3D11_SUBRESOURCE_DATA data {pixels, width * pixel_bytes(format), 0u};
      ComPtr<ID3D11Texture2D> image;
      ComPtr<ID3D11ShaderResourceView> view;
      if (SUCCEEDED(device->CreateTexture2D(&desc, &data, &image))) {
        device->CreateShaderResourceView(image.Get(), nullptr, &view);
      }
      return view;
    }

    ComPtr<ID3D11ShaderResourceView> structured(const void *data, const std::size_t size, const std::size_t stride) {
      const CD3D11_BUFFER_DESC desc {UINT(size), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE, 0u, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, UINT(stride)};
      const D3D11_SUBRESOURCE_DATA initial {data, 0u, 0u};
      ComPtr<ID3D11Buffer> buffer;
      ComPtr<ID3D11ShaderResourceView> view;
      if (SUCCEEDED(device->CreateBuffer(&desc, &initial, &buffer))) {
        device->CreateShaderResourceView(buffer.Get(), nullptr, &view);
      }
      return view;
    }

    template<class Constants>
    ComPtr<ID3D11Buffer> constants(const Constants &values) {
      const CD3D11_BUFFER_DESC desc {sizeof(values), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_IMMUTABLE};
      const D3D11_SUBRESOURCE_DATA initial {&values, 0u, 0u};
      ComPtr<ID3D11Buffer> buffer;
      device->CreateBuffer(&desc, &initial, &buffer);
      return buffer;
    }

    /** The geometry at b2 is the only thing the recorder may leave behind. */
    bool everything_unbound(const bool compute_too) {
      std::array<ComPtr<ID3D11ShaderResourceView>, 23> views;
      std::array<ComPtr<ID3D11Buffer>, 5> buffers;
      context->PSGetShaderResources(0u, 16u, views[0].GetAddressOf());
      context->PSGetConstantBuffers(3u, 2u, buffers[0].GetAddressOf());
      if (compute_too) {
        context->CSGetShaderResources(0u, 7u, views[16].GetAddressOf());
        context->CSGetConstantBuffers(2u, 3u, buffers[2].GetAddressOf());
      }
      const auto empty = [](const auto &pointer) {
        return !pointer;
      };
      return std::ranges::all_of(views, empty) && std::ranges::all_of(buffers, empty);
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vertex_shader;
    ComPtr<ID3D11PixelShader> pixel_shader;
    platf::dxgi::focus_blur_t focus_blur;
    std::optional<platf::dxgi::focus_text_diagnostics_t> text_diagnostics;
    ComPtr<ID3D11SamplerState> sampler;
    DXGI_FORMAT output_format = DXGI_FORMAT_UNKNOWN;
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

  /** Focus inputs that belong to the default state of `draw_t`. */
  subtitle_inputs_t make_subtitle_inputs(const UINT width, const UINT height, const UINT field_width = 0u, const UINT field_height = 0u) {
    namespace v2 = models::depth_coordinate_v2;
    const auto state = host_sbs_test::depth_state();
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
    id[4] = 1u;
    id[6] = 7u;
    id[8] = width;
    id[9] = height;
    id[11] = height;
    id[12] = id[18] = field_width == 0u ? width : field_width;
    id[13] = id[19] = field_height == 0u ? height : field_height;
    id[20] = id[24] = state[v2::state_clock_low];
    id[21] = id[25] = state[v2::state_clock_high];
    id[22] = v2::text_identity_recipe;
    id[23] = 1u;
    id[26] = 1u;
    return input;
  }

  template<class T>
  std::vector<T> unpack(const std::vector<std::byte> &bytes) {
    std::vector<T> result(bytes.size() / sizeof(T));
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
  }
  /** A picture without any two alike neighbours, so that a wrong place shows. */
  std::vector<bgra8_t> make_noise(const UINT width, const UINT height) {
    std::vector<bgra8_t> pixels(std::size_t {width} * height);
    std::uint32_t value = 1u;
    for (auto &pixel : pixels) {
      value = value * 1664525u + 1013904223u;
      pixel = {std::uint8_t(value >> 24u), std::uint8_t(value >> 16u), std::uint8_t(value >> 8u), 0xffu};
    }
    return pixels;
  }

  /** Waves, a near square that stands out of them, and rows that move up and down. */
  draw_fields_t make_scene_fields(const UINT width, const UINT height, const std::array<unsigned, 4> content) {
    const float w = float(content[2] - content[0]), h = float(content[3] - content[1]);
    return host_sbs_test::make_draw_fields(
      width,
      height,
      content,
      [=](const unsigned x, const unsigned y, const int eye_sign) {
        const float u = (float(x) + 0.5f) / w, v = (float(y) + 0.5f) / h;
        const bool square = u > 0.4f && u < 0.6f && v > 0.3f && v < 0.8f;
        return square ? 0.11f : 0.02f * std::sin(11.0f * u + 5.0f * v) - 0.01f - 0.004f * float(eye_sign) * std::cos(17.0f * u);
      },
      [](const float u, const float v) {
        return 0.02f * std::sin(7.0f * u) * std::sin(9.0f * v);
      }
    );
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
  const auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
  ASSERT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .alpha = &alpha, .focus_mode = 2u}, bytes, error)) << error;
  const auto out = unpack<rgba32f_t>(bytes);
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
  const auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
  ASSERT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .alpha = &alpha, .focus_mode = 1u, .hdr = true}, bytes, error)) << error;
  const auto out = unpack<rgba32f_t>(bytes);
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
  const auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
  ASSERT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .alpha = &alpha, .focus_mode = 1u}, bytes, error)) << error;
  const auto out = unpack<rgba32f_t>(bytes);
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
  auto text = make_subtitle_inputs(w, h);
  std::vector<rgba32f_t> source(w * h, {0, 0, 0, 1});
  source[y * w + x] = source[y * w + 96] = {1, 1, 1, 1};
  text.matte[y * w + x] = 1;
  text.snapshot[y * w + x] = {0x3c00, 0x3c00, 0x3c00, 0x3c00};
  const auto fields = host_sbs_test::constant_draw_fields(w, h, 1.5f / w);
  const std::vector<float> alpha(w * h);
  std::string error;
  live_v2_warp_fixture_t focus, ordinary;
  ASSERT_TRUE(focus.initialize(error, warp_shader_e::focus)) << error;
  ASSERT_TRUE(ordinary.initialize(error)) << error;
  platf::dxgi::focus_text_diagnostics_t::sample_t sample {};
  const auto render = [&](live_v2_warp_fixture_t &warp, UINT mode, const subtitle_inputs_t *mask, bool capture = false) {
    std::vector<std::byte> bytes;
    EXPECT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .subtitle = mask,
      .alpha = &alpha, .focus_mode = mode, .text_sample = capture ? &sample : nullptr}, bytes, error)) << error;
    return unpack<rgba32f_t>(bytes);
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
  auto text = make_subtitle_inputs(64, 32, w, h);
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
  const auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
  const std::vector<float> alpha(w * h, 0.5f);
  ASSERT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .geometry = roi, .subtitle = &text,
    .alpha = &alpha, .focus_mode = 2u, .hdr = true, .text_sample = &sample}, bytes, error)) << error;
  EXPECT_EQ(sample.counts, (std::array<UINT, 10> {1, 1, 0, 0, 1, 0, 0, 1, 1, 1}));
  const auto out = unpack<rgba32f_t>(bytes);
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
  std::vector<float> alpha(w * h, 0.f);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      if (x >= 16 && x < 48 && y >= 16 && y < 48) {
        source[y * w + x] = x < 32 ? rgba32f_t {0, 1, 0, 1} : rgba32f_t {0, 0, 1, 1};
      }
      if (x < 32) alpha[y * w + x] = 1.f;
    }
  }
  {
    std::string error;
    live_v2_warp_fixture_t warp;
    ASSERT_TRUE(warp.initialize(error, warp_shader_e::focus)) << error;
    std::vector<std::byte> bytes;
    const auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
    ASSERT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .geometry = roi, .alpha = &alpha, .focus_mode = 1u}, bytes, error)) << error;
    const auto out = unpack<rgba32f_t>(bytes);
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

TEST(HostSbsV2LiveWarpGpuTest, ConstantFieldMovesTheEyesOppositeWaysAndKeepsTheSidesFilled) {
  constexpr UINT w = 160, h = 24;
  const auto source = make_noise(w, h);
  std::string error;
  live_v2_warp_fixture_t live, mask;
  ASSERT_TRUE(live.initialize(error)) << error;
  ASSERT_TRUE(mask.initialize(error, warp_shader_e::mask)) << error;
  // Positive is in front of the screen: the left eye sees the picture further right.
  for (const int moved : {0, 7, -7}) {
    SCOPED_TRACE(moved);
    const auto fields = host_sbs_test::constant_draw_fields(64u, 24u, float(moved) / w);
    const draw_t draw {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h, .pixels = source.data(), .fields = &fields};
    std::vector<std::byte> bytes, mask_bytes;
    ASSERT_TRUE(live.render(draw, bytes, error)) << error;
    ASSERT_TRUE(mask.render(draw, mask_bytes, error)) << error;
    const auto packed = unpack<bgra8_t>(bytes), beside = unpack<bgra8_t>(mask_bytes);
    int wrong = 0, wrong_mask = 0;
    for (int y = 0; y < int(h); ++y) {
      for (int x = 0; x < int(2 * w); ++x) {
        const int place = x < int(w) ? x - moved : x - int(w) + moved;
        const bool outside = place < 0 || place >= int(w);
        wrong += packed[y * 2 * w + x] != source[y * w + std::clamp(place, 0, int(w) - 1)];
        wrong_mask += beside[y * 2 * w + x] != bgra8_t {0u, 0u, std::uint8_t(outside ? 255u : 0u), 255u};
      }
    }
    EXPECT_EQ(wrong, 0);
    EXPECT_EQ(wrong_mask, 0);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, InsetPictureFillsItsInteriorAndOnlyCoversTheProjectedDesktop) {
  constexpr UINT w = 160, h = 64;
  std::vector<rgba32f_t> source(w * h);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      source[y * w + x] = x >= 20 && x < 140 && y >= 8 && y < 56 ?
          rgba32f_t {0, float(x) / w, 1, 1} : rgba32f_t {1, float(x + 2 * y) / w, 0, 1};
    }
  }
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  const host_sbs_v2_geometry_t box {
    .picture_left = 0.125f, .picture_top = 0.125f, .picture_right = 0.875f, .picture_bottom = 0.875f,
  };
  const std::vector<float> flat(w * h, 0.0f);
  for (const int dx : {-8, 8}) {
    auto fields = host_sbs_test::constant_draw_fields(w, h, float(dx) / w);
    std::fill(fields.rows.begin(), fields.rows.end(), 4.0f / h);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields,
                             .geometry = box, .scene_shift = &flat}, bytes, error)) << error;
    const auto output = unpack<rgba32f_t>(bytes);
    for (UINT eye : {0u, w}) {
      for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) {
          const auto &p = output[2 * w * y + eye + x];
          const auto &s = source[y * w + x];
          const int projected_x = int(x) + (eye ? dx : -dx);
          const bool projected = projected_x >= 20 && projected_x < 140 && y >= 4 && y < 52;
          const bool picture = s.b == 1.0f || projected;
          ASSERT_NEAR(p.r, picture ? 0.0f : 1.0f, 0.001f) << eye << "," << x << "," << y;
          ASSERT_NEAR(p.b, picture ? 1.0f : 0.0f, 0.001f);
          if (s.r > 0.0f) {
            // The outermost colour taps clamp to the first and last texel centres.
            ASSERT_NEAR(p.g, projected ? float(projected_x) / w : s.g, 0.002f);
          }
        }
      }
      EXPECT_NEAR(output[2 * w * 32 + eye + 80].g, float(80 + (eye ? dx : -dx)) / w, 0.001f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, InsetPictureUsesTheShownColumnForBothEyesAndTapersTheFullRowStep) {
  constexpr UINT w = 160, h = 80;
  // Read back pixel centres directly from the two colour ramps.
  std::vector<rgba32f_t> source(w * h);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      source[y * w + x] = {x + 0.5f, y + 0.5f, 0, 1};
    }
  }
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (bool cropped : {false, true}) {
    SCOPED_TRACE(cropped);
    const host_sbs_v2_geometry_t box {
      .video_roi_active = cropped ? 1.0f : 0.0f,
      .video_roi_left = 0.125f, .video_roi_top = 0.25f, .video_roi_right = 0.875f, .video_roi_bottom = 0.75f,
      .tensor_content_right = w, .tensor_content_bottom = h,
      .picture_left = 0.125f, .picture_top = 0.25f, .picture_right = 0.875f, .picture_bottom = 0.75f,
    };
    const float width = cropped ? 120.f : float(w), height = cropped ? 40.f : float(h);
    for (bool sloped : {false, true}) {
      SCOPED_TRACE(sloped);
      const auto lift = [sloped](float x) { return sloped ? 2.f + 0.02f * x : 6.f; };
      const auto fields = host_sbs_test::make_draw_fields(
        w, h, {0u, 0u, w, h},
        [=](unsigned, unsigned, int) { return 8.f / width; },
        [=](float u, float) { return lift((cropped ? 20.f : 0.f) + u * width) / height; }
      );
      std::vector<std::byte> bytes;
      ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields,
                               .geometry = box}, bytes, error)) << error;
      const auto output = unpack<rgba32f_t>(bytes);
      for (UINT eye : {0u, w}) {
        // The raw horizontal lookup exits the crop in just one eye. Even
        // there the displayed column determines the same row law.
        for (UINT x : {27u, 28u, 30u, 129u, 131u, 132u}) {
          const auto &p = output[2 * w * 35 + eye + x];
          EXPECT_NEAR(p.g, 35.5f + lift(p.r), 0.01f) << eye << "," << x;
        }
        if (!sloped) {
          // At 3.5 pixels from the bottom the taper still sees a six-pixel step.
          constexpr float room = 3.5f;
          constexpr float expected = 60.f - (room / 3.f + room * room / (9.f * 6.f));
          EXPECT_NEAR(output[2 * w * 56 + eye + 80].g, expected, 0.01f);
        }
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, CroppedPictureCoversTopAndBottomByProjectedAreaAlone) {
  constexpr UINT w = 160, h = 80;
  const host_sbs_v2_geometry_t box {
    .video_roi_active = 1.0f, .video_roi_top = 0.25f, .video_roi_bottom = 0.75f,
    .tensor_content_right = w, .tensor_content_bottom = h,
    .picture_top = 0.25f, .picture_right = 1.0f, .picture_bottom = 0.75f,
  };
  std::vector<rgba32f_t> source(w * h, {1, 0, 0, 1});
  std::fill(source.begin() + 20 * w, source.begin() + 60 * w, rgba32f_t {0, 1, 0, 1});
  // Keep the projected geometry identical over zero, weak, interrupted and solid base shifts.
  std::vector<float> base(w * h, 0.0f);
  for (UINT y = 0; y < h; ++y) {
    std::fill_n(base.begin() + y * w + 40, 40, 0.014f);
    std::fill_n(base.begin() + y * w + 80, 40, (y / 4) % 2 ? 0.04f : 0.0f);
    std::fill_n(base.begin() + y * w + 120, 40, 0.04f);
  }
  auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
  std::string error;
  live_v2_warp_fixture_t live, mask;
  ASSERT_TRUE(live.initialize(error)) << error;
  ASSERT_TRUE(mask.initialize(error, warp_shader_e::mask)) << error;
  for (const float lift : {-6.0f, -5.625f, -5.125f, 0.0f, 5.125f, 5.625f, 6.0f}) {
    SCOPED_TRACE(lift);
    std::fill(fields.rows.begin(), fields.rows.end(), lift / 40.0f);
    const draw_t draw {
      .width = w, .height = h, .pixels = source.data(), .fields = &fields,
      .state = host_sbs_test::depth_state({.front = 8.0f}), .geometry = box, .scene_shift = &base,
    };
    std::vector<std::byte> bytes, mask_bytes;
    ASSERT_TRUE(live.render(draw, bytes, error)) << error;
    ASSERT_TRUE(mask.render(draw, mask_bytes, error)) << error;
    const auto output = unpack<rgba32f_t>(bytes), coverage = unpack<rgba32f_t>(mask_bytes);
    for (UINT eye : {0u, w}) {
      for (UINT distance = 0; distance < 8; ++distance) {
        for (bool top : {true, false}) {
          const UINT y = top ? 19 - distance : 60 + distance;
          const float area = std::clamp((top ? lift : -lift) - float(distance), 0.0f, 1.0f);
          for (UINT x : {20u, 60u, 100u, 140u}) {
            const UINT i = 2 * w * y + eye + x;
            SCOPED_TRACE(::testing::Message() << eye << "," << x << "," << y);
            EXPECT_NEAR(output[i].g, area, 0.002f);
            EXPECT_NEAR(output[i].r, 1.0f - area, 0.002f);
            EXPECT_NEAR(output[i].a, 1.0f, 0.002f);
            EXPECT_NEAR(coverage[i].b, area, 0.002f);
          }
        }
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, CroppedCornersUseSignedRowDistanceForEveryExteriorTap) {
  constexpr UINT w = 192, h = 128, columns = 160, rows = 96;
  std::string error;
  live_v2_warp_fixture_t live, mask;
  ASSERT_TRUE(live.initialize(error)) << error;
  ASSERT_TRUE(mask.initialize(error, warp_shader_e::mask)) << error;
  for (UINT offset : {0u, 1u}) {
    // Move both crop edges through the two possible pixel-quad alignments.
    const UINT left = 16 + offset, top = 16 + offset, right = left + columns, bottom = top + rows;
    const host_sbs_v2_geometry_t box {
      .video_roi_active = 1.f,
      .video_roi_left = float(left) / w, .video_roi_top = float(top) / h,
      .video_roi_right = float(right) / w, .video_roi_bottom = float(bottom) / h,
      .tensor_content_right = columns, .tensor_content_bottom = rows,
      .picture_left = float(left) / w, .picture_top = float(top) / h,
      .picture_right = float(right) / w, .picture_bottom = float(bottom) / h,
    };
    std::vector<rgba32f_t> source(w * h, {1, 0, 0, 1});
    for (UINT y = top; y < bottom; ++y) {
      std::fill_n(source.begin() + y * w + left, columns, rgba32f_t {0, 1, 0, 1});
    }
    for (const float shift : {6.f, 0.25f}) {
      auto fields = host_sbs_test::constant_draw_fields(columns, rows, shift / columns);
      for (int lift : {-1, 0, 1}) {
        SCOPED_TRACE(::testing::Message() << "offset=" << offset << " shift=" << shift << " lift=" << lift);
        std::fill(fields.rows.begin(), fields.rows.end(), float(lift) / rows);
        const draw_t draw {.width = w, .height = h, .pixels = source.data(), .fields = &fields, .geometry = box};
        std::vector<std::byte> bytes, mask_bytes;
        ASSERT_TRUE(live.render(draw, bytes, error)) << error;
        ASSERT_TRUE(mask.render(draw, mask_bytes, error)) << error;
        const auto pixels = unpack<rgba32f_t>(bytes), coverage = unpack<rgba32f_t>(mask_bytes);
        for (UINT eye : {0u, w}) {
          for (UINT y : {top - 1, top, top + 1, h / 2, bottom - 2, bottom - 1, bottom}) {
            const int origin = int(y) + lift;
            const bool on_row = origin >= int(top) && origin < int(bottom);
            for (UINT d = 0; d <= 6; ++d) {
              const UINT x = eye ? left - 1 - d : right + d;
              const UINT i = 2 * w * y + eye + x;
              // One field cell per pixel. At the crop's last segment the
              // outermost contributing tap is exactly half covered.
              const float side = shift == 0.25f ? (d == 0 ? 0.125f : 0.f) :
                                                 (d < 5 ? 1.f : d == 5 ? 0.875f : 0.f);
              const float area = on_row ? side : 0.f;
              SCOPED_TRACE(::testing::Message() << "eye offset=" << eye << " x=" << x << " y=" << y);
              EXPECT_NEAR(coverage[i].b, area, 0.002f);
              EXPECT_NEAR(pixels[i].g, area, 0.002f);
              EXPECT_NEAR(pixels[i].r, 1.f - area, 0.002f);
            }
          }
        }
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, RotatedTapsProjectIndependentlyAcrossBothAxesAtACorner) {
  constexpr UINT w = 160, h = 80;
  const host_sbs_v2_geometry_t box {
    .picture_left = 0.125f, .picture_top = 0.25f, .picture_right = 0.875f, .picture_bottom = 0.75f,
  };
  std::vector<rgba32f_t> source(w * h, {1, 0, 0, 1});
  for (UINT y = 20; y < 60; ++y) {
    std::fill_n(source.begin() + y * w + 20, 120, rgba32f_t {0, 1, 0, 1});
  }
  auto fields = host_sbs_test::constant_draw_fields(w, h, 6.5f / w);
  std::fill(fields.rows.begin(), fields.rows.end(), 5.25f / h);
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields,
                           .state = host_sbs_test::depth_state({.front = 0.0f}), .geometry = box}, bytes, error)) << error;
  const auto output = unpack<rgba32f_t>(bytes);
  // Only the lowest tap reaches the picture on row 14. It lies in the
  // left half of the pixel, so it crosses the right corner only.
  for (UINT eye : {0u, w}) {
    const UINT edge = eye ? 13u : 146u;
    const auto &corner = output[2 * w * 14 + eye + edge];
    EXPECT_NEAR(corner.g, eye ? 0.0f : 0.25f, 0.002f);
    EXPECT_NEAR(corner.r, eye ? 1.0f : 0.75f, 0.002f);
    EXPECT_NEAR(output[2 * w * 15 + eye + edge].g, 0.5f, 0.002f);
    EXPECT_NEAR(output[2 * w * 14 + eye + 80].g, 0.25f, 0.002f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, CroppedPictureCrossesEachSideOnlyInTheProjectingEye) {
  constexpr UINT w = 160, h = 80;
  const host_sbs_v2_geometry_t box {
    .video_roi_active = 1.0f, .video_roi_left = 0.125f, .video_roi_right = 0.875f,
    .tensor_content_right = w, .tensor_content_bottom = h,
    .picture_left = 0.125f, .picture_right = 0.875f, .picture_bottom = 1.0f,
  };
  std::vector<rgba32f_t> source(w * h, {1, 0, 0, 1});
  for (UINT y = 0; y < h; ++y) {
    std::fill_n(source.begin() + y * w + 20, 120, rgba32f_t {0, 1, 0, 1});
  }
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (const float dx : {-6.0f, 0.0f, 6.0f}) {
    SCOPED_TRACE(dx);
    const auto fields = host_sbs_test::constant_draw_fields(w, h, dx / 120.0f);
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields,
                             .geometry = box}, bytes, error)) << error;
    const auto output = unpack<rgba32f_t>(bytes);
    for (UINT eye : {0u, w}) {
      const float shift = eye ? -dx : dx;
      for (UINT y : {10u, 40u, 70u}) {
        const UINT row = 2 * w * y + eye;
        for (UINT distance : {0u, 4u, 7u}) {
          EXPECT_NEAR(output[row + 19 - distance].g, -shift > float(distance) ? 1.0f : 0.0f, 0.002f);
          EXPECT_NEAR(output[row + 140 + distance].g, shift > float(distance) ? 1.0f : 0.0f, 0.002f);
        }
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, CommonRowChoiceKeepsFrontDisparityInFront) {
  constexpr UINT w = 192u, h = 32u;
  const auto source = make_noise(w, h);
  std::string error;
  live_v2_warp_fixture_t mapping;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::mapping)) << error;
  // The sum of the two shifts is +0.5 cells above the step and +4.5 below.
  // One eye changes by eight cells, the other by minus four. Choosing rows
  // per eye would give -0.5 cells a quarter of the way down.
  for (const int side : {-1, 1}) {
    SCOPED_TRACE(side);
    const auto fields = host_sbs_test::make_draw_fields(
      w, h / 2u, {0u, 0u, w, h / 2u},
      [=](unsigned, unsigned y, int eye) {
        return (y < 8u ? 0.25 : eye == side ? 8.25 : -3.75) / w;
      },
      [](float, float) { return 0.0f; }
    );
    const draw_t draw {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h, .pixels = source.data(), .fields = &fields};
    std::vector<std::byte> bytes;
    ASSERT_TRUE(mapping.render(draw, bytes, error)) << error;
    const auto places = unpack<place_t>(bytes);
    for (const UINT y : {15u, 16u}) {
      const UINT centre = y * 2u * w + w / 2u;
      const auto &left = places[centre], &right = places[centre + w];
      EXPECT_NEAR((right.u - left.u) * w, y == 15u ? 1.5f : 3.5f, 0.001f);
      EXPECT_NEAR(right.v, left.v, 1.0e-6f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, SteepRowTransitionMixesVisibleColoursWithoutSamplingTheHiddenStrip) {
  constexpr UINT w = 192u, h = 32u;
  std::vector<rgba32f_t> source(w * h);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      const auto distance = std::abs(int(x) - int(w / 2u));
      source[y * w + x] = distance <= 1 ? rgba32f_t {1, 0, 0, 1} :
                          distance >= 11 ? rgba32f_t {0, 0, 1, 1} : rgba32f_t {0, 1, 0, 1};
    }
  }
  const auto fields = host_sbs_test::make_draw_fields(
    w, h / 2u, {0u, 0u, w, h / 2u},
    [](unsigned, unsigned y, int) { return y < 8u ? 0.0 : 12.0 / w; },
    [](float, float) { return 0.0f; }
  );
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
  const auto pixels = unpack<rgba32f_t>(bytes);
  for (const UINT eye : {0u, w}) {
    for (const UINT y : {15u, 16u}) {
      const auto &pixel = pixels[y * 2u * w + eye + w / 2u];
      const float lower = y == 15u ? 0.25f : 0.75f;
      EXPECT_NEAR(pixel.r, 1.0f - lower, 0.001f);
      EXPECT_NEAR(pixel.g, 0.0f, 0.001f);
      EXPECT_NEAR(pixel.b, lower, 0.001f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, ASlopingEdgeOutsideThePixelDoesNotColourItsInterior) {
  constexpr UINT w = 256u, h = 32u;
  std::vector<rgba32f_t> source(w * h);
  for (UINT i = 0; i < source.size(); ++i) {
    source[i] = std::abs(int(i % w) - int(w / 2u)) <= 2 ? rgba32f_t {1, 0, 0, 1} : rgba32f_t {0, 1, 0, 1};
  }
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (const int side : {-1, 1}) {
    SCOPED_TRACE(side);
    // The immediate rows shear by three cells per row. Across the entire
    // pixel the origin stays within 1.5 cells of the red centre. Two rows
    // away, one sloping edge rules out a pair of translated surfaces.
    const auto fields = host_sbs_test::make_draw_fields(
      w, h, {0u, 0u, w, h},
      [=](unsigned x, unsigned y, int eye) {
        const int dy = int(y) - int(h / 2u);
        const double slope = side * dy >= 2 ? -0.5 * eye * (int(x) - int(w / 2u)) : 0.0;
        return ((std::abs(dy) < 2 ? 3 : 12) * std::clamp(dy, -1, 1) + slope) / w;
      },
      [](float, float) { return 0.0f; }
    );
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
    const auto pixels = unpack<rgba32f_t>(bytes);
    for (const UINT eye : {0u, w}) {
      const auto &pixel = pixels[h * w + eye + w / 2u];
      EXPECT_NEAR(pixel.r, 1.0f, 0.001f);
      EXPECT_NEAR(pixel.g, 0.0f, 0.001f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, ContinuousShearKeepsTheStripeAtItsProjectedCentre) {
  constexpr UINT w = 1540u, h = 868u;
  constexpr bgra8_t red {0, 0, 255, 255}, green {0, 255, 0, 255};
  std::vector<bgra8_t> source(w * h, green);
  for (UINT y = 0; y < h; ++y) {
    std::fill_n(source.begin() + y * w + 768u, 5u, red);
  }
  // At row 434 the slope moves the origin at most one column over
  // either half of the pixel. Both origins two rows away are green.
  const auto fields = host_sbs_test::make_draw_fields(
    w, h, {0u, 0u, w, h},
    [](unsigned, unsigned y, int) {
      const int distance = std::min(int(y) - 434, 534 - int(y));
      return (8.0f + 2.0f * std::clamp(distance, -4, 4)) / w;
    },
    [](float, float) { return 0.0f; }
  );
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h,
                           .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
  const auto pixels = unpack<bgra8_t>(bytes);
  for (const UINT y : {434u, 534u}) {
    const UINT row = y * 2u * w;
    for (const UINT centre : {778u, w + 762u}) {
      EXPECT_EQ(pixels[row + centre], red);
      EXPECT_EQ(pixels[row + centre - 4u], green);
      EXPECT_EQ(pixels[row + centre + 4u], green);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, InsetCornerRowsKeepTheTaperedColumnAtBothSides) {
  constexpr UINT w = 1540u, h = 868u;
  const host_sbs_v2_geometry_t box {
    .picture_left = 200.0f / w, .picture_top = 434.0f / h,
    .picture_right = 1340.0f / w, .picture_bottom = 740.0f / h,
  };
  constexpr bgra8_t red {0, 0, 255, 255}, green {0, 255, 0, 255};
  std::vector<bgra8_t> source(w * h, green);
  for (UINT y = 434u; y < 740u; ++y) {
    std::fill_n(source.begin() + y * w + 204u, 3u, red);
    std::fill_n(source.begin() + y * w + 1333u, 3u, red);
  }
  const auto fields = host_sbs_test::make_draw_fields(
    w, h, {0u, 0u, w, h},
    [](unsigned, unsigned y, int) { return (y < 436u || y >= 738u ? 12.0f : 4.0f) / w; },
    [](float, float) { return 0.0f; }
  );
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h,
                           .pixels = source.data(), .fields = &fields, .geometry = box}, bytes, error)) << error;
  const auto pixels = unpack<bgra8_t>(bytes);
  // With 12.5 pixels of room the tapered 12-pixel step reaches
  // columns 205.1 and 1333.9. Above the inset the step has no taper.
  for (const UINT y : {434u, 739u}) {
    const UINT row = y * 2u * w;
    EXPECT_EQ(pixels[row + 212u], red);
    EXPECT_EQ(pixels[row + w + 1327u], red);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, StepsNearTheFramePreserveBothOuterPairsOfRows) {
  constexpr UINT w = 256u, h = 64u;
  std::vector<rgba32f_t> source(w * h);
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      source[y * w + x] = {float(x), 0, float(y), 1};
    }
  }
  const auto fields = host_sbs_test::make_draw_fields(
    w, h, {0u, 0u, w, h},
    [](unsigned, unsigned y, int) { return y < 2u || y >= h - 2u ? 0.0f : 8.0f / w; },
    [](float, float) { return 0.0f; }
  );
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
  const auto pixels = unpack<rgba32f_t>(bytes);
  for (const UINT eye : {0u, w}) {
    SCOPED_TRACE(eye);
    const UINT centre = eye + w / 2u;
    for (const UINT y : {0u, 1u, h - 2u, h - 1u}) {
      EXPECT_NEAR(pixels[y * 2u * w + centre].b, float(y), 0.001f);
    }
    EXPECT_NEAR(pixels[4u * 2u * w + centre].r, eye ? 136.0f : 120.0f, 0.001f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, RowStepInsideAnalysisLeavesDesktopBeyondTheCollarSharp) {
  constexpr UINT w = 512u, h = 128u, columns = 256u, rows = 64u;
  const host_sbs_v2_geometry_t box {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f, .video_roi_top = 0.25f, .video_roi_right = 0.75f, .video_roi_bottom = 0.75f,
    .tensor_content_right = columns, .tensor_content_bottom = rows,
  };
  constexpr bgra8_t white {255, 255, 255, 255}, black {0, 0, 0, 255};
  std::vector<bgra8_t> source(w * h, black);
  std::fill_n(source.begin() + 64u * w, w, white);
  const auto fields = host_sbs_test::make_draw_fields(
    columns, rows, {0u, 0u, columns, rows},
    [](unsigned, unsigned y, int) { return (y < 32u ? 0.0f : y == 32u ? 4.0f : 8.0f) / columns; },
    [](float, float) { return 0.0f; }
  );
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h,
                           .pixels = source.data(), .fields = &fields, .geometry = box}, bytes, error)) << error;
  const auto pixels = unpack<bgra8_t>(bytes);
  for (const UINT eye : {0u, w}) {
    for (const UINT x : {8u, 64u, 447u, 503u}) {
      SCOPED_TRACE(::testing::Message() << "eye offset=" << eye << " x=" << x);
      const UINT centre = 64u * 2u * w + eye + x;
      EXPECT_EQ(pixels[centre - 2u * w], black);
      EXPECT_EQ(pixels[centre], white);
      EXPECT_EQ(pixels[centre + 2u * w], black);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, ClippedStepKeepsItsTwoVisibleOrigins) {
  // A step halfway between field rows 0 and 1. At the second output
  // row the local profile is nearly a straight line until row 2.
  constexpr UINT w = 256u, h = 32u, width = 2u * w, height = 2u * h;
  std::vector<rgba32f_t> source(width * height, {0, 0, 0, 1});
  for (UINT y = 0; y < height; ++y) {
    std::fill_n(source.begin() + y * width + w - 1u, 3u, rgba32f_t {0, 1, 0, 1});
  }
  const auto fields = host_sbs_test::make_draw_fields(
    w, h, {0u, 0u, w, h},
    [](unsigned, unsigned y, int) { return 6.0f * std::min({y, h - 1u - y, 2u}) / w; },
    [](float, float) { return 0.0f; }
  );
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.width = width, .height = height, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
  const auto pixels = unpack<rgba32f_t>(bytes);
  for (const UINT y : {1u, height - 2u}) {
    for (const int sign : {-1, 1}) {
      const auto centre = pixels.begin() + (2u * y + (sign < 0)) * width + w;
      double hidden = 0.0;
      for (int dx = 2; dx <= 22; ++dx) {
        hidden += centre[sign * dx].g;
      }
      EXPECT_NEAR(hidden, 0.0, 0.001);
      EXPECT_NEAR(centre[0].g, 0.875, 0.001);
      EXPECT_NEAR(centre[sign * 24].g, 0.125, 0.001);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, SteepStepCarriesTheVisibleStripContinuouslyAcrossHalfARow) {
  // Two screen pixels per field cell. The green line has just two visible
  // origins, even when the eye pass puts the intermediate row halfway across.
  constexpr UINT w = 256u, h = 32u, width = 2u * w, height = 2u * h;
  std::vector<rgba32f_t> source(width * height);
  for (UINT y = 0; y < height; ++y) {
    for (UINT x = 0; x < width; ++x) {
      source[y * width + x] = {float(y), std::abs(int(x) - int(w)) <= 1 ? 1.0f : 0.0f, 0, 1};
    }
  }
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (const int step : {8, 12, 20}) {
    SCOPED_TRACE(step);
    std::vector<float> base(w * h);
    std::fill(base.begin() + w * h / 2u, base.end(), float(step) / w);
    for (const float phase : {0.4999f, 0.5f, 0.5001f}) {
      SCOPED_TRACE(phase);
      auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
      std::fill(fields.rows.begin(), fields.rows.end(), phase / h);
      std::vector<std::byte> bytes;
      ASSERT_TRUE(live.render({.width = width, .height = height, .pixels = source.data(), .fields = &fields,
                               .scene_shift = &base, .produce_eyes = true}, bytes, error)) << error;
      const auto pixels = unpack<rgba32f_t>(bytes);
      for (const int sign : {-1, 1}) {
        SCOPED_TRACE(sign);
        for (const UINT y : {h - 2u, h - 1u}) {
          SCOPED_TRACE(y);
          const auto row = pixels.begin() + (2u * y + (sign < 0)) * width;
          double area = 0.0, moment = 0.0, hidden = 0.0;
          for (int x = 0; x < int(width); ++x) {
            const int distance = sign * (x - int(w));
            area += row[x].g;
            moment += distance * row[x].g;
            if (distance >= 2 && distance <= 2 * step - 2) {
              hidden += row[x].g;
            }
          }
          // The two output rows interpolate respectively between (0, phase)
          // and (phase, 1). Red tracks the actual vertical colour centroid.
          const double share = y == h - 2u ? 0.75 * phase : 0.75 * phase + 0.25;
          ASSERT_NEAR(area, 3.0, 0.001);
          EXPECT_NEAR(moment / area, 2 * step * share, 0.01);
          EXPECT_NEAR(hidden, 0.0, 0.001);
          EXPECT_NEAR(row[w].r, y + 2.0 * phase, 0.005);
        }
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, PlacesAreTheOnesTheFieldsName) {
  constexpr UINT w = 960, h = 540;
  constexpr std::array<unsigned, 4> whole {0u, 0u, 384u, 216u}, inside {12u, 8u, 372u, 210u};
  host_sbs_v2_geometry_t bars {.content_scale_x = 0.75f}, page {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.25f, .video_roi_top = 0.125f,
    .video_roi_right = 0.8125f, .video_roi_bottom = 0.75f,
    .tensor_content_left = inside[0], .tensor_content_top = inside[1],
    .tensor_content_right = inside[2], .tensor_content_bottom = inside[3],
  };
  // Smooth light with negative parts and highlights far above white, so that a wrong place shows in the colour.
  std::vector<rgba16_bits_t> source(w * h);
  const auto light = [](const double u, const double v) {
    return std::array {4.0 * std::sin(40.0 * u) + 3.0, 4.0 * std::sin(35.0 * v) + 3.0, 6.0 * u * v - 0.5};
  };
  const auto half = [](const double value) {
    return std::bit_cast<std::uint16_t>(static_cast<_Float16>(value));
  };
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < w; ++x) {
      const auto c = light((x + 0.5) / w, (y + 0.5) / h);
      source[y * w + x] = {half(c[0]), half(c[1]), half(c[2]), 0x3c00u};
    }
  }
  std::string error;
  live_v2_warp_fixture_t mapping, live;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::mapping)) << error;
  ASSERT_TRUE(live.initialize(error)) << error;
  // Read the actual footprint from the sampling diagnostics. Its lookup
  // radius can vary per pixel, including between the two eyes.
  namespace cache = models::host_sbs_shader_cache;
  constexpr std::array taps {
    cache::parallax_v2_upper_center, cache::parallax_v2_upper_left, cache::parallax_v2_upper_right,
    cache::parallax_v2_lower_center, cache::parallax_v2_lower_left, cache::parallax_v2_lower_right,
  };
  std::array<live_v2_warp_fixture_t, taps.size()> diagnostics;
  for (std::size_t i = 0; i < taps.size(); ++i) {
    ASSERT_TRUE(diagnostics[i].initialize(error, warp_shader_e::live, &taps[i])) << error;
  }
  const struct {
    const char *name;
    host_sbs_v2_geometry_t geometry;
    std::array<unsigned, 4> content;
  } cases[] {{"whole picture", {}, whole}, {"bars beside the picture", bars, whole}, {"video in a page", page, inside}};
  for (const auto &[name, geometry, content] : cases) {
    SCOPED_TRACE(name);
    const auto fields = make_scene_fields(384u, 216u, content);
    const draw_t draw {.format = DXGI_FORMAT_R16G16B16A16_FLOAT, .width = w, .height = h, .pixels = source.data(), .fields = &fields, .geometry = geometry};
    std::vector<std::byte> bytes, color_bytes;
    ASSERT_TRUE(mapping.render(draw, bytes, error)) << error;
    ASSERT_TRUE(live.render(draw, color_bytes, error)) << error;
    const auto places = unpack<place_t>(bytes);
    const auto colors = unpack<rgba16_bits_t>(color_bytes);
    std::array<std::vector<rgba32f_t>, taps.size()> samples;
    for (std::size_t i = 0; i < taps.size(); ++i) {
      ASSERT_TRUE(diagnostics[i].render(draw, bytes, error)) << error;
      samples[i] = unpack<rgba32f_t>(bytes);
    }
    double worst_across = 0.0, worst_down = 0.0, worst_color = 0.0;
    UINT worst_x = 0, worst_y = 0;
    int moved = 0, turned = 0, steps = 0;
    for (UINT y = 0; y < h; ++y) {
      // Include every transition across the square, including its midpoint.
      const auto rows = host_sbs_test::find_draw_rows(fields, geometry, (y + 0.5) / h);
      const double off_middle = std::abs(rows.share - 0.5);
      const bool step = off_middle < 0.45 && host_sbs_test::widest_row_step(fields, rows.upper) > 2.0 * models::depth_coordinate_v2::row_step_cells;
      if (y % 5u != 0u && !step) {
        continue;
      }
      steps += step;
      // Independently project the centre row to recover its visible intervals.
      const double v = (y + 0.5) / h;
      const std::array cuts {host_sbs_test::projected_cuts(fields, geometry, v, -1), host_sbs_test::projected_cuts(fields, geometry, v, 1)};
      const double pixel = 1.0 / (w * geometry.content_scale_x);
      std::array<float, 2> before {-9.0f, -9.0f};
      for (UINT x = 0; x < 2 * w; ++x) {
        const UINT eye = x / w;
        const double u = ((x % w + 0.5) / w - 0.5) / geometry.content_scale_x + 0.5;
        const auto &drawn = places[y * 2 * w + x];
        const auto &color = colors[y * 2 * w + x];
        if (u < 0.0 || u > 1.0) {
          ASSERT_EQ(color, rgba16_bits_t {}) << x << "," << y;
          continue;
        }
        turned += drawn.u < before[eye];
        before[eye] = drawn.u;
        const auto wanted = host_sbs_test::find_draw_place(fields, geometry, u, v, eye ? 1 : -1);
        worst_across = std::max(worst_across, std::abs(drawn.u - wanted.u) * w);
        moved += std::abs(wanted.u - u) * w > 0.5;
        // At the video's own edge the page keeps its rows, so rounding decides the row there.
        if (geometry.video_roi_active != 0.0f && std::min(std::abs(wanted.u - geometry.video_roi_left), std::abs(wanted.u - geometry.video_roi_right)) < 1e-5) {
          continue;
        }
        worst_down = std::max(worst_down, std::abs(drawn.v - wanted.v) * h);
        const int sign = eye ? 1 : -1;
        const auto sample = [&](double a, double b) {
          return light(std::clamp(a, 0.5 / w, 1.0 - 0.5 / w), std::clamp(b, 0.5 / h, 1.0 - 0.5 / h));
        };
        const auto center = sample(wanted.u, wanted.v);
        auto expected = center;
        std::array limits {u - 0.5 * pixel, u + 0.5 * pixel};
        for (const double cut : cuts[eye]) {
          if (cut < u) {
            limits[0] = std::max(limits[0], cut);
          } else {
            limits[1] = std::min(limits[1], cut);
          }
        }
        for (const auto side : {0u, 1u}) {
          const double end = u + (side ? 0.5 : -0.5) * pixel;
          const double coverage = std::abs(end - limits[side]) / pixel;
          if (coverage > 0.0) {
            const auto place = host_sbs_test::find_draw_place(fields, geometry, 0.5 * (limits[side] + end), v, sign);
            const auto other = sample(place.u, place.v);
            for (std::size_t channel = 0; channel < expected.size(); ++channel) {
              expected[channel] += (other[channel] - center[channel]) * coverage;
            }
          }
        }
        // The six weights already include the filter fraction. The centre
        // row, with its own occlusion coverage, supplies the remainder.
        const auto centre_row = expected;
        double weight = 0.0;
        for (const auto &tap : samples) {
          const auto &point = tap[y * 2 * w + x];
          if (point.b == 0.0f) {
            continue;
          }
          ASSERT_GE(point.b, 0.0f);
          weight += point.b;
          const auto other = sample(point.r, point.g);
          for (std::size_t channel = 0; channel < expected.size(); ++channel) {
            expected[channel] += (other[channel] - centre_row[channel]) * point.b;
          }
        }
        ASSERT_LE(weight, 1.0001);
        const std::array actual {color.r, color.g, color.b};
        for (std::size_t channel = 0; channel < actual.size(); ++channel) {
          const double error_value = std::abs(double(std::bit_cast<_Float16>(actual[channel])) - expected[channel]);
          if (error_value > worst_color) {
            worst_color = error_value;
            worst_x = x;
            worst_y = y;
          }
        }
      }
    }
    EXPECT_LT(worst_across, 0.1);
    EXPECT_LT(worst_down, 0.1);
    // A tenth of a pixel is at most .03 of this light, the filter's own steps are below .01.
    EXPECT_LT(worst_color, 0.04) << "at (" << worst_x << ", " << worst_y << ")";
    EXPECT_GT(moved, 50000);
    EXPECT_EQ(turned, 0);
    EXPECT_GE(steps, 3);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, EveryPlaceIsFoundAmongSmallThingsOnTheWidestField) {
  // As bad as the contract allows: in every row stand blocks of 2, 4, 8 or 16 cells on average, up to
  // the whole, a half, a quarter or a tenth of the largest shift, and the field falls between them as
  // steeply as it may. A straight guess then lands on another block and says little, so most of the
  // search is left to the halving, and one read less misses some of these places.
  constexpr UINT w = 3840, h = 16, cells = 2080;
  std::vector<float> wish;
  std::uint32_t seed = 1u;
  const auto chance = [&seed] {
    seed = seed * 1664525u + 1013904223u;
    return float(seed >> 8u) / float(1u << 24u);
  };
  for (UINT row = 0; row < 2u * h; ++row) {
    const float block = float(2u << (row / 2u % 4u));
    const float reach = models::depth_coordinate_v2::shift_limit * std::array {1.0f, 0.5f, 0.25f, 0.1f}[row / 8u];
    float value = 0.0f, left = 0.0f;
    for (UINT x = 0; x < cells; ++x, left -= 1.0f) {
      if (left <= 0.0f) {
        left = 1.0f - block * std::log(1.0f - chance());
        const float end = chance();
        value = reach * (end < 0.2f ? 1.0f : end < 0.4f ? -1.0f : 2.0f * chance() - 1.0f);
      }
      wish.push_back(value);
    }
  }
  const auto fields = host_sbs_test::make_draw_fields(cells, h, {0u, 0u, cells, h}, [&](const unsigned x, const unsigned y, const int eye_sign) {
    return wish[(2u * y + (eye_sign > 0)) * cells + x];
  }, [](float, float) {
    return 0.0f;
  });
  const std::vector<rgba16_bits_t> source(std::size_t {w} * h);
  std::string error;
  live_v2_warp_fixture_t mapping;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::mapping)) << error;
  const draw_t draw {.format = DXGI_FORMAT_R16G16B16A16_FLOAT, .width = w, .height = h, .pixels = source.data(), .fields = &fields};
  std::vector<std::byte> bytes;
  ASSERT_TRUE(mapping.render(draw, bytes, error)) << error;
  const auto places = unpack<place_t>(bytes);
  double worst = 0.0;
  int missed = 0;
  for (UINT y = 0; y < h; ++y) {
    for (UINT x = 0; x < 2 * w; ++x) {
      const auto wanted = host_sbs_test::find_draw_place(fields, {}, (x % w + 0.5) / w, (y + 0.5) / h, x < w ? -1 : 1);
      const double off = std::abs(places[y * 2 * w + x].u - wanted.u) * w;
      worst = std::max(worst, off);
      missed += off > 0.02;
    }
  }
  EXPECT_EQ(missed, 0) << "worst " << worst << " pixels";
}

TEST(HostSbsV2LiveWarpGpuTest, SubpixelCoverageMixesTheTwoVisibleSurfacesOnly) {
  // Either eye covers a 16-pixel interval at one side of the foreground.
  // Give the hidden strip a third colour so blending coordinates fails.
  constexpr UINT w = 256u, h = 16u;
  std::vector<bgra8_t> source(w * h);
  for (UINT i = 0u; i < source.size(); ++i) {
    const auto x = i % w;
    const bool front = x >= 94u && x <= 161u;
    const bool back = x <= 82u || x >= 173u;
    source[i] = front ? bgra8_t {0, 0, 255, 255} : (back ? bgra8_t {255, 0, 0, 255} : bgra8_t {0, 255, 0, 255});
  }

  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  // A common translation changes which side the inverse walk starts on.
  // The same part of the pixel is covered in either placement.
  for (const UINT offset : {0u, 12u}) {
    SCOPED_TRACE(offset);
    // Also put the cut just inside the inverse lookup's endpoint tolerance.
    // Roundoff can place the centre on either side. Both sides must contribute.
    for (const float phase : {-0.375f, -0.125f, -0.00075f, -0.00025f, 0.0f, 0.00025f, 0.00075f, 0.125f, 0.375f}) {
      SCOPED_TRACE(phase);
      const auto fields = host_sbs_test::make_draw_fields(
        w,
        h,
        {0u, 0u, w, h},
        [phase, offset](const unsigned x, unsigned, int eye) {
          return ((x >= 96u && x < 160u ? 8.0f : -8.0f) + phase - eye * float(offset)) / w;
        },
        [](float, float) {
          return 0.0f;
        }
      );
      const draw_t draw {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h, .pixels = source.data(), .fields = &fields};
      std::vector<std::byte> bytes;
      ASSERT_TRUE(live.render(draw, bytes, error)) << error;
      const auto colors = unpack<bgra8_t>(bytes);
      const auto middle = h / 2u * 2u * w;
      for (const UINT x : {167u + offset, w + 88u + offset}) {
        SCOPED_TRACE(x);
        const auto &edge = colors[middle + x];
        EXPECT_NEAR(edge.r, 255.0f * (0.5f + phase), 1.0f);
        EXPECT_NEAR(edge.b, 255.0f * (0.5f - phase), 1.0f);
        EXPECT_EQ(edge.g, 0);
        const auto inner = x < w ? x - 1u : x + 1u;
        const auto outer = x < w ? x + 1u : x - 1u;
        EXPECT_EQ(colors[middle + inner].r, 255);
        EXPECT_EQ(colors[middle + outer].b, 255);
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, SubpixelStripKeepsBothNeighboursWhenItMoves) {
  // A green strip projects to one quarter of a pixel, with a red surface
  // on its left and a blue one on its right. Move it past equal coverage.
  constexpr UINT w = 256u, h = 16u, middle = w / 2u;
  std::vector<bgra8_t> source(w * h);
  for (UINT i = 0; i < source.size(); ++i) {
    const auto x = i % w;
    source[i] = x < middle - 10u ? bgra8_t {0, 0, 255, 255} : (x > middle + 10u ? bgra8_t {255, 0, 0, 255} : bgra8_t {0, 255, 0, 255});
  }
  live_v2_warp_fixture_t live;
  std::string error;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (const float phase : {-0.0625f, -0.001f, 0.0f, 0.001f, 0.0625f}) {
    SCOPED_TRACE(phase);
    const auto fields = host_sbs_test::make_draw_fields(
      w,
      h,
      {0u, 0u, w, h},
      [phase](unsigned x, unsigned, int eye) {
        const float u = float(x) - middle;
        // Eight source cells between two collapsed intervals of twelve cells.
        const float shown = std::clamp(u, -4.0f, 4.0f) / 32.0f + u - std::clamp(u, -16.0f, 16.0f);
        return eye * (u - shown - phase) / w;
      },
      [](float, float) {
        return 0.0f;
      }
    );
    const draw_t draw {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h, .pixels = source.data(), .fields = &fields};
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render(draw, bytes, error)) << error;
    const auto colors = unpack<bgra8_t>(bytes);
    for (const UINT x : {middle, w + middle}) {
      SCOPED_TRACE(x);
      const auto &color = colors[h / 2u * 2u * w + x];
      EXPECT_NEAR(color.r, 255.0f * (0.375f + phase), 1.0f);
      EXPECT_NEAR(color.g, 255.0f * 0.25f, 1.0f);
      EXPECT_NEAR(color.b, 255.0f * (0.375f - phase), 1.0f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, NearSideWinsAtAnOutline) {
  constexpr UINT w = 960, h = 60, first = 400, last = 560;  // the near thing in source pixels
  constexpr int near_shift = 48;
  const auto fields = host_sbs_test::make_draw_fields(
    384u,
    24u,
    {0u, 0u, 384u, 24u},
    [](const unsigned x, unsigned, int) {
      return x >= first * 2u / 5u && x < last * 2u / 5u ? float(near_shift) / w : -0.02f;
    },
    [](float, float) {
      return 0.0f;
    }
  );
  auto source = make_noise(w, h);
  for (UINT index = 0; index < source.size(); ++index) {
    source[index].r = index % w >= first && index % w < last ? 255u : 0u;
  }
  const draw_t draw {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h, .pixels = source.data(), .fields = &fields};
  std::string error;
  live_v2_warp_fixture_t mapping, live;
  ASSERT_TRUE(mapping.initialize(error, warp_shader_e::mapping)) << error;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes, color_bytes;
  ASSERT_TRUE(mapping.render(draw, bytes, error)) << error;
  ASSERT_TRUE(live.render(draw, color_bytes, error)) << error;
  const auto places = unpack<place_t>(bytes);
  const auto colors = unpack<bgra8_t>(color_bytes);
  const UINT row = h / 2u * 2u * w;
  for (const int eye_sign : {-1, 1}) {
    SCOPED_TRACE(eye_sign);
    const UINT eye = eye_sign > 0 ? w : 0u;
    // The whole near thing stands at its own place. Its outermost field
    // centre falls a quarter pixel past the last tested colour centre.
    const auto boundaries = host_sbs_test::projected_cuts(fields, {}, 0.5, eye_sign);
    ASSERT_EQ(boundaries.size(), 1u);
    int straddling = 0;
    for (UINT x = first + 1u; x + 1u < last; ++x) {
      const UINT shown = row + eye + x - eye_sign * near_shift;
      ASSERT_NEAR(places[shown].u * w, x + 0.5f, 0.05f);
      const auto front = source[h / 2u * w + x];
      const auto center = x + 0.5 - eye_sign * near_shift;
      const double offset = boundaries.front() * w - center;
      if (std::abs(offset) >= 0.5) {
        ASSERT_EQ(colors[shown], front) << x;
        continue;
      }
      ++straddling;
      ASSERT_NEAR(std::abs(offset), 0.25, 1.0e-4);
      // The first background cell can be partially covered. Locate the
      // centre of the visible quarter in the original picture.
      const auto far_point = host_sbs_test::find_draw_place(fields, {}, (center + std::copysign(0.375, offset)) / w, 0.5, eye_sign);
      const double other = far_point.u * w - 0.5;
      const auto col = static_cast<UINT>(std::floor(other));
      // Both half-pixel centroids see the same cut. Sampling a quarter
      // texel above and below gives the adjacent rows one eighth each.
      const auto expected = [&](auto channel) {
        const auto vertical = [&](UINT column) {
          const auto center = h / 2u * w + column;
          return (source[center - w].*channel + 6.0 * (source[center].*channel) + source[center + w].*channel) / 8.0;
        };
        return std::lerp(vertical(x), std::lerp(vertical(col), vertical(col + 1u), other - col), 0.25);
      };
      ASSERT_EQ(colors[shown].r, 191);  // 75% foreground, 25% background
      EXPECT_NEAR(colors[shown].g, expected(&bgra8_t::g), 1.0);
      EXPECT_NEAR(colors[shown].b, expected(&bgra8_t::b), 1.0);
      EXPECT_EQ(colors[shown].a, 255);
    }
    EXPECT_EQ(straddling, 1);
    // One side covers the background in one clean cut, on the other side it is drawn wider.
    float covered = 0.0f, widened = 1.0f;
    int cuts = 0;
    for (UINT x = 1u; x < w; ++x) {
      const float step = (places[row + eye + x].u - places[row + eye + x - 1u].u) * w;
      ASSERT_GE(step, 0.0f) << x;
      covered = std::max(covered, step);
      cuts += step > 1.5f;
      widened = std::min(widened, step);
    }
    EXPECT_GT(covered, 60.0f);
    EXPECT_EQ(cuts, 1);
    EXPECT_NEAR(widened, 1.0f / (1.0f + models::depth_coordinate_v2::seen_slope), 0.01f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, WithoutAFinishedFieldThePictureStaysUntouched) {
  namespace v2 = models::depth_coordinate_v2;
  constexpr UINT w = 96, h = 54;
  constexpr float nan = std::numeric_limits<float>::quiet_NaN(), infinity = std::numeric_limits<float>::infinity();
  constexpr std::array<unsigned, 4> content {4u, 2u, 60u, 34u};
  const auto source = make_noise(w, h);
  const auto fields = make_scene_fields(64u, 36u, content), whole = make_scene_fields(64u, 36u, {0u, 0u, 64u, 36u});
  const draw_t full {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = w, .height = h, .pixels = source.data(), .fields = &whole};
  auto video = full;
  video.fields = &fields;
  video.geometry = {
    .video_roi_active = 1.0f,
    .video_roi_left = 0.125f, .video_roi_top = 0.125f, .video_roi_right = 0.875f, .video_roi_bottom = 0.875f,
    .tensor_content_left = content[0], .tensor_content_top = content[1],
    .tensor_content_right = content[2], .tensor_content_bottom = content[3],
  };
  std::string error;
  live_v2_warp_fixture_t live, flat;
  ASSERT_TRUE(live.initialize(error)) << error;
  ASSERT_TRUE(flat.initialize(error, warp_shader_e::flat)) << error;
  const auto render = [&](live_v2_warp_fixture_t &warp, const draw_t &draw) {
    std::vector<std::byte> bytes;
    EXPECT_TRUE(warp.render(draw, bytes, error)) << error;
    return unpack<bgra8_t>(bytes);
  };
  std::vector<bgra8_t> untouched;
  for (UINT y = 0; y < h; ++y) {
    for (UINT eye = 0; eye < 2u; ++eye) {
      untouched.insert(untouched.end(), source.begin() + y * w, source.begin() + (y + 1u) * w);
    }
  }
  const auto full_picture = render(live, full);
  EXPECT_NE(full_picture, untouched);
  EXPECT_NE(render(live, video), untouched);
  // The renderer without any depth takes neither fields nor state.
  EXPECT_EQ(render(flat, full), untouched);

  auto other_grid = fields;
  other_grid.row_width -= 1u;
  other_grid.rows.resize(std::size_t {other_grid.row_width} * other_grid.row_height);
  const std::pair<const char *, std::function<void(draw_t &)>> faults[] {
    {"unfinished", [](draw_t &draw) { draw.state[v2::state_authorised] = 0u; }},
    {"finished under another contract", [](draw_t &draw) { draw.state[v2::state_authorised] ^= 1u; }},
    {"another contract", [](draw_t &draw) { draw.state[v2::state_tag] = draw.state[v2::state_authorised] = v2::contract_tag ^ 1u; }},
    {"empty state", [](draw_t &draw) { draw.state = {}; }},
    {"no eye fields", [](draw_t &draw) { draw.attach_fields = false; }},
    {"rows of another picture", [&](draw_t &draw) { draw.fields = &other_grid; }},
    {"unknown mode", [](draw_t &draw) { draw.geometry.video_roi_active = 0.5f; }},
    {"mode is no number", [](draw_t &draw) { draw.geometry.video_roi_active = nan; }},
    {"reserved word", [](draw_t &draw) { draw.geometry.reserved = 1.0f; }},
    {"place is no number", [](draw_t &draw) { draw.geometry.video_roi_left = nan; }},
    {"endless place", [](draw_t &draw) { draw.geometry.video_roi_bottom = infinity; }},
    {"place outside the source", [](draw_t &draw) { draw.geometry.video_roi_right = 1.01f; }},
    {"empty place", [](draw_t &draw) { draw.geometry.video_roi_right = draw.geometry.video_roi_left; }},
    {"empty content", [](draw_t &draw) { draw.geometry.tensor_content_right = draw.geometry.tensor_content_left; }},
    {"content outside the field", [](draw_t &draw) { draw.geometry.tensor_content_right = 65u; }},
  };
  for (const auto &[name, fault] : faults) {
    SCOPED_TRACE(name);
    auto draw = video;
    fault(draw);
    EXPECT_EQ(render(live, draw), untouched);
  }

  // A whole picture does not look at the video's numbers, and a negative zero is a zero.
  auto unused = full;
  unused.geometry = {
    .video_roi_active = -0.0f, .reserved = -0.0f,
    .video_roi_left = nan, .video_roi_top = infinity, .video_roi_right = -infinity, .video_roi_bottom = nan,
    .tensor_content_left = UINT32_MAX, .tensor_content_top = UINT32_MAX,
  };
  EXPECT_EQ(render(live, unused), full_picture);
}

TEST(HostSbsV2LiveWarpGpuTest, MagnifiedInteriorReconstructsHdrAndRespectsRemovedText) {
  constexpr UINT w = 64u, h = 64u, x = 32u, y = 32u;
  std::vector<rgba32f_t> source(w * h);
  std::fill_n(source.begin() + y * w, w, rgba32f_t {0, 4, -2, 0});
  std::fill_n(source.begin() + (y + 1u) * w, w, rgba32f_t {4, 4, -2, 1});
  letters_t text {
    .constants = {1u, 0u, 7u, 0u, 0u, 0u, w, h},
    .map = std::vector<std::uint32_t>(w / 2u * h),
    .ink = std::vector<float>(w * h),
    .behind = std::vector<rgba32f_t>(w * h),
    .shifts = {{}},
  };
  // The outer fourth row affects the cubic kernel but has zero bilinear weight.
  text.behind[(y + 2u) * w + x].a = 1.0f;
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (const float slope : {-0.25f, 0.0f, 0.25f}) {
    SCOPED_TRACE(slope);
    // The same half-texel phase at the witness in all three draws.
    const auto fields = host_sbs_test::make_draw_fields(
      w, h, {0u, 0u, w, h},
      [](unsigned, unsigned, int) { return 0.0f; },
      [=](float, float v) { return (0.5f + slope * (v * h - (y + 0.5f))) / h; }
    );
    for (const bool remove : {false, true}) {
      std::vector<std::byte> bytes;
      ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields,
                               .letters = remove ? &text : nullptr}, bytes, error)) << error;
      const auto output = unpack<rgba32f_t>(bytes);
      for (const UINT eye : {0u, w}) {
        const auto &p = output[2u * w * y + eye + x];
        // At phase 1/2 the cubic weights are (-1, 9, 9, -1) / 16.
        EXPECT_NEAR(p.r, slope < 0 && !remove ? 2.25f : 2.0f, 0.001f);
        EXPECT_NEAR(p.g, 4.0f, 0.001f);
        EXPECT_NEAR(p.b, -2.0f, 0.001f);
        EXPECT_NEAR(p.a, 0.5f, 0.001f);
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, MagnifiedDetailIsContinuousWhenShearStartsFiltering) {
  constexpr UINT w = 128u, h = 64u, x = 64u, y = 32u;
  std::vector<rgba32f_t> source(w * h, {1, 1, 1, 1});
  for (UINT j = 0u; j < h; ++j) {
    source[j * w + x + 5u] = {0, 0, 0, 1};
  }
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  // Fix the right eye at a quarter texel past the black line. The inverse
  // lookup has derivatives (step, 0) and (shear, 1). Cross the onset of
  // the two-row blend without changing the phase or centre colour.
  constexpr float step = 0.675f;
  const float onset = std::sqrt(0.5f - (step - 1) * (step - 1));
  for (const float shear : {onset - 0.0001f, onset + 0.0001f}) {
    SCOPED_TRACE(shear);
    const auto fields = host_sbs_test::make_draw_fields(
      w, h, {0u, 0u, w, h},
      [=](unsigned u, unsigned v, int) {
        const float shift = 5.25f + (1.0f - 1.0f / step) * (float(u) - x - 5.25f) + shear / step * (float(v) - y);
        return std::clamp(shift, 0.0f, 10.0f) / w;
      },
      [](float, float) { return 0.0f; }
    );
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
    const auto output = unpack<rgba32f_t>(bytes);
    // At onset the footprint is 0.925, so detail mixes bilinear 1/4
    // towards cubic 17/128 by smoothstep(0, 1, 0.375).
    constexpr float detail = 0.375f * 0.375f * (3.0f - 2.0f * 0.375f);
    EXPECT_NEAR(output[2u * w * y + w + x].r, std::lerp(0.25f, 17.0f / 128.0f, detail), 0.001f);
  }
}

TEST(HostSbsV2LiveWarpGpuTest, MagnifiedDetailReplacesOnlyTheVisibleCentreAtACut) {
  constexpr UINT w = 256u, h = 32u, y = 16u;
  std::vector<rgba32f_t> source(w * h);
  for (UINT i = 0; i < source.size(); ++i) {
    const UINT x = i % w;
    const bool front = x >= 94u && x <= 161u;
    source[i] = front ? rgba32f_t {i / w == y + 1u ? 1.0f : 0.0f, 0, 0, 1} : rgba32f_t {0, 0, 1, 1};
  }
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  for (const float covered : {0.0f, 1.0f / 4096, 0.0625f, 0.125f}) {
    SCOPED_TRACE(covered);
    const auto fields = host_sbs_test::make_draw_fields(
      w, h, {0u, 0u, w, h},
      [=](unsigned x, unsigned, int) { return ((x >= 96u && x < 160u ? 8.0f : -8.0f) + 0.5f - covered) / w; },
      [=](float, float v) { return (0.5f - 0.25f * (v * h - (y + 0.5f))) / h; }
    );
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
    const auto output = unpack<rgba32f_t>(bytes);
    // At half phase the red line gives 9/16 for cubic, 1/2 for the two
    // half-rows. The blue surface keeps its full share throughout.
    const float t = covered / 0.125f;
    const float filter = t * t * (3.0f - 2.0f * t);
    for (const UINT x : {167u, w + 88u}) {
      const auto &p = output[2u * w * y + x];
      EXPECT_NEAR(p.r, (1.0f - covered) * std::lerp(9.0f / 16.0f, 0.5f, filter), 0.001f);
      EXPECT_NEAR(p.b, covered, 0.001f);
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, HdrLightPassesBitForBit) {
  constexpr UINT w = 16, h = 8;
  // -0.5, 0.5, 4.0: tone mapping belongs to the model's input, never to the draw.
  constexpr rgba16_bits_t pixel {0xb800u, 0x3800u, 0x4400u, 0x3c00u};
  const std::vector<rgba16_bits_t> source(w * h, pixel);
  const auto fields = make_scene_fields(16u, 8u, {0u, 0u, 16u, 8u});
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  std::vector<std::byte> bytes;
  ASSERT_TRUE(live.render({.format = DXGI_FORMAT_R16G16B16A16_FLOAT, .width = w, .height = h, .pixels = source.data(), .fields = &fields}, bytes, error)) << error;
  EXPECT_EQ(unpack<rgba16_bits_t>(bytes), std::vector<rgba16_bits_t>(2u * w * h, pixel));
}

TEST(HostSbsV2LiveWarpGpuTest, SoftEdgesFollowTheCurrentSourceAndLeaveHdrLightAlone) {
  namespace pipeline = platf::dxgi::host_sbs_pipeline;
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  pipeline::pass_t pass;
  const auto renderer = pipeline::load_renderer(SUNSHINE_SHADERS_DIR);
  ASSERT_TRUE(renderer.soft_edges);
  bool initialized = false;
  auto now = std::chrono::steady_clock::now();
  constexpr rgba16_bits_t pixel {0xb800u, 0x3800u, 0x4400u, 0x3c00u};
  const auto fields = host_sbs_test::constant_draw_fields(64u, 32u, 0.02f);
  for (const UINT width : {65u, 65u, 257u}) {
    const UINT height = width / 2u + 1u;
    const std::vector<rgba16_bits_t> source(width * height, pixel);
    const draw_t draw {.format = DXGI_FORMAT_R16G16B16A16_FLOAT, .width = width, .height = height,
                       .pixels = source.data(), .fields = &fields};
    const auto prepare = [&](ID3D11Device *device, ID3D11DeviceContext *context, auto &command) {
      if (!initialized) {
        ASSERT_TRUE(pass.initialize_soft_edges(device, renderer.soft_edges));
        initialized = true;
      }
      models::depth_input_region_t region {width, height, 0u, 0u, width, height, {0u, 0u, 64u, 32u}};
      ASSERT_TRUE(SUCCEEDED(pass.upload_subtitle_constants(
        device, context, pipeline::subtitle_constants(false, models::input_color_space::scrgb_hdr, region)
      )));
      command.subtitle_constants = pass.subtitle_buffer();
      // A valid region can ask D3D11 for a texture wider than its device
      // limit. Fail allocation with no memory pressure or device reset.
      auto oversized = region;
      oversized.source_width = oversized.right = 4u * D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION + 1u;
      ASSERT_TRUE(oversized.valid());
      command.soft_edges = command.shader_resources[0];
      EXPECT_TRUE(FAILED(pass.prepare_soft_edges(device, context, command, oversized, nullptr, nullptr, now)));
      EXPECT_EQ(command.soft_edges, nullptr);
      now += std::chrono::milliseconds(249);
      EXPECT_EQ(pass.prepare_soft_edges(device, context, command, region, nullptr, nullptr, now), S_FALSE);
      EXPECT_EQ(command.soft_edges, nullptr);
      now += std::chrono::milliseconds(1);
      ASSERT_EQ(pass.prepare_soft_edges(device, context, command, region, nullptr, nullptr, now), S_OK);
      // A failed draw must follow the same retry policy and clear a reused view.
      auto broken = command;
      broken.vertex_shader = nullptr;
      EXPECT_TRUE(FAILED(pass.prepare_soft_edges(device, context, broken, region, nullptr, nullptr, now)));
      EXPECT_EQ(broken.soft_edges, nullptr);
      now += std::chrono::milliseconds(250);
      ASSERT_EQ(pass.prepare_soft_edges(device, context, command, region, nullptr, nullptr, now), S_OK);
      ASSERT_NE(command.soft_edges, nullptr);
      ComPtr<ID3D11Resource> resource;
      command.soft_edges->GetResource(&resource);
      ComPtr<ID3D11Texture2D> image;
      ASSERT_TRUE(SUCCEEDED(resource.As(&image)));
      D3D11_TEXTURE2D_DESC desc {};
      image->GetDesc(&desc);
      EXPECT_EQ(desc.Width, width == 257u ? 128u : 64u);
      EXPECT_EQ(desc.Height, 64u);
      EXPECT_EQ(desc.Format, DXGI_FORMAT_R16G16B16A16_FLOAT);
      EXPECT_GT(desc.MipLevels, 1u);
      // A rejected crop or a Focus draw must clear even a reused command's view.
      auto crop = command;
      region.left = 1u;
      region.authority = models::depth_analysis_authority_e::chromium_video;
      ASSERT_FALSE(region.valid());  // No analysis generation.
      EXPECT_EQ(pass.prepare_soft_edges(device, context, crop, region), S_FALSE);
      EXPECT_EQ(crop.soft_edges, nullptr);
      auto focus = command;
      focus.focus_coefficients = command.shader_resources[0];
      region.analysis_generation = 1u;
      ASSERT_TRUE(region.valid());
      EXPECT_EQ(pass.prepare_soft_edges(device, context, focus, region), S_FALSE);
      EXPECT_EQ(focus.soft_edges, nullptr);
    };
    std::vector<std::byte> bytes;
    ASSERT_TRUE(live.render(draw, bytes, error, prepare)) << error;
    EXPECT_EQ(unpack<rgba16_bits_t>(bytes), std::vector<rgba16_bits_t>(2u * width * height, pixel));
  }
}

TEST(HostSbsV2LiveWarpGpuTest, SoftEdgesRepairAHorizontalBreakWithoutTouchingSharpOrInvalidPictures) {
  namespace pipeline = platf::dxgi::host_sbs_pipeline;
  constexpr UINT width = 1024u, height = 512u;
  constexpr UINT field_width = width / 2u, field_height = height / 2u;
  const auto fields = host_sbs_test::make_draw_fields(
    field_width, field_height, {0u, 0u, field_width, field_height},
    [](unsigned, unsigned y, int) { return y < field_height / 2u ? 0.0f : 0.035f; },
    [](float, float) { return 0.0f; }
  );
  // A horizontal foreground edge, already blurred in the source. A shallow stripe of light
  // crosses it. Selecting opposite ends of the stripe on successive rows makes a visible break.
  std::vector<bgra8_t> soft(width * height), sharp(width * height);
  for (UINT y = 0u; y < height; ++y) {
    const float t = std::clamp((float(y) - 215.0f) / 60.0f, 0.0f, 1.0f);
    const float coverage = t * t * (3.0f - 2.0f * t);
    for (UINT x = 0u; x < width; ++x) {
      const float light = 36.0f + 23.0f * std::sin(float(x) * 0.039f);
      soft[y * width + x] = {120u, 120u, std::uint8_t(120.0f + light * coverage), 255u};
      sharp[y * width + x] = {120u, 120u, std::uint8_t(y < height / 2u ? 120.0f : 180.0f + light), 255u};
    }
  }
  std::string error;
  live_v2_warp_fixture_t live;
  ASSERT_TRUE(live.initialize(error)) << error;
  pipeline::pass_t pass;
  const auto renderer = pipeline::load_renderer(SUNSHINE_SHADERS_DIR);
  bool initialized = false;
  models::depth_input_region_t region {width, height, 0u, 0u, width, height, {0u, 0u, field_width, field_height}};
  const auto prepare = [&](ID3D11Device *device, ID3D11DeviceContext *context, auto &command) {
    if (!initialized) {
      ASSERT_TRUE(pass.initialize_soft_edges(device, renderer.soft_edges));
      initialized = true;
    }
    ASSERT_TRUE(SUCCEEDED(pass.upload_subtitle_constants(
      device, context, pipeline::subtitle_constants(false, models::input_color_space::srgb, region)
    )));
    command.subtitle_constants = pass.subtitle_buffer();
    ASSERT_EQ(pass.prepare_soft_edges(device, context, command, region), S_OK);
  };
  draw_t draw {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = width, .height = height,
               .pixels = soft.data(), .fields = &fields, .state = host_sbs_test::depth_state({9.0f, 0.0f})};
  std::vector<std::byte> control, corrected;
  ASSERT_TRUE(live.render(draw, control, error)) << error;
  ASSERT_TRUE(live.render(draw, corrected, error, prepare)) << error;
  const auto line = [&](const std::vector<std::byte> &packed, const UINT eye) {
    const auto pixels = unpack<bgra8_t>(packed);
    const UINT stride = 2u * region.source_width;
    const UINT row = region.top + region.height() / 2u;
    int sum = 0;
    for (UINT x = region.left + 128u; x < region.right - 128u; ++x) {
      const UINT i = row * stride + eye * region.source_width + x;
      sum += std::abs(int(pixels[i].r) - int(pixels[i - stride].r));
    }
    return sum;
  };
  for (const UINT eye : {0u, 1u}) {
    ASSERT_GT(line(control, eye), 5 * int(width - 256u));
    EXPECT_LT(line(corrected, eye), line(control, eye));
  }
  // A smooth centre row alone can hide a second break where the extra
  // sample fades out. Check the strongest coherent jump over the whole
  // blurred band in each eye, including the background above it.
  const auto strongest_break = [&](const std::vector<std::byte> &packed, UINT eye) {
    const auto pixels = unpack<bgra8_t>(packed);
    constexpr UINT stride = 2u * width;
    constexpr UINT span = 33u;
    int peak = 0;
    for (UINT y = height / 2u - 80u; y <= height / 2u + 80u; ++y) {
      int sum = 0;
      for (UINT x = 128u; x < width - 128u; ++x) {
        const UINT i = y * stride + eye * width + x;
        sum += int(pixels[i].r) - int(pixels[i - stride].r);
        if (x >= 128u + span) {
          sum -= int(pixels[i - span].r) - int(pixels[i - stride - span].r);
        }
        if (x + 1u >= 128u + span) {
          peak = std::max(peak, std::abs(sum));
        }
      }
    }
    return peak;
  };
  for (const UINT eye : {0u, 1u}) {
    EXPECT_LT(strongest_break(corrected, eye), strongest_break(control, eye));
  }
  // The same target is reused for the following pictures. Neither can borrow the prior evidence.
  draw.pixels = sharp.data();
  ASSERT_TRUE(live.render(draw, control, error)) << error;
  ASSERT_TRUE(live.render(draw, corrected, error, prepare)) << error;
  EXPECT_EQ(control, corrected);
  draw.pixels = soft.data();
  const auto valid_state = draw.state;
  draw.state = {};
  ASSERT_TRUE(live.render(draw, control, error)) << error;
  ASSERT_TRUE(live.render(draw, corrected, error, prepare)) << error;
  EXPECT_EQ(control, corrected);

  // Keep the same optical edge inside an odd-sized video, with padding on both
  // axes of the depth tensor. The 1/4-size width is odd before mip alignment.
  constexpr UINT desktop_w = 1216u, desktop_h = 640u, video_w = 1019u, video_h = 510u;
  constexpr UINT pad_x = 31u, pad_y = 37u;
  constexpr std::array<UINT, 4> content {pad_x, pad_y, pad_x + field_width, pad_y + field_height};
  const auto padded = host_sbs_test::make_draw_fields(
    field_width + 2u * pad_x, field_height + 2u * pad_y, content,
    [](unsigned, unsigned y, int) { return y < field_height / 2u ? 0.0f : 0.035f; },
    [](float, float) { return 0.0f; }
  );
  draw.width = desktop_w;
  draw.height = desktop_h;
  draw.state = valid_state;
  draw.fields = &padded;
  for (const bool browser : {true, false}) {
    SCOPED_TRACE(browser ? "browser" : "player");
    const UINT left = browser ? 35u : 143u, top = browser ? 19u : 101u;
    region = {
      desktop_w, desktop_h, left, top, left + video_w, top + video_h,
      {content[0], content[1], content[2], content[3]}, 1u,
      browser ? models::depth_analysis_authority_e::chromium_video : models::depth_analysis_authority_e::foreground_client
    };
    const auto geometry = pipeline::geometry_constants(1.0f, 1.0f, &region);
    ASSERT_TRUE(geometry);
    draw.geometry = *geometry;
    std::vector<bgra8_t> desktop(desktop_w * desktop_h, {22u, 255u, 4u, 255u});
    for (UINT y = 0u; y < video_h; ++y) {
      std::copy_n(soft.data() + (y + 1u) * width, video_w, desktop.data() + (y + top) * desktop_w + left);
    }
    draw.pixels = desktop.data();
    ASSERT_TRUE(live.render(draw, control, error)) << error;
    ASSERT_TRUE(live.render(draw, corrected, error, prepare)) << error;
    const auto before = unpack<bgra8_t>(control), after = unpack<bgra8_t>(corrected);
    for (const UINT eye : {0u, 1u}) {
      ASSERT_GT(line(control, eye), 5 * int(video_w - 256u));
      EXPECT_LT(line(corrected, eye), line(control, eye));
      for (UINT y = 0u; y < desktop_h; ++y) {
        const UINT start = (2u * y + eye) * desktop_w;
        const bool inside = y >= top && y < region.bottom;
        const auto same = [&](UINT x0, UINT x1) {
          return std::equal(before.begin() + start + x0, before.begin() + start + x1, after.begin() + start + x0);
        };
        ASSERT_TRUE(same(0u, inside ? left : desktop_w)) << y;
        if (inside) {
          ASSERT_TRUE(same(region.right, desktop_w)) << y;
        }
      }
    }
  }
}

TEST(HostSbsV2LiveWarpGpuTest, LettersLieOverTheSceneAtTheirOwnPlace) {
  constexpr UINT w = 64, h = 32, left = 24, right = 34, top = 12, bottom = 18;
  constexpr int across = 4, up = 2;
  constexpr rgba32f_t scene {0.25f, 0.25f, 0.25f, 1.0f}, letter {1.0f, 0.75f, 0.5f, 1.0f}, behind {0.0f, 0.5f, 0.0f, 1.0f};
  std::vector<rgba32f_t> source(w * h, scene);
  letters_t text {
    .constants = {1u, 0u, 7u, 0u, 0u, 0u, w, h},
    .map = std::vector<std::uint32_t>(w / 2u * h),
    .ink = std::vector<float>(w * h),
    .behind = std::vector<rgba32f_t>(w * h),
    .shifts = {{}, {float(across), -float(up), -float(across), -float(up)}},
  };
  const auto stands = [&](const int x, const int y) {
    return x >= int(left) && x < int(right) && y >= int(top) && y < int(bottom);
  };
  for (int y = 0; y < int(h); ++y) {
    for (int x = 0; x < int(w); ++x) {
      if (stands(x, y)) {
        source[y * w + x] = letter;
        text.ink[y * w + x] = 1.0f;
        text.behind[y * w + x] = behind;
      }
      for (const int eye_sign : {-1, 1}) {
        if (stands(x + eye_sign * across, y + up)) {
          // Text number two, with a rank above it that the draw does not read.
          text.map[(y / 2 + (eye_sign > 0 ? h / 2u : 0u)) * (w / 2u) + x / 2] = 0x30002u;
        }
      }
    }
  }
  const auto fields = host_sbs_test::constant_draw_fields(w, h, 0.0f);
  const std::vector<float> person(w * h, 1.0f);
  for (const bool focus : {false, true}) {
    SCOPED_TRACE(focus ? "Focus" : "ordinary draw");
    std::string error;
    live_v2_warp_fixture_t warp;
    ASSERT_TRUE(warp.initialize(error, focus ? warp_shader_e::focus : warp_shader_e::live)) << error;
    const auto render = [&](const letters_t *letters) {
      std::vector<std::byte> bytes;
      EXPECT_TRUE(warp.render({.width = w, .height = h, .pixels = source.data(), .fields = &fields, .letters = letters,
        .alpha = &person, .focus_mode = focus ? 1u : 0u}, bytes, error)) << error;
      return bytes;
    };
    const auto packed = unpack<rgba32f_t>(render(&text));
    ASSERT_EQ(packed.size(), 2u * w * h);
    for (int y = 0; y < int(h); ++y) {
      for (int x = 0; x < int(2u * w); ++x) {
        const int eye_sign = x < int(w) ? -1 : 1, column = x % int(w);
        const auto &wanted = stands(column + eye_sign * across, y + up) ? letter : stands(column, y) ? behind : scene;
        const auto &actual = packed[y * 2 * w + x];
        ASSERT_NEAR(actual.r, wanted.r, 0.01f) << x << "," << y;
        ASSERT_NEAR(actual.g, wanted.g, 0.01f) << x << "," << y;
        ASSERT_NEAR(actual.b, wanted.b, 0.01f) << x << "," << y;
      }
    }
    // Without the text's permission nothing of it is drawn, although it is bound.
    auto refused = text;
    refused.constants.enabled = 0u;
    EXPECT_EQ(render(&refused), render(nullptr));
  }
}

TEST(HostSbsV2LiveWarpGpuTest, OrdinaryDrawBindsOnlyThePictureFieldsLettersAndSoftEdges) {
  for (const auto &[file, entry] : {
         std::pair {"sbs_reprojection_v2_live_ps.hlsl", "main_ps"},
         std::pair {"sbs_soft_edge_ps.hlsl", "main_ps"},
         std::pair {"sbs_reprojection_v2_diagnostics_ps.hlsl", "mapping_ps"},
         std::pair {"sbs_reprojection_v2_diagnostics_ps.hlsl", "mask_ps"},
         std::pair {"sbs_reprojection_v2_p010_y_ps.hlsl", "main_p010_y_ps"},
       }) {
    SCOPED_TRACE(std::string(file) + ":" + entry);
    ComPtr<ID3DBlob> bytecode, errors;
    const auto status = D3DCompileFromFile((std::filesystem::path(SUNSHINE_SHADERS_DIR) / file).c_str(),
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
      if (resource.Type == D3D_SIT_CBUFFER || resource.Type == D3D_SIT_SAMPLER) {
        continue;
      }
      // t3..t7 belong to Focus. The recorder leaves them empty here.
      namespace eye = models::host_sbs_eye_field;
      const std::string_view name {resource.Name};
      EXPECT_TRUE(resource.BindPoint < 3u || (resource.BindPoint >= 8u && resource.BindPoint < 12u) ||
                  (resource.BindPoint == platf::dxgi::host_sbs_soft_edge_slot && name == "Evidence") ||
                  (resource.BindPoint == eye::rows_pixel_slot && name == "ShownRows") ||
                  (resource.BindPoint == eye::eyes_pixel_slot && name == "EyeShifts"))
        << resource.Name;
    }
  }
}

TEST(HostSbsEyeFieldGpuTest, FieldsTravelWithTheBaseViewAndItsPublication) {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  constexpr D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &requested, 1u, D3D11_SDK_VERSION, &device, nullptr, &context)));
  struct field_t {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
  };
  const auto create = [&](const UINT width, const UINT height) {
    const CD3D11_TEXTURE2D_DESC desc {DXGI_FORMAT_R32_FLOAT, width, height, 1u, 1u, D3D11_BIND_SHADER_RESOURCE};
    field_t field;
    EXPECT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &field.texture)));
    EXPECT_TRUE(SUCCEEDED(device->CreateShaderResourceView(field.texture.Get(), nullptr, &field.view)));
    return field;
  };
  const auto fill = [&](const field_t &field, const UINT width, const UINT height, const float value) {
    const std::vector<float> values(std::size_t {width} * height, value);
    context->UpdateSubresource(field.texture.Get(), 0u, nullptr, values.data(), width * sizeof(float), 0u);
  };
  const auto base = create(8u, 4u), eyes = create(8u, 8u), rows = create(2u, 1u);

  namespace field = models::host_sbs_eye_field;
  EXPECT_FALSE(field::companions(nullptr));
  EXPECT_FALSE(field::companions(base.view.Get()));
  // One field alone is not a pair.
  EXPECT_FALSE(field::attach(base.view.Get(), eyes.view.Get(), nullptr));
  EXPECT_FALSE(field::companions(base.view.Get()));
  ASSERT_TRUE(field::attach(base.view.Get(), eyes.view.Get(), rows.view.Get()));
  // A second holder of the same Base view reaches the same fields.
  const ComPtr<ID3D11ShaderResourceView> holder = base.view;
  EXPECT_EQ(field::companions(holder.Get()).eyes, eyes.view);
  EXPECT_EQ(field::companions(holder.Get()).rows, rows.view);

  // A completed draw keeps the fields of its own picture while the producer writes the next one.
  namespace publication = models::host_sbs_subtitle_publication;
  publication::pool_t pool;
  publication::inputs_t inputs;
  inputs.fill(base.view.Get());
  fill(eyes, 8u, 8u, 1.0f);
  fill(rows, 2u, 1u, 2.0f);
  const auto held = pool.publish(device.Get(), context.Get(), inputs);
  ASSERT_TRUE(held);
  const auto kept = field::companions(held->srv[publication::base].Get());
  ASSERT_TRUE(kept);
  EXPECT_NE(kept.eyes, eyes.view);
  EXPECT_NE(kept.rows, rows.view);
  fill(eyes, 8u, 8u, 3.0f);
  fill(rows, 2u, 1u, 3.0f);
  for (const auto &[view, value] : {std::pair {kept.eyes, 1.0f}, std::pair {kept.rows, 2.0f}}) {
    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11Texture2D> texture, staging;
    view->GetResource(&resource);
    ASSERT_TRUE(SUCCEEDED(resource.As(&texture)));
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped {};
    ASSERT_TRUE(SUCCEEDED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
    for (UINT y = 0; y < desc.Height; ++y) {
      const auto *line = reinterpret_cast<const float *>(static_cast<const char *>(mapped.pData) + y * mapped.RowPitch);
      EXPECT_TRUE(std::all_of(line, line + desc.Width, [&](const float actual) {
        return actual == value;
      }));
    }
    context->Unmap(staging.Get(), 0u);
  }

  // Without its fields a Base view cannot be published: it could only be drawn flat.
  ASSERT_TRUE(field::attach(base.view.Get(), nullptr, nullptr));
  EXPECT_FALSE(field::companions(base.view.Get()));
  EXPECT_FALSE(pool.publish(device.Get(), context.Get(), inputs));
  EXPECT_TRUE(field::companions(held->srv[publication::base].Get()));
}
