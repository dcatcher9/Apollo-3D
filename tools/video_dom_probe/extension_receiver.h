#pragma once

#include "tools/video_dom_probe/extension_protocol.h"
#include <atomic>
#include <cstring>
#include <windows.h>

namespace video_dom_probe::extension {
  // All access is on the helper's WinEvent thread. The window procedure can
  // run inside a COM call, so it only copies a fixed-size, untrusted record.
  class receiver_t {
  public:
    receiver_t() = default;
    receiver_t(const receiver_t &) = delete;
    receiver_t &operator=(const receiver_t &) = delete;

    bool start(const std::atomic_uint64_t &generation) {
      generation_ = &generation;
      WNDCLASSW wc {};
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpfnWndProc = receive;
      wc.lpszClassName = receiver_class;
      if (!RegisterClassW(&wc)) return false;
      window_ = CreateWindowExW(0, receiver_class, L"", 0, 0, 0, 0, 0,
                                HWND_MESSAGE, nullptr, wc.hInstance, this);
      if (!window_) UnregisterClassW(receiver_class, wc.hInstance);
      return window_ != nullptr;
    }

    ~receiver_t() {
      if (window_) {
        DestroyWindow(window_);
        UnregisterClassW(receiver_class, GetModuleHandleW(nullptr));
      }
    }

    bool dirty {};
    packet_t packet {};

    bool fresh() const {
      return packet.count && generation_ && epoch_ == generation_->load(std::memory_order_relaxed) &&
             GetTickCount64() - packet.sent_ms <= lifetime_ms &&
             reinterpret_cast<std::uintptr_t>(GetForegroundWindow()) == packet.window;
    }

    std::string_view loss_reason() const {
      if (!packet.count && packet.release_reason < release_reasons.size()) return release_reasons[packet.release_reason];
      if (GetTickCount64() - packet.sent_ms > lifetime_ms) return "expired";
      if (reinterpret_cast<std::uintptr_t>(GetForegroundWindow()) != packet.window) return "foreground-changed";
      if (!fresh()) return "page-or-focus-event";
      return "validation-failed";
    }

  private:
    static LRESULT CALLBACK receive(HWND window, UINT msg, WPARAM w, LPARAM l) {
      if (msg == WM_NCCREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(l);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
      }
      if (msg != WM_COPYDATA) return DefWindowProcW(window, msg, w, l);
      auto *self = reinterpret_cast<receiver_t *>(GetWindowLongPtrW(window, GWLP_USERDATA));
      const auto *data = reinterpret_cast<const COPYDATASTRUCT *>(l);
      if (!self || !data || data->dwData != message_id || data->cbData != sizeof(packet_t) || !data->lpData) return FALSE;
      packet_t incoming {};
      std::memcpy(&incoming, data->lpData, sizeof(incoming));
      if (!incoming.bridge || !incoming.pid || GetTickCount64() - incoming.sent_ms > 300) return FALSE;
      if (!incoming.count) {
        if (incoming.release_reason >= release_reasons.size() || self->packet.bridge != incoming.bridge) return FALSE;
      } else if (!valid(incoming) || incoming.window != reinterpret_cast<std::uintptr_t>(GetForegroundWindow())) {
        return FALSE;
      }
      self->packet = incoming;
      self->epoch_ = self->generation_->load(std::memory_order_relaxed);
      self->dirty = true;
      return TRUE;
    }

    HWND window_ {};
    const std::atomic_uint64_t *generation_ {};
    std::uint64_t epoch_ {};
  };

  // Map physical CSS coordinates from the visible renderer, never infer a
  // toolbar height. A mismatched or ambiguous viewport uses the IA2 route.
  inline std::optional<rect_t> renderer_viewport(HWND root, rect_t client, const packet_t &packet) {
    struct search_t {
      const packet_t &packet;
      std::optional<rect_t> found;
      bool ambiguous {};
    } search {packet, {}};
    EnumChildWindows(root, [](HWND child, LPARAM parameter) -> BOOL {
      auto &search = *reinterpret_cast<search_t *>(parameter);
      wchar_t name[64] {};
      RECT bounds {};
      if (!IsWindowVisible(child) || !GetClassNameW(child, name, 64) ||
          std::wstring_view(name) != L"Chrome_RenderWidgetHostHWND" || !GetWindowRect(child, &bounds)) return TRUE;
      const rect_t box {bounds.left, bounds.top, bounds.right, bounds.bottom};
      if (!viewport_matches(search.packet, box)) return TRUE;
      if (search.found && *search.found != box) search.ambiguous = true;
      search.found = box;
      return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    if (search.ambiguous) return {};
    if (!search.found && viewport_matches(packet, client)) return client;
    return search.found;
  }
}  // namespace video_dom_probe::extension
