/**
 * @file src/platform/windows/display_vram_internal.h
 * @brief Declarations shared by the Direct3D 11 capture, shader loading and encode device sources.
 */
#pragma once

// standard includes
#include <cstdint>
#include <optional>
#include <string>

// local includes
#include "display.h"
#include "display_shader_manifest.h"
#include "src/host_sbs/shader_cache.h"
#include "src/logging.h"
#include "src/utility.h"

#if !defined(SUNSHINE_SHADERS_DIR)  // for testing this needs to be defined in cmake as we don't do an install
  #define SUNSHINE_SHADERS_DIR SUNSHINE_ASSETS_DIR "/shaders/directx"
#endif

namespace platf {
  using namespace std::literals;
}

namespace platf::dxgi {

  template<class T>
  buf_t make_buffer(device_t::pointer device, const T &t) {
    static_assert(sizeof(T) % 16 == 0, "Buffer needs to be aligned on a 16-byte alignment");

    D3D11_BUFFER_DESC buffer_desc {
      sizeof(T),
      D3D11_USAGE_IMMUTABLE,
      D3D11_BIND_CONSTANT_BUFFER
    };

    D3D11_SUBRESOURCE_DATA init_data {
      &t
    };

    buf_t::pointer buf_p;
    auto status = device->CreateBuffer(&buffer_desc, &init_data, &buf_p);
    if (status) {
      BOOST_LOG(error) << "Failed to create buffer: [0x"sv << util::hex(status).to_string_view() << ']';
      return nullptr;
    }

    return buf_t {buf_p};
  }

  blend_t make_blend(device_t::pointer device, bool enable, bool invert);

  // Defined in display_vram_shaders.cpp and filled by init().
#define DISPLAY_SHADER_BLOB_EXTERN(stem, stage) extern blob_t stem##_hlsl;
  WINDOWS_DISPLAY_SHADERS(DISPLAY_SHADER_BLOB_EXTERN)
#undef DISPLAY_SHADER_BLOB_EXTERN

  extern models::host_sbs_shader_cache::bytecode_t sbs_reprojection_v2_live_ps_hlsl;
  extern models::host_sbs_shader_cache::bytecode_t sbs_soft_edge_ps_hlsl;
  extern std::string sbs_reprojection_v2_live_source_closure_sha256;
  extern models::host_sbs_shader_cache::bytecode_t sbs_reprojection_v2_p010_y_ps_hlsl;
  extern std::string sbs_reprojection_v2_p010_y_source_closure_sha256;
  extern models::host_sbs_shader_cache::bytecode_t sbs_flat_identity_ps_hlsl;
  extern models::host_sbs_shader_cache::bytecode_t sbs_reprojection_vs_hlsl;

  struct img_d3d_t: public platf::img_t {
    // These objects are owned by the display_t's ID3D11Device
    texture2d_t capture_texture;
    render_target_t capture_rt;
    keyed_mutex_t capture_mutex;

    // Shared handle used by an encode device to open capture_texture.
    HANDLE encoder_texture_handle = {};
    // Changes when this pooled image replaces its shared resource.
    std::uint64_t capture_texture_generation = 0;

    // Set to true if the image corresponds to a dummy texture used prior to
    // the first successful capture of a desktop frame
    bool dummy = false;

    // Set to true if the image is blank (contains no content at all, including a cursor)
    bool blank = true;

    // Unique identifier for this image
    uint32_t id = 0;

    // DXGI format of this image texture
    DXGI_FORMAT format;

    // DDup-only identity and exact bounded damage history for the committed desktop surface.
    // Cursor-only outputs retain their base surface's snapshot. WGC and dummy images leave this
    // disengaged so consumers fail open.
    std::optional<detail::ddup_damage_snapshot_t> ddup_damage;

    // DDup capture owns this pixel history for the lifetime of the texture. A metadata-only
    // delivery can change the published cursor without touching the baked cursor below.
    std::uint64_t ddup_desktop_serial = 0;
    D3D11_BOX ddup_cursor_box {};

    // The desktop capture already contains this cursor. External SBS bypasses those pixels,
    // so retain its immutable CPU shape and position for composition on the encoder device.
    sbs_cursor::snapshot_t cursor;

    virtual ~img_d3d_t() override {
      if (encoder_texture_handle) {
        CloseHandle(encoder_texture_handle);
      }
    };
  };

  blob_t compile_shader(LPCSTR file, LPCSTR entrypoint, LPCSTR shader_model);

  int init();
}  // namespace platf::dxgi
