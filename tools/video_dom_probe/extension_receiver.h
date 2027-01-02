#pragma once

#include "tools/video_dom_probe/extension_protocol.h"
#include <cstring>
#include <windows.h>

namespace video_dom_probe::extension {
  // All access is on the helper's WinEvent thread. The window procedure can
  // run inside a COM call. Handoffs may check Win32 geometry, never call IA2.
  class receiver_t {
  public:
    explicit receiver_t(decltype(&GetForegroundWindow) foreground = GetForegroundWindow):
        foreground_(foreground) {}
    receiver_t(const receiver_t &) = delete;
    receiver_t &operator=(const receiver_t &) = delete;

    using handoff_check_t = bool (*)(const packet_t &);

    bool start(handoff_check_t can_take_over) {
      can_take_over_ = can_take_over;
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

    // A foreground change can invalidate an accessibility walk without
    // changing this document. Withdraw its geometry until a new sample,
    // retaining only the right to refresh within the original deadline.
    void covered(HWND root) {
      if (packet.count && state_ == state_e::current && packet.window == reinterpret_cast<std::uintptr_t>(root)) {
        state_ = state_e::covered;
        dirty = true;
      }
    }

    void invalidate_document(HWND root) {
      if (root && packet.window == reinterpret_cast<std::uintptr_t>(root)) {
        state_ = state_e::invalidated;
        dirty = true;
      }
    }

    bool fresh() const {
      return packet.count && state_ == state_e::current &&
             GetTickCount64() - packet.sent_ms <= lifetime_ms && same_window(packet);
    }

    // A heartbeat may keep the document alive without monopolizing the
    // capture loop. Let a covering browser run its own accessibility scan.
    template<class Visible, class Browser>
    bool can_publish(rect_t picture, Visible visible, Browser browser) const {
      if (!fresh()) return false;
      const auto owner = reinterpret_cast<HWND>(packet.window);
      const auto focused = foreground_();
      return !focused || focused == owner || (rect_valid(picture) && visible(owner, picture)) || !browser(focused);
    }

    std::string_view loss_reason() const {
      if (!packet.count && packet.release_reason < release_reasons.size()) return release_reasons[packet.release_reason];
      if (GetTickCount64() - packet.sent_ms > lifetime_ms) return "expired";
      if (!same_window(packet)) return "window-changed";
      if (state_ == state_e::covered) return "covered";
      if (state_ == state_e::invalidated) return "page-event";
      return "validation-failed";
    }

  private:
    static bool same_window(const packet_t &report) {
      const auto root = reinterpret_cast<HWND>(report.window);
      DWORD pid {};
      return root && IsWindow(root) && GetAncestor(root, GA_ROOT) == root &&
             GetWindowThreadProcessId(root, &pid) && pid == report.pid;
    }

    static LRESULT CALLBACK receive(HWND window, UINT msg, WPARAM w, LPARAM l) {
      if (msg == WM_NCCREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(l);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
      }
      if (msg != WM_COPYDATA) return DefWindowProcW(window, msg, w, l);
      auto *self = reinterpret_cast<receiver_t *>(GetWindowLongPtrW(window, GWLP_USERDATA));
      const auto *data = reinterpret_cast<const COPYDATASTRUCT *>(l);
      if (!self || !data || !data->lpData ||
          (data->cbData != sizeof(packet_t) && data->cbData != offsetof(packet_t, pictures))) return FALSE;
      const bool continuation = data->dwData == continuation_message_id;
      if (!continuation && data->dwData != message_id) return FALSE;
      packet_t incoming {};
      // A bridge already running during a helper update can send the old
      // prefix. Keep the missing per-player picture bounds empty.
      std::memcpy(&incoming, data->lpData, data->cbData);
      const auto now = GetTickCount64();
      const bool bound = self->state_ != state_e::invalidated;
      if (!incoming.bridge || !incoming.pid || now - incoming.sent_ms > 300) return FALSE;
      if (!incoming.count) {
        if (continuation || incoming.release_reason >= release_reasons.size() || self->packet.bridge != incoming.bridge ||
            self->packet.pid != incoming.pid ||
            (incoming.document && self->packet.document != incoming.document)) return FALSE;
        incoming = released_packet(self->packet, incoming, now, bound && same_window(incoming));
      } else if (!valid(incoming) || !same_window(incoming) ||
                 !accepts_window(self->packet, incoming, continuation ? 0u : reinterpret_cast<std::uintptr_t>(self->foreground_()),
                                 now, bound)) {
        return FALSE;
      } else if (self->packet.window && self->packet.window != incoming.window &&
                 bound && binding_alive(self->packet, now) && same_window(self->packet) &&
                 (!self->can_take_over_ || !self->can_take_over_(incoming))) {
        // A negative observation belongs to its own window. It cannot
        // revoke a visible player or a suspended binding in another one.
        return FALSE;
      }
      self->packet = incoming;
      self->state_ = state_e::current;
      self->dirty = true;
      return TRUE;
    }

    decltype(&GetForegroundWindow) foreground_;
    handoff_check_t can_take_over_ {};
    HWND window_ {};
    enum class state_e { current, covered, invalidated };
    state_e state_ {state_e::invalidated};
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
