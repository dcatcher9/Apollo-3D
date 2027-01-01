/**
 * @file src/platform/windows/picture_visibility.h
 * @brief Check a desktop picture against the windows drawn above it.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <windows.h>
#include <dwmapi.h>

namespace platf::picture_visibility {
  namespace detail {
    inline constexpr unsigned max_windows = 512;

    [[nodiscard]] inline bool invisible_layer(const HWND window) noexcept {
      BYTE alpha {};
      DWORD flags {};
      return GetLayeredWindowAttributes(window, nullptr, &alpha, &flags) &&
             (flags & LWA_ALPHA) && alpha == 0;
    }

    [[nodiscard]] inline std::uint64_t area(const RECT &r) noexcept {
      const auto width = static_cast<std::int64_t>(r.right) - r.left;
      const auto height = static_cast<std::int64_t>(r.bottom) - r.top;
      return width > 0 && height > 0 ? static_cast<std::uint64_t>(width) * height : 0;
    }

    // The number and position of controls vary by player. Count pixels once
    // when tooltips overlap or a fading control is replaced by another HWND.
    class video_controls_t {
    public:
      explicit video_controls_t(const RECT &video) noexcept:
          single_limit(area(video) / 20), combined_limit(area(video) / 5) {}

      [[nodiscard]] bool small(const RECT &box) const noexcept {
        return single_limit && area(box) <= single_limit;
      }

      void add(const RECT &box) noexcept {
        // At most one rectangle per step of the bounded Z-order walk.
        boxes[count++] = box;
        if (sum <= combined_limit) sum += area(box);
      }

      [[nodiscard]] bool within_limit() noexcept {
        if (sum <= combined_limit) {
          return true;
        }
        // Only the uncommon case needs an exact union. Between consecutive
        // horizontal edges the covered intervals are constant. Merge them
        // from left to right, stopping as soon as coverage exceeds the limit.
        std::array<LONG, 2 * max_windows> edges;
        for (unsigned i = 0; i < count; ++i) {
          edges[2 * i] = boxes[i].top;
          edges[2 * i + 1] = boxes[i].bottom;
        }
        std::sort(edges.begin(), edges.begin() + 2 * count);
        std::sort(boxes.begin(), boxes.begin() + count, [](const RECT &a, const RECT &b) {
          return a.left < b.left;
        });
        std::uint64_t covered = 0;
        for (unsigned j = 1; j < 2 * count; ++j) {
          const LONG top = edges[j - 1], bottom = edges[j];
          if (top == bottom) continue;
          LONG right = boxes.front().left;
          for (unsigned i = 0; i < count; ++i) {
            const auto &r = boxes[i];
            if (r.top > top || r.bottom < bottom || r.right <= right) continue;
            covered += area({(std::max)(right, r.left), top, r.right, bottom});
            if (covered > combined_limit) return false;
            right = r.right;
          }
        }
        return true;
      }

    private:
      const std::uint64_t single_limit, combined_limit;
      std::uint64_t sum {};
      unsigned count {};
      std::array<RECT, max_windows> boxes;
    };

    // On pointer entry Chromium can draw several small controls in their
    // own popup HWNDs. Only the verified video's own controls qualify.
    [[nodiscard]] inline bool include_video_control(
      const HWND root, const HWND window, const RECT &bounds, const RECT &video, video_controls_t &controls
    ) noexcept {
      if (!controls.small(bounds) || IsRectEmpty(&bounds) ||
          bounds.left < video.left || bounds.right > video.right ||
          bounds.top < video.top || bounds.bottom > video.bottom) {
        return false;
      }
      if (GetWindow(window, GW_OWNER) != root || GetForegroundWindow() == window) {
        return false;
      }
      const auto style = GetWindowLongW(window, GWL_STYLE);
      DWORD owner_pid {}, widget_pid {};
      wchar_t name[64] {};
      if (!(style & WS_POPUP) || (style & (WS_CAPTION | WS_THICKFRAME)) ||
          !GetWindowThreadProcessId(root, &owner_pid) || !owner_pid ||
          !GetWindowThreadProcessId(window, &widget_pid) || widget_pid != owner_pid ||
          !GetClassNameW(window, name, 64)) {
        return false;
      }
      const std::wstring_view kind(name);
      if (!kind.starts_with(L"Chrome_WidgetWin_") && kind != L"tooltips_class32") {
        return false;
      }
      controls.add(bounds);
      return true;
    }

    [[nodiscard]] inline bool obscures(
      const HWND window, const RECT &picture, const HWND root, const RECT &video, video_controls_t &controls
    ) noexcept {
      if (!IsWindowVisible(window) || IsIconic(window)) {
        return false;
      }

      // Eliminate windows on other displays and beside the picture before asking DWM.
      RECT bounds {}, overlap {};
      if (!GetWindowRect(window, &bounds)) {
        return true;
      }
      if (!IntersectRect(&overlap, &bounds, &picture)) {
        return false;
      }
      DWORD cloaked {};
      if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return false;
      }
      // GetWindowRect includes invisible resize borders. Adjacent snapped windows can
      // therefore overlap in USER32 even when the two pictures are side by side.
      RECT frame {};
      if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
          !IsRectEmpty(&frame) && !IntersectRect(&overlap, &frame, &picture)) {
        return false;
      }

      RECT region {};
      if (GetWindowRgnBox(window, &region) == NULLREGION || invisible_layer(window)) {
        return false;
      }
      return !include_video_control(root, window, bounds, video, controls);
    }
  }  // namespace detail

  /**
   * Caller supplies a top-level picture owner and its current picture in physical desktop
   * coordinates under per-monitor DPI awareness. The caller checks process, client and
   * capture mapping. A partial overlap counts, including a strip away from the centre.
   */
  [[nodiscard]] inline bool uncovered(
    const HWND root, const RECT picture, const HWND included_dialog = nullptr, const RECT video = {}
  ) noexcept {
    if (!root || IsRectEmpty(&picture) || !IsWindowVisible(root) || IsIconic(root) ||
        GetAncestor(root, GA_ROOT) != root) {
      return false;
    }

    // Stop at the picture owner. A disappearing window, changing Z order or a long
    // chain must never leave the capture thread in an unbounded walk.
    detail::video_controls_t controls(video);
    HWND window = GetTopWindow(nullptr);
    for (unsigned count = 0; window && count < detail::max_windows; ++count) {
      if (window == root) {
        DWORD cloaked {};
        return SUCCEEDED(DwmGetWindowAttribute(root, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
               !cloaked && !detail::invisible_layer(root) && controls.within_limit();
      }
      if (window != included_dialog && detail::obscures(window, picture, root, video, controls)) {
        return false;
      }
      window = GetWindow(window, GW_HWNDNEXT);
    }
    return false;
  }
}  // namespace platf::picture_visibility
