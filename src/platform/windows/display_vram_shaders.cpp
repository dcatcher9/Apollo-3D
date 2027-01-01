/**
 * @file src/platform/windows/display_vram_shaders.cpp
 * @brief Windows display shader bytecode: the shared blobs, runtime compilation and startup loading.
 */
// standard includes
#include <array>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

// platform includes
#include <d3dcompiler.h>

// local includes
#include "display.h"
#include "display_shader_manifest.h"
#include "display_vram_internal.h"
#include "host_sbs_pipeline.h"
#include "misc.h"
#include "src/host_sbs/shader_cache.h"
#include "src/logging.h"

namespace platf::dxgi {

#define DISPLAY_SHADER_BLOB(stem, stage) blob_t stem##_hlsl;
  WINDOWS_DISPLAY_SHADERS(DISPLAY_SHADER_BLOB)
#undef DISPLAY_SHADER_BLOB

  // Authenticated production Host SBS V2 shaders. The renderer closure covers the warp and edge
  // pixel shaders plus the shared fullscreen vertex shader; the independent fallback closure covers the
  // flat-identity pixel shader plus the same vertex shader. Dump-only entry points are
  // snapshotted and compiled lazily by the per-device dumper, outside startup and production
  // frame timing.
  models::host_sbs_shader_cache::bytecode_t sbs_reprojection_v2_live_ps_hlsl;
  models::host_sbs_shader_cache::bytecode_t sbs_soft_edge_ps_hlsl;
  std::string sbs_reprojection_v2_live_source_closure_sha256;
  models::host_sbs_shader_cache::bytecode_t sbs_reprojection_v2_p010_y_ps_hlsl;
  std::string sbs_reprojection_v2_p010_y_source_closure_sha256;
  models::host_sbs_shader_cache::bytecode_t sbs_flat_identity_ps_hlsl;
  models::host_sbs_shader_cache::bytecode_t sbs_reprojection_vs_hlsl;

  blob_t compile_shader(LPCSTR file, LPCSTR entrypoint, LPCSTR shader_model) {
    blob_t::pointer msg_p = nullptr;
    blob_t::pointer compiled_p;

    DWORD flags = D3DCOMPILE_ENABLE_STRICTNESS;

#ifndef NDEBUG
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    // Keep production shader compilation aligned with the SBS evaluator and the depth-compute
    // path. The D3DCompile default is only optimization level 1, which leaves avoidable work in
    // the full-resolution reprojection loop.
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

    auto wFile = from_utf8(file);
    auto status = D3DCompileFromFile(wFile.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entrypoint, shader_model, flags, 0, &compiled_p, &msg_p);

    if (msg_p) {
      BOOST_LOG(warning) << std::string_view {(const char *) msg_p->GetBufferPointer(), msg_p->GetBufferSize() - 1};
      msg_p->Release();
    }

    if (status) {
      BOOST_LOG(error) << "Couldn't compile ["sv << file << "] [0x"sv << util::hex(status).to_string_view() << ']';
      return nullptr;
    }

    return blob_t {compiled_p};
  }

  blob_t compile_pixel_shader(LPCSTR file) {
    return compile_shader(file, "main_ps", "ps_5_0");
  }

  blob_t compile_vertex_shader(LPCSTR file) {
    return compile_shader(file, "main_vs", "vs_5_0");
  }

  int init() {
    BOOST_LOG(info) << "Loading Windows display shaders..."sv;
    namespace cache = models::host_sbs_shader_cache;

#define DISPLAY_SHADER_TARGET(stem, stage) std::addressof(stem##_hlsl),
    const std::array targets {WINDOWS_DISPLAY_SHADERS(DISPLAY_SHADER_TARGET)};
#undef DISPLAY_SHADER_TARGET
    static_assert(targets.size() == display_shader_specs.size());

    std::size_t embedded_count = 0u;
#ifdef NDEBUG
    const auto display_sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, display_shader_specs);
#endif
    for (std::size_t index = 0u; index < targets.size(); ++index) {
      const auto &spec = display_shader_specs[index];
      blob_t bytecode;
#ifdef NDEBUG
      const auto embedded = cache::get_embedded(display_sources, spec);
      if (embedded && SUCCEEDED(D3DCreateBlob(embedded->size(), &bytecode))) {
        std::memcpy(bytecode->GetBufferPointer(), embedded->data(), embedded->size());
        ++embedded_count;
      }
#endif
      if (!bytecode) {
        const auto path = SUNSHINE_SHADERS_DIR "/" + std::string {spec.filename};
        bytecode = compile_shader(path.c_str(), spec.entrypoint.data(), spec.target.data());
        // The tiled P010 chroma program is optional: its encoder falls back to raster chroma.
        if (!bytecode && spec.filename != "p010_uv_tile_cs.hlsl"sv &&
            spec.filename != "sbs_focus_text_stats_cs.hlsl"sv &&
            spec.filename != "sbs_focus_input_cs.hlsl"sv && spec.filename != "sbs_focus_blur_cs.hlsl"sv &&
            spec.filename != "game_text_split_ps.hlsl"sv && spec.filename != "game_text_overlay_ps.hlsl"sv &&
            spec.filename != "game_text_collect_cs.hlsl"sv && spec.filename != "game_text_plane_cs.hlsl"sv) {
          return -1;
        }
      }
      *targets[index] = std::move(bytecode);
    }

    sbs_reprojection_v2_live_ps_hlsl.reset();
    sbs_soft_edge_ps_hlsl.reset();
    sbs_reprojection_v2_live_source_closure_sha256.clear();
    sbs_reprojection_v2_p010_y_ps_hlsl.reset();
    sbs_reprojection_v2_p010_y_source_closure_sha256.clear();
    sbs_flat_identity_ps_hlsl.reset();
    sbs_reprojection_vs_hlsl.reset();

    {
      // Host AI remains available independently of the local-AR provider selection. Game
      // converters never instantiate this renderer, but a later Host AI session may need it.
      auto renderer = host_sbs_pipeline::load_renderer(SUNSHINE_SHADERS_DIR);
      sbs_reprojection_v2_live_source_closure_sha256 = std::move(renderer.observed_closure);
      sbs_reprojection_v2_live_ps_hlsl = std::move(renderer.pixel);
      sbs_soft_edge_ps_hlsl = std::move(renderer.soft_edges);
      sbs_reprojection_vs_hlsl = std::move(renderer.vertex);
      if (!sbs_reprojection_v2_live_ps_hlsl) {
        BOOST_LOG(warning)
          << "Host SBS V2 renderer authentication or compilation failed; Host SBS will stream "sv
             "current-frame flat identity (observed closure "sv
          << sbs_reprojection_v2_live_source_closure_sha256 << ", expected "sv
          << cache::parallax_v2_live_renderer_source_closure_sha256 << ")."sv;
      }
      const auto p010_y_sources = cache::snapshot_sources(
        SUNSHINE_SHADERS_DIR,
        cache::parallax_v2_p010_y_specs
      );
      sbs_reprojection_v2_p010_y_source_closure_sha256 =
        cache::source_closure_sha256(p010_y_sources);
      const bool p010_y_authenticated =
        p010_y_sources &&
        sbs_reprojection_v2_p010_y_source_closure_sha256 ==
          cache::parallax_v2_p010_y_source_closure_sha256;
      if (p010_y_authenticated) {
        sbs_reprojection_v2_p010_y_ps_hlsl = cache::get(
          p010_y_sources,
          cache::parallax_v2_p010_y_renderer
        );
      }
      if (!sbs_reprojection_v2_p010_y_ps_hlsl) {
        BOOST_LOG(info)
          << "Host SBS direct P010 luma optimization is unavailable; retaining the established "sv
             "RGB-to-P010 path (observed closure "sv
          << sbs_reprojection_v2_p010_y_source_closure_sha256 << ", expected "sv
          << cache::parallax_v2_p010_y_source_closure_sha256 << ")."sv;
      }
    }

    // This independent current-frame identity renderer is the safety net for Host SBS. Its
    // failure must not disable ordinary non-SBS video; a Host SBS device will reject creation
    // only if neither this shader nor the authenticated V2 renderer can be created. It shares
    // the pinned vertex shader through its own closure so an edited flat renderer (or vertex
    // shader) cannot silently alter stereo geometry.
    const auto fallback_sources = cache::snapshot_sources(
      SUNSHINE_SHADERS_DIR,
      cache::sbs_flat_fallback_specs
    );
    const auto fallback_closure = cache::source_closure_sha256(fallback_sources);
    const bool fallback_authenticated = fallback_sources &&
                                        fallback_closure ==
                                          cache::sbs_flat_fallback_source_closure_sha256;
    if (fallback_authenticated) {
      sbs_flat_identity_ps_hlsl = cache::get(fallback_sources, cache::sbs_flat_identity);
      if (!sbs_reprojection_vs_hlsl) {
        sbs_reprojection_vs_hlsl = cache::get(
          fallback_sources,
          cache::sbs_reprojection_vertex
        );
      }
    }
    if (!sbs_flat_identity_ps_hlsl) {
      BOOST_LOG(warning)
        << "Host SBS flat-identity authentication or compilation failed; ordinary video "sv
           "remains enabled (observed closure "sv
        << fallback_closure << ", expected "sv
        << cache::sbs_flat_fallback_source_closure_sha256 << ")."sv;
    }
    if (!sbs_reprojection_vs_hlsl) {
      // Both Host SBS closures failed. Non-SBS presentation still needs the fullscreen-triangle
      // vertex shader, so compile it unpinned; Host SBS device creation will reject separately
      // because neither pinned pixel shader is available.
      const auto vertex_only_sources = cache::snapshot_sources(
        SUNSHINE_SHADERS_DIR,
        std::array {cache::sbs_reprojection_vertex}
      );
      if (vertex_only_sources) {
        sbs_reprojection_vs_hlsl = cache::get(
          vertex_only_sources,
          cache::sbs_reprojection_vertex
        );
      }
      if (!sbs_reprojection_vs_hlsl) {
        BOOST_LOG(error) << "Failed to compile the shared fullscreen vertex shader"sv;
        return -1;
      }
    }
    BOOST_LOG(info) << "Windows display shaders ready (embedded="sv << embedded_count
                    << ", runtime_compiled="sv << display_shader_specs.size() - embedded_count << ")."sv;

    return 0;
  }
}  // namespace platf::dxgi
