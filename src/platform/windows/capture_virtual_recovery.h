#pragma once

#include "display_config.h"
#include <dxgi1_6.h>

namespace platf::dxgi::detail {
  // AcquireNextFrame or ReleaseFrame can lose access before the DXGI factory
  // is marked stale. Access denied (including a secure desktop) is distinct.
  constexpr bool duplication_lost(HRESULT status) noexcept {
    return status == DXGI_ERROR_ACCESS_LOST || status == WAIT_ABANDONED;
  }

  constexpr bool transient_duplicate_failure(HRESULT status) noexcept {
    return status == DXGI_ERROR_ACCESS_LOST || status == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE ||
           status == DXGI_ERROR_SESSION_DISCONNECTED;
  }

  // A GDI name can be recycled. Only the same exclusive target and the same
  // desktop/colour contract allow the encoder and its shared image pool to survive.
  struct virtual_capture_t {
    display_config::display_target_t target;
    // An indirect display's CCD target and DXGI render adapter can have different LUIDs.
    // Reopen duplication on the original render adapter. Verify the CCD target separately.
    LUID capture_adapter_id {};
    std::uint64_t generation {};
    DXGI_OUTPUT_DESC1 output {};
    DXGI_OUTDUPL_DESC duplication {};

    bool same_capture_adapter(const LUID &adapter) const noexcept {
      return display_config::same_luid(capture_adapter_id, adapter);
    }

    // A live resize can finish while the replacement DXGI output is still unavailable.
    // This is a veto only. A match can never authorize duplicating or retaining pixels.
    bool source_size_changed(const display_config::topology_t &desktop) const noexcept {
      if (desktop.paths.size() != 1 || !display_config::valid_rect(output.DesktopCoordinates)) return false;
      const auto &path = desktop.paths.front();
      if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) ||
          !display_config::same_luid(path.targetInfo.adapterId, target.adapter_id) ||
          path.targetInfo.id != target.target_id ||
          path.sourceInfo.modeInfoIdx >= desktop.modes.size()) return false;
      const auto &mode = desktop.modes[path.sourceInfo.modeInfoIdx];
      if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ||
          mode.id != path.sourceInfo.id || !display_config::same_luid(mode.adapterId, path.sourceInfo.adapterId) ||
          !mode.sourceMode.width || !mode.sourceMode.height) return false;
      const auto &rect = output.DesktopCoordinates;
      return mode.sourceMode.width != static_cast<UINT>(rect.right - rect.left) ||
             mode.sourceMode.height != static_cast<UINT>(rect.bottom - rect.top);
    }

    bool same_output(const virtual_capture_t &other) const {
      const auto &a = output;
      const auto &b = other.output;
      return generation == other.generation &&
             same_capture_adapter(other.capture_adapter_id) &&
             display_config::same_luid(target.adapter_id, other.target.adapter_id) &&
             target.target_id == other.target.target_id &&
             display_config::same_device_path(target.device_path, other.target.device_path) &&
             display_config::same_device_path(target.display_name, other.target.display_name) &&
             a.AttachedToDesktop && b.AttachedToDesktop &&
             EqualRect(&a.DesktopCoordinates, &b.DesktopCoordinates) &&
             a.Rotation == b.Rotation && a.ColorSpace == b.ColorSpace &&
             a.BitsPerColor == b.BitsPerColor && a.MinLuminance == b.MinLuminance &&
             a.MaxLuminance == b.MaxLuminance && a.MaxFullFrameLuminance == b.MaxFullFrameLuminance;
    }

    bool same_mode(const DXGI_OUTDUPL_DESC &d) const {
      const auto &a = duplication.ModeDesc;
      const auto &b = d.ModeDesc;
      return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format &&
             a.RefreshRate.Numerator == b.RefreshRate.Numerator &&
             a.RefreshRate.Denominator == b.RefreshRate.Denominator &&
             a.Scaling == b.Scaling && a.ScanlineOrdering == b.ScanlineOrdering &&
             duplication.Rotation == d.Rotation && duplication.DesktopImageInSystemMemory == d.DesktopImageInSystemMemory;
    }
  };
}  // namespace platf::dxgi::detail
