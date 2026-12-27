// SPDX-License-Identifier: GPL-3.0-only
// The export source of a Present: what the native renderer packs
// (publisher_t::describe).
#include "../exporter_internal.h"

namespace sunshine_exporter {
  bool publisher_t::describe(api::effect_runtime *runtime, runtime_t &proof, source_t &source) {
    std::uint32_t width = 0, height = 0;
    runtime->get_screenshot_width_and_height(&width, &height);
    if (width != proof.width || height != proof.height) {
      return false;
    }
    source.width = width;
    source.height = height;
    source.format = static_cast<DXGI_FORMAT>(proof.output_format);
    source.color = proof.color;
    source.window = static_cast<HWND>(runtime->get_hwnd());
    if (!proof.adapter_known) {
      auto *device = runtime->get_device();
      if (device->get_api() == api::device_api::d3d11) {
        com_ptr<IDXGIDevice> dxgi;
        com_ptr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC adapter_desc {};
        auto *native = reinterpret_cast<ID3D11Device *>(device->get_native());
        if (FAILED(native->QueryInterface(IID_PPV_ARGS(dxgi.put()))) || FAILED(dxgi->GetAdapter(adapter.put())) || FAILED(adapter->GetDesc(&adapter_desc))) {
          return false;
        }
        std::memcpy(&proof.adapter_luid, &adapter_desc.AdapterLuid, sizeof(proof.adapter_luid));
      } else {
        const LUID luid = reinterpret_cast<ID3D12Device *>(device->get_native())->GetAdapterLuid();
        std::memcpy(&proof.adapter_luid, &luid, sizeof(proof.adapter_luid));
      }
      proof.adapter_known = true;
    }
    source.adapter = proof.adapter_luid;
    return wire::supported_format(static_cast<std::uint32_t>(source.format), source.color.output);
  }
}  // namespace sunshine_exporter
