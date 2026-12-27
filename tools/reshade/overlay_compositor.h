// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// ReShade's UUID templates require the Windows declarations first on MinGW.
// clang-format off
#include <windows.h>
#include <reshade_api.hpp>
// clang-format on
#include <cstdint>
#include <dxgiformat.h>
#include <memory>
#include <unknwn.h>

namespace sunshine::overlay {
  // One instance belongs to one export ring and serves its slots in the order
  // their work is recorded, so one control layer and one stereo image are
  // enough. The caller must retain it until the ring's fence passed its last
  // composition, including after cancel(). No ReShade wrappers are retained by
  // the destructor: all GPU ownership is COM.
  class compositor_t {
  public:
    compositor_t();
    ~compositor_t();
    compositor_t(const compositor_t &) = delete;
    compositor_t &operator=(const compositor_t &) = delete;

    // On the presenting thread: what create() depends on. device and context
    // are native; D3D12 takes no context. Width is ONE eye. export_color is
    // srgb, scrgb (FP16) or hdr10_pq (10-bit Rec.2020 ST 2084 codes, from an
    // HDR10 or native scRGB source; docs/reshade-sbs.md, PQ wire transfer).
    // False: these formats and colours, or a D3D12 capture in this ReShade
    // version, have no overlay.
    bool open(reshade::api::device_api backend, IUnknown *device, IUnknown *context, std::uint32_t width, std::uint32_t height, DXGI_FORMAT native_format, DXGI_FORMAT export_format, reshade::api::color_space source_color, reshade::api::color_space export_color);

    // Creates the images and pipelines, once, on any thread that may call the
    // device; ready() or failed() from then on.
    void create();
    bool ready() const;
    bool failed() const;

    // The stereo picture to compose over, 2*width x height in the export
    // format: the caller writes it before finish(). It rests in COMMON on
    // D3D12. Null until ready().
    reshade::api::resource scene() const;

    // Arms this Present's composition of the controls ReShade draws into
    // native_rtv over scene() into destination, which has scene()'s size and
    // format and enters and leaves COMMON on D3D12. The composite writes every
    // destination pixel, the scene's own wherever the controls are transparent.
    bool prepare(reshade::api::effect_runtime *runtime, reshade::api::resource_view native_rtv, reshade::api::resource destination);

    // Call from reshade_overlay while the runtime's ImGui context is current.
    // The add-on must register with the pinned ImGui 1.92.5 forwarding table.
    void append_capture_callback();

    // Call from reshade_present, before the slot's ready fence is signaled.
    // False means this slot must NOT be published. No waits or readbacks occur.
    bool finish();
    void cancel();

  private:
    struct impl_t;
    std::unique_ptr<impl_t> impl_;
  };
}  // namespace sunshine::overlay
