/**
 * @file src/platform/windows/foreground_window_region.cpp
 * @brief Synchronous, fail-closed foreground-window geometry for Host SBS.
 */

#include "foreground_window_region.h"
#include "picture_visibility.h"

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

#include <dwmapi.h>
#include <windows.h>

namespace platf::foreground_window {
  namespace {
    [[nodiscard]] constexpr bool contains(
      const rect_t outer,
      const rect_t inner
    ) noexcept {
      return outer.valid() && inner.valid() &&
             inner.left >= outer.left && inner.top >= outer.top &&
             inner.right <= outer.right && inner.bottom <= outer.bottom;
    }

    [[nodiscard]] constexpr bool intersects(
      const rect_t left,
      const rect_t right
    ) noexcept {
      return left.valid() && right.valid() &&
             std::max(left.left, right.left) < std::min(left.right, right.right) &&
             std::max(left.top, right.top) < std::min(left.bottom, right.bottom);
    }

    [[nodiscard]] constexpr std::uint64_t span_width(const rect_t rect) noexcept {
      return rect.valid() ?
               static_cast<std::uint64_t>(
                 static_cast<std::int64_t>(rect.right) - rect.left
               ) :
               0u;
    }

    [[nodiscard]] constexpr std::uint64_t span_height(const rect_t rect) noexcept {
      return rect.valid() ?
               static_cast<std::uint64_t>(
                 static_cast<std::int64_t>(rect.bottom) - rect.top
               ) :
               0u;
    }

    [[nodiscard]] constexpr std::uint64_t area(const rect_t rect) noexcept {
      return span_width(rect) * span_height(rect);
    }

    [[nodiscard]] constexpr std::uint64_t interval_overlap(
      const std::int32_t left_a,
      const std::int32_t right_a,
      const std::int32_t left_b,
      const std::int32_t right_b
    ) noexcept {
      const auto left = std::max<std::int64_t>(left_a, left_b);
      const auto right = std::min<std::int64_t>(right_a, right_b);
      return right > left ? static_cast<std::uint64_t>(right - left) : 0u;
    }

    [[nodiscard]] constexpr bool covers_center(
      const rect_t outer,
      const rect_t inner
    ) noexcept {
      if (!outer.valid() || !inner.valid()) {
        return false;
      }
      const auto center_x_twice = static_cast<std::int64_t>(outer.left) + outer.right;
      const auto center_y_twice = static_cast<std::int64_t>(outer.top) + outer.bottom;
      return static_cast<std::int64_t>(inner.left) * 2 <= center_x_twice &&
             static_cast<std::int64_t>(inner.right) * 2 > center_x_twice &&
             static_cast<std::int64_t>(inner.top) * 2 <= center_y_twice &&
             static_cast<std::int64_t>(inner.bottom) * 2 > center_y_twice;
    }

    [[nodiscard]] constexpr bool observation_has_complete_geometry(
      const observation_t &observation
    ) noexcept {
      const bool content_pair_valid =
        (observation.content_window == 0) == !observation.content_screen_rect.valid();
      return carries_geometry(observation.status) && observation.window != 0 &&
             observation.process_id != 0 && observation.monitor != 0 &&
             content_pair_valid &&
             observation.client_screen_rect.valid() && observation.source_window() != 0 &&
             observation.source_screen_rect().valid() &&
             observation.frame_screen_rect.valid() &&
             contains(observation.frame_screen_rect, observation.client_screen_rect) &&
             contains(observation.client_screen_rect, observation.source_screen_rect()) &&
             observation.observed_at.time_since_epoch().count() != 0;
    }

    [[nodiscard]] constexpr bool snapshot_has_complete_geometry(
      const snapshot_t &snapshot
    ) noexcept {
      const bool content_pair_valid =
        (snapshot.content_window == 0) == !snapshot.content_screen_rect.valid();
      return carries_geometry(snapshot.status) && snapshot.generation != 0 &&
             snapshot.window != 0 && snapshot.process_id != 0 && snapshot.monitor != 0 &&
             content_pair_valid &&
             snapshot.client_screen_rect.valid() && snapshot.source_window() != 0 &&
             snapshot.source_screen_rect().valid() && snapshot.frame_screen_rect.valid() &&
             contains(snapshot.frame_screen_rect, snapshot.client_screen_rect) &&
             contains(snapshot.client_screen_rect, snapshot.source_screen_rect()) &&
             snapshot.observed_at.time_since_epoch().count() != 0 &&
             snapshot.geometry_valid_since.time_since_epoch().count() != 0;
    }

    [[nodiscard]] bool is_shell_class(const std::wstring_view name) noexcept {
      constexpr std::array<std::wstring_view, 4> shell_classes {
        L"Progman",
        L"WorkerW",
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
      };
      for (const auto candidate : shell_classes) {
        if (
          name.size() == candidate.size() &&
          _wcsnicmp(name.data(), candidate.data(), name.size()) == 0
        ) {
          return true;
        }
      }
      return false;
    }

    class dpi_scope_t {
    public:
      dpi_scope_t() noexcept {
        previous_ = SetThreadDpiAwarenessContext(
          DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        );
        active_ = previous_ != nullptr && AreDpiAwarenessContextsEqual(
                                               GetThreadDpiAwarenessContext(),
                                               DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
                                             );
      }

      ~dpi_scope_t() {
        if (previous_) {
          (void) SetThreadDpiAwarenessContext(previous_);
        }
      }

      dpi_scope_t(const dpi_scope_t &) = delete;
      dpi_scope_t &operator=(const dpi_scope_t &) = delete;

      [[nodiscard]] bool active() const noexcept {
        return active_;
      }

    private:
      DPI_AWARENESS_CONTEXT previous_ {};
      bool active_ {};
    };
  }  // namespace

  const char *status_name(const status_e status) noexcept {
    switch (status) {
      case status_e::ok:
        return "ok";
      case status_e::no_foreground:
        return "no-foreground";
      case status_e::shell_surface:
        return "shell-surface";
      case status_e::self_process:
        return "self-process";
      case status_e::invalid_window:
        return "invalid-window";
      case status_e::not_visible:
        return "not-visible";
      case status_e::minimized:
        return "minimized";
      case status_e::cloaked:
        return "cloaked";
      case status_e::excluded_style:
        return "excluded-style";
      case status_e::dpi_unavailable:
        return "dpi-unavailable";
      case status_e::geometry_unavailable:
        return "geometry-unavailable";
      case status_e::foreground_changed:
        return "foreground-changed";
      case status_e::interactive_move_size:
        return "interactive-move-size";
      case status_e::covered:
        return "covered";
      case status_e::outside_output:
        return "outside-output";
    }
    return "unknown";
  }

  namespace detail {
    content_selection_t select_content_source(
      const std::uintptr_t root_window,
      const std::uint32_t root_process_id,
      const rect_t root_client_screen_rect,
      const std::span<const child_window_observation_t> children,
      const bool enumeration_complete
    ) noexcept {
      const content_selection_t fallback {
        .window = root_window,
        .screen_rect = root_client_screen_rect,
      };
      if (
        root_window == 0 || root_process_id == 0 ||
        !root_client_screen_rect.valid() || !enumeration_complete
      ) {
        return fallback;
      }

      const auto is_structural_child = [&](const child_window_observation_t &child) {
        return child.query_succeeded && child.visible && child.window != 0 &&
               child.window != root_window && child.parent == root_window &&
               child.process_id == root_process_id && child.screen_rect.valid() &&
               contains(root_client_screen_rect, child.screen_rect);
      };

      const child_window_observation_t *winner = nullptr;
      std::uint64_t winner_area = 0u;
      bool largest_tied = false;
      for (const auto &child : children) {
        if (!is_structural_child(child) || !covers_center(root_client_screen_rect, child.screen_rect)) {
          continue;
        }
        const auto child_area = area(child.screen_rect);
        if (child_area > winner_area) {
          winner = &child;
          winner_area = child_area;
          largest_tied = false;
        } else if (child_area == winner_area && child_area != 0u) {
          largest_tied = true;
        }
      }

      const auto root_area = area(root_client_screen_rect);
      if (
        !winner || largest_tied || winner->screen_rect == root_client_screen_rect ||
        winner_area < (root_area / 2u + root_area % 2u)
      ) {
        return fallback;
      }

      std::uint64_t second_area = 0u;
      for (const auto &child : children) {
        if (&child == winner || !is_structural_child(child)) {
          continue;
        }
        second_area = std::max(second_area, area(child.screen_rect));
      }
      // The content pane must be at least twice the area of every sibling. This rejects split
      // views, docked side-by-side documents, and large opaque overlays without naming them.
      if (second_area > winner_area / 2u) {
        return fallback;
      }

      const auto candidate_width = span_width(winner->screen_rect);
      const auto candidate_height = span_height(winner->screen_rect);
      const auto minimum_chrome_area = root_area / 50u + (root_area % 50u != 0u);
      bool edge_sibling = false;
      for (const auto &sibling : children) {
        if (
          &sibling == winner || !is_structural_child(sibling) ||
          area(sibling.screen_rect) < minimum_chrome_area
        ) {
          continue;
        }
        const auto horizontal_overlap = interval_overlap(
          winner->screen_rect.left,
          winner->screen_rect.right,
          sibling.screen_rect.left,
          sibling.screen_rect.right
        );
        const auto vertical_overlap = interval_overlap(
          winner->screen_rect.top,
          winner->screen_rect.bottom,
          sibling.screen_rect.top,
          sibling.screen_rect.bottom
        );
        const bool horizontal_chrome =
          (sibling.screen_rect.bottom <= winner->screen_rect.top ||
           sibling.screen_rect.top >= winner->screen_rect.bottom) &&
          horizontal_overlap >= (candidate_width / 2u + candidate_width % 2u);
        const bool vertical_chrome =
          (sibling.screen_rect.right <= winner->screen_rect.left ||
           sibling.screen_rect.left >= winner->screen_rect.right) &&
          vertical_overlap >= (candidate_height / 2u + candidate_height % 2u);
        if (horizontal_chrome || vertical_chrome) {
          edge_sibling = true;
          break;
        }
      }
      if (!edge_sibling) {
        return fallback;
      }

      return {
        .window = winner->window,
        .screen_rect = winner->screen_rect,
        .child_selected = true,
      };
    }

    content_selection_t content_census_confirmation_t::update(
      const std::uintptr_t root_window,
      const std::uint32_t root_process_id,
      const rect_t root_client_screen_rect,
      const content_selection_t census_selection,
      const std::chrono::steady_clock::time_point observed_at
    ) noexcept {
      const content_selection_t fallback {
        .window = root_window,
        .screen_rect = root_client_screen_rect,
      };
      if (
        root_window == 0 || root_process_id == 0 ||
        !root_client_screen_rect.valid() || !census_selection.child_selected ||
        census_selection.window == 0 || census_selection.window == root_window ||
        !census_selection.screen_rect.valid() ||
        observed_at.time_since_epoch().count() == 0
      ) {
        reset();
        return fallback;
      }

      const key_t current {
        .root_window = root_window,
        .root_process_id = root_process_id,
        .root_client_screen_rect = root_client_screen_rect,
        .content_window = census_selection.window,
        .content_screen_rect = census_selection.screen_rect,
      };
      const bool fresh = observed_at >= observed_at_ &&
                         observed_at - observed_at_ <= std::chrono::milliseconds {250};
      const bool confirmed = provisional_ && fresh && *provisional_ == current;
      provisional_ = current;
      observed_at_ = observed_at;
      return confirmed ? census_selection : fallback;
    }

    void content_census_confirmation_t::reset() noexcept {
      provisional_.reset();
      observed_at_ = {};
    }

    std::uintptr_t select_picture_root(
      const top_level_observation_t &in_front,
      const top_level_observation_t &root_owner
    ) noexcept {
      const bool owner_shows_the_picture =
        in_front.query_succeeded && root_owner.query_succeeded &&
        root_owner.window != 0 && root_owner.window != in_front.window &&
        root_owner.process_id != 0 && root_owner.process_id == in_front.process_id &&
        root_owner.visible && !root_owner.minimized &&
        // A dialog not yet shown has changed nothing in the picture.
        (!in_front.visible || contains(root_owner.screen_rect, in_front.screen_rect));
      return owner_shows_the_picture ? root_owner.window : in_front.window;
    }

    observation_t classify(
      const raw_observation_t &raw,
      const std::chrono::steady_clock::time_point observed_at
    ) noexcept {
      const bool content_unspecified =
        raw.content_window == 0 && !raw.content_screen_rect.valid();
      const auto content_window = content_unspecified ? raw.window : raw.content_window;
      const auto content_screen_rect =
        content_unspecified ? raw.client_screen_rect : raw.content_screen_rect;
      const auto make_result = [&](const status_e status) {
        return observation_t {
          .status = status,
          .window = raw.window,
          .process_id = raw.process_id,
          .monitor = raw.monitor,
          .monitor_screen_rect = raw.monitor_screen_rect,
          .client_screen_rect = raw.client_screen_rect,
          .content_window = content_window,
          .content_screen_rect = content_screen_rect,
          .frame_screen_rect = raw.frame_screen_rect,
          .observed_at = observed_at,
          .owner_window = raw.owner_window,
        };
      };

      if (raw.window == 0) {
        return make_result(status_e::no_foreground);
      }
      if (!raw.dpi_aware) {
        return make_result(status_e::dpi_unavailable);
      }
      if (
        raw.window == raw.shell_window || raw.window == raw.desktop_window ||
        raw.shell_class
      ) {
        return make_result(status_e::shell_surface);
      }
      if (
        !raw.is_window || !raw.process_query_succeeded || raw.process_id == 0
      ) {
        return make_result(status_e::invalid_window);
      }
      if (raw.own_process_id != 0 && raw.process_id == raw.own_process_id) {
        return make_result(status_e::self_process);
      }
      if (!raw.visible) {
        return make_result(status_e::not_visible);
      }
      if (raw.minimized) {
        return make_result(status_e::minimized);
      }
      if (
        raw.gui_thread_query_succeeded && raw.gui_in_move_size &&
        (raw.move_size_root == 0 || raw.move_size_root == raw.window) &&
        raw.window_after == raw.window && raw.is_window_after &&
        raw.process_query_after_succeeded && raw.process_id_after == raw.process_id
      ) {
        return make_result(status_e::interactive_move_size);
      }
      if (!raw.class_query_succeeded || !raw.style_query_succeeded) {
        return make_result(status_e::invalid_window);
      }
      if (!raw.cloak_query_succeeded) {
        return make_result(status_e::geometry_unavailable);
      }
      if (raw.cloaked) {
        return make_result(status_e::cloaked);
      }
      constexpr std::uint64_t always_excluded_styles =
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
      if ((raw.extended_style & always_excluded_styles) != 0) {
        return make_result(status_e::excluded_style);
      }
      if ((raw.extended_style & WS_EX_LAYERED) != 0) {
        constexpr std::uint32_t known_layered_flags = LWA_ALPHA | LWA_COLORKEY;
        const bool proven_uniformly_opaque =
          raw.layered_attributes_succeeded &&
          raw.layered_flags == LWA_ALPHA &&
          raw.layered_alpha == 255u &&
          (raw.layered_flags & ~known_layered_flags) == 0u;
        if (!proven_uniformly_opaque) {
          // GetLayeredWindowAttributes fails for UpdateLayeredWindow/per-pixel-alpha surfaces.
          // Admit only the strictly stronger proof of uniform alpha 255 with no color key.
          return make_result(status_e::excluded_style);
        }
      }
      if (
        !raw.client_rect_succeeded || !raw.frame_rect_succeeded || raw.monitor == 0 ||
        !raw.client_screen_rect.valid() || !raw.frame_screen_rect.valid() ||
        content_window == 0 || !content_screen_rect.valid() ||
        !contains(raw.frame_screen_rect, raw.client_screen_rect) ||
        !contains(raw.client_screen_rect, content_screen_rect)
      ) {
        return make_result(status_e::geometry_unavailable);
      }
      if (
        raw.window_after == 0 || raw.window_after != raw.window ||
        !raw.is_window_after || !raw.process_query_after_succeeded ||
        raw.process_id_after == 0 || raw.process_id_after != raw.process_id
      ) {
        return make_result(status_e::foreground_changed);
      }
      return make_result(status_e::ok);
    }

    bool post_copy_revalidation_allowed(const snapshot_t &expected) noexcept {
      return snapshot_has_complete_geometry(expected) &&
             expected.source_window() == expected.window &&
             expected.source_screen_rect() == expected.client_screen_rect;
    }

    bool post_copy_revalidation_matches(
      const snapshot_t &expected,
      const observation_t &observed
    ) noexcept {
      return post_copy_revalidation_allowed(expected) &&
             observation_has_complete_geometry(observed) &&
             expected.status == status_e::ok && observed.status == status_e::ok &&
             observed.source_window() == observed.window &&
             observed.observed_at >= expected.observed_at &&
             observed.window == expected.window &&
             observed.process_id == expected.process_id &&
             observed.monitor == expected.monitor &&
             observed.monitor_screen_rect == expected.monitor_screen_rect &&
             observed.client_screen_rect == expected.client_screen_rect &&
             observed.source_window() == expected.source_window() &&
             observed.source_screen_rect() == expected.source_screen_rect() &&
             observed.frame_screen_rect == expected.frame_screen_rect;
    }
  }  // namespace detail

  namespace {
    struct foreground_root_t {
      HWND window {};  ///< The root that is sampled.
      HWND owner {};  ///< The root owner of the top-level window in front, when another window.
    };

    /**
     * The top-level root of a foreground window. With `picture_root`, its root owner takes its
     * place while detail::select_picture_root finds the window in front to be the owner's dialog.
     * Only USER32 queries that send no window message are made, under the caller's DPI scope.
     */
    foreground_root_t resolve_foreground_root(const HWND foreground, const bool picture_root) noexcept {
      const HWND in_front = foreground ? GetAncestor(foreground, GA_ROOT) : nullptr;
      if (!in_front || !picture_root) {
        return {.window = in_front};
      }
      const HWND owner = GetAncestor(in_front, GA_ROOTOWNER);
      if (!owner || owner == in_front) {
        return {.window = in_front};
      }
      const auto observe = [](const HWND window, const bool client) noexcept {
        detail::top_level_observation_t result;
        result.window = reinterpret_cast<std::uintptr_t>(window);
        DWORD process_id = 0;
        const bool identified = IsWindow(window) != FALSE &&
                                GetWindowThreadProcessId(window, &process_id) != 0 && process_id != 0;
        result.process_id = process_id;
        result.visible = IsWindowVisible(window) != FALSE;
        result.minimized = IsIconic(window) != FALSE;
        RECT rect {};
        bool measured = false;
        if (!client) {
          measured = GetWindowRect(window, &rect) != FALSE;
        } else if (GetClientRect(window, &rect) != FALSE) {
          SetLastError(ERROR_SUCCESS);
          measured = MapWindowPoints(window, nullptr, reinterpret_cast<POINT *>(&rect), 2) != 0 ||
                     GetLastError() == ERROR_SUCCESS;
        }
        if (measured) {
          result.screen_rect = {rect.left, rect.top, rect.right, rect.bottom};
        }
        result.query_succeeded = identified && measured;
        return result;
      };
      const auto selected = detail::select_picture_root(observe(in_front, false), observe(owner, true));
      return {.window = reinterpret_cast<HWND>(selected), .owner = owner};
    }
  }  // namespace

  static observation_t sample_impl(const snapshot_t *expected, const bool picture_root, const HWND retained = nullptr) noexcept {
    const auto observed_at = std::chrono::steady_clock::now();
    if (expected && !detail::post_copy_revalidation_allowed(*expected)) {
      return {.status = status_e::foreground_changed, .observed_at = observed_at};
    }
    dpi_scope_t dpi_scope;
    if (!dpi_scope.active()) {
      return {.status = status_e::dpi_unavailable, .observed_at = observed_at};
    }

    detail::raw_observation_t raw;
    raw.dpi_aware = true;
    const HWND foreground = retained ? retained : GetForegroundWindow();
    if (!foreground) {
      return detail::classify(raw, observed_at);
    }
    const auto root = resolve_foreground_root(foreground, picture_root && !retained);
    const HWND window = root.window;
    if (!window) {
      raw.window = reinterpret_cast<std::uintptr_t>(foreground);
      return detail::classify(raw, observed_at);
    }

    raw.window = reinterpret_cast<std::uintptr_t>(window);
    raw.owner_window = reinterpret_cast<std::uintptr_t>(root.owner);
    raw.shell_window = reinterpret_cast<std::uintptr_t>(GetShellWindow());
    raw.desktop_window = reinterpret_cast<std::uintptr_t>(GetDesktopWindow());
    raw.is_window = IsWindow(window) != FALSE;
    raw.visible = IsWindowVisible(window) != FALSE;
    raw.minimized = IsIconic(window) != FALSE;

    DWORD process_id = 0;
    const DWORD gui_thread_id = GetWindowThreadProcessId(window, &process_id);
    raw.process_query_succeeded = gui_thread_id != 0 && process_id != 0;
    raw.process_id = process_id;
    raw.own_process_id = GetCurrentProcessId();

    GUITHREADINFO gui_info {};
    gui_info.cbSize = sizeof(gui_info);
    raw.gui_thread_query_succeeded =
      gui_thread_id != 0 && GetGUIThreadInfo(gui_thread_id, &gui_info) != FALSE;
    raw.gui_in_move_size =
      raw.gui_thread_query_succeeded && (gui_info.flags & GUI_INMOVESIZE) != 0;
    if (raw.gui_in_move_size && gui_info.hwndMoveSize) {
      const HWND move_size_root = GetAncestor(gui_info.hwndMoveSize, GA_ROOT);
      raw.move_size_root = reinterpret_cast<std::uintptr_t>(move_size_root);
    }
    const auto recheck_foreground = [&]() {
      // The same root rule as above: a dialog still in front of its owner is no change.
      const HWND window_after = retained ? GetAncestor(retained, GA_ROOT) :
                                          resolve_foreground_root(GetForegroundWindow(), picture_root).window;
      raw.window_after = reinterpret_cast<std::uintptr_t>(window_after);
      raw.is_window_after = window_after && IsWindow(window_after) != FALSE;
      DWORD process_id_after = 0;
      raw.process_query_after_succeeded =
        window_after && GetWindowThreadProcessId(window_after, &process_id_after) != 0 &&
        process_id_after != 0;
      raw.process_id_after = process_id_after;
    };
    if (
      raw.gui_in_move_size &&
      (raw.move_size_root == 0 || raw.move_size_root == raw.window)
    ) {
      // The advisory is enough to withdraw ROI authority and use full-source depth. Avoid DWM
      // bounds and client mapping while USER32's modal loop is active; these synchronous calls
      // otherwise contend with the compositor path that is trying to move the window.
      recheck_foreground();
      return detail::classify(raw, std::chrono::steady_clock::now());
    }

    std::array<wchar_t, 256> class_name {};
    const int class_length = GetClassNameW(
      window,
      class_name.data(),
      static_cast<int>(class_name.size())
    );
    raw.class_query_succeeded = class_length > 0 &&
                                class_length < static_cast<int>(class_name.size());
    if (raw.class_query_succeeded) {
      raw.shell_class = is_shell_class(
        std::wstring_view(class_name.data(), static_cast<std::size_t>(class_length))
      );
    }

    SetLastError(ERROR_SUCCESS);
    const LONG_PTR extended_style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    raw.style_query_succeeded =
      extended_style != 0 || GetLastError() == ERROR_SUCCESS;
    raw.extended_style = static_cast<std::uint64_t>(extended_style);
    if (raw.style_query_succeeded && (extended_style & WS_EX_LAYERED) != 0) {
      COLORREF color_key = 0;
      BYTE alpha = 0;
      DWORD flags = 0;
      raw.layered_attributes_succeeded =
        GetLayeredWindowAttributes(window, &color_key, &alpha, &flags) != FALSE;
      raw.layered_alpha = alpha;
      raw.layered_flags = flags;
    }

    DWORD cloaked = 0;
    raw.cloak_query_succeeded = SUCCEEDED(DwmGetWindowAttribute(
      window,
      DWMWA_CLOAKED,
      &cloaked,
      sizeof(cloaked)
    ));
    raw.cloaked = cloaked != 0;

    RECT client {};
    raw.client_rect_succeeded = GetClientRect(window, &client) != FALSE;
    if (raw.client_rect_succeeded) {
      SetLastError(ERROR_SUCCESS);
      raw.client_rect_succeeded =
        MapWindowPoints(
          window,
          nullptr,
          reinterpret_cast<POINT *>(&client),
          2
        ) != 0 ||
        GetLastError() == ERROR_SUCCESS;
      if (raw.client_rect_succeeded) {
        raw.client_screen_rect = {client.left, client.top, client.right, client.bottom};
      }
    }

    RECT frame {};
    raw.frame_rect_succeeded = SUCCEEDED(DwmGetWindowAttribute(
      window,
      DWMWA_EXTENDED_FRAME_BOUNDS,
      &frame,
      sizeof(frame)
    ));
    if (raw.frame_rect_succeeded) {
      raw.frame_screen_rect = {frame.left, frame.top, frame.right, frame.bottom};
    }

    if (raw.client_screen_rect.valid()) {
      const HMONITOR monitor = MonitorFromRect(
        &client,
        MONITOR_DEFAULTTONULL
      );
      raw.monitor = reinterpret_cast<std::uintptr_t>(monitor);
      MONITORINFO monitor_info {};
      monitor_info.cbSize = sizeof(monitor_info);
      if (monitor && GetMonitorInfoW(monitor, &monitor_info) != FALSE) {
        raw.monitor_screen_rect = {
          monitor_info.rcMonitor.left,
          monitor_info.rcMonitor.top,
          monitor_info.rcMonitor.right,
          monitor_info.rcMonitor.bottom,
        };
      }
    }

    raw.content_window = raw.window;
    raw.content_screen_rect = raw.client_screen_rect;
    struct negative_content_census_cache_t {
      std::uintptr_t window {};
      std::uint32_t process_id {};
      rect_t client_screen_rect {};
      std::chrono::steady_clock::time_point retry_at {};
    };
    // A covered browser, retained player and active fallback can all be
    // sampled in one pass. Each needs its own consecutive child confirmations.
    struct census_state_t {
      std::uintptr_t root {};
      negative_content_census_cache_t negative;
      detail::content_census_confirmation_t confirmation;
    };
    static thread_local std::array<census_state_t, 3> states;
    auto state = std::find_if(states.begin(), states.end(), [&](const auto &entry) { return entry.root == raw.window; });
    if (state == states.end()) {
      state = states.end() - 1;
      *state = {};
      state->root = raw.window;
    }
    std::rotate(states.begin(), state, state + 1);
    auto &negative_content_census_cache = states.front().negative;
    auto &content_census_confirmation = states.front().confirmation;
    if (expected) {
      // A post-copy guard must validate the authority that admitted this exact frame, not discover
      // a different content child after the pixels have already been retained. Only whole-client
      // authority reaches this branch; structural-child authority uses sample() so its complete
      // direct-child census and sibling-uniqueness proof are repeated.
      recheck_foreground();
      auto observation = detail::classify(raw, std::chrono::steady_clock::now());
      if (
        observation.status == status_e::ok &&
        !detail::post_copy_revalidation_matches(*expected, observation)
      ) {
        observation.status = status_e::foreground_changed;
      }
      if (observation.status != status_e::ok) {
        content_census_confirmation.reset();
      }
      return observation;
    }

    const auto content_census_at = std::chrono::steady_clock::now();
    const auto retain_negative_content_census = [&]() noexcept {
      content_census_confirmation.reset();
      negative_content_census_cache = {
        .window = raw.window,
        .process_id = raw.process_id,
        .client_screen_rect = raw.client_screen_rect,
        .retry_at = content_census_at + std::chrono::milliseconds {100},
      };
    };
    const bool negative_census_retained =
      negative_content_census_cache.window == raw.window &&
      negative_content_census_cache.process_id == raw.process_id &&
      negative_content_census_cache.client_screen_rect == raw.client_screen_rect &&
      content_census_at < negative_content_census_cache.retry_at;
    if (
      raw.is_window && raw.visible && !raw.minimized &&
      raw.process_query_succeeded && raw.client_rect_succeeded &&
      raw.client_screen_rect.valid() && !negative_census_retained
    ) {
      constexpr std::size_t maximum_direct_children = 32u;
      struct direct_child_census_t {
        std::array<detail::child_window_observation_t, maximum_direct_children> children {};
        std::size_t count {};
        bool complete {true};
      };
      const auto census_direct_children = [&]() {
        direct_child_census_t census;
        HWND child = GetWindow(window, GW_CHILD);
        while (child) {
          if (census.count == census.children.size() || GetParent(child) != window) {
            census.complete = false;
            break;
          }

          auto &result = census.children[census.count++];
          result.window = reinterpret_cast<std::uintptr_t>(child);
          result.parent = reinterpret_cast<std::uintptr_t>(window);
          DWORD child_process_id = 0;
          const DWORD child_thread_id = GetWindowThreadProcessId(child, &child_process_id);
          result.process_id = child_process_id;
          result.visible = IsWindowVisible(child) != FALSE;
          result.query_succeeded =
            IsWindow(child) != FALSE && child_thread_id != 0 && child_process_id != 0;
          if (!result.query_succeeded) {
            census.complete = false;
            break;
          }
          if (result.visible && child_process_id == process_id) {
            RECT child_rect {};
            if (GetWindowRect(child, &child_rect) == FALSE) {
              census.complete = false;
              break;
            }
            result.screen_rect = {
              child_rect.left,
              child_rect.top,
              child_rect.right,
              child_rect.bottom,
            };
          }
          child = GetWindow(child, GW_HWNDNEXT);
        }
        return census;
      };
      const auto select_from_census = [&](const direct_child_census_t &census) {
        return detail::select_content_source(
          raw.window,
          raw.process_id,
          raw.client_screen_rect,
          std::span<const detail::child_window_observation_t>(
            census.children.data(),
            census.count
          ),
          census.complete
        );
      };

      const auto census = census_direct_children();
      const auto census_selection = select_from_census(census);
      const auto selection = content_census_confirmation.update(
        raw.window,
        raw.process_id,
        raw.client_screen_rect,
        census_selection,
        content_census_at
      );
      if (census_selection.child_selected) {
        // Carry the provisional winner to the next sample instead of repeating the complete
        // synchronous census in this one. A published selection is still backed by two
        // consecutive complete censuses and the final exact HWND/geometry check below.
        negative_content_census_cache = {};
      } else {
        // A negative result can only delay an optimization, never authorize a guessed child.
        // Back it off briefly so HWND-heavy applications do not pay a full census every frame.
        retain_negative_content_census();
      }

      if (selection.child_selected) {
        const HWND content_window = reinterpret_cast<HWND>(selection.window);
        DWORD content_process_id = 0;
        RECT content_rect {};
        const bool selection_still_valid =
          IsWindow(content_window) != FALSE &&
          IsWindowVisible(content_window) != FALSE &&
          GetParent(content_window) == window &&
          GetWindowThreadProcessId(content_window, &content_process_id) != 0 &&
          content_process_id == process_id &&
          GetWindowRect(content_window, &content_rect) != FALSE &&
          rect_t {
            content_rect.left,
            content_rect.top,
            content_rect.right,
            content_rect.bottom,
          } == selection.screen_rect;
        if (selection_still_valid) {
          raw.content_window = selection.window;
          raw.content_screen_rect = selection.screen_rect;
        } else {
          retain_negative_content_census();
        }
      }
    }

    recheck_foreground();
    auto observation = detail::classify(raw, std::chrono::steady_clock::now());
    if (observation.status != status_e::ok) {
      content_census_confirmation.reset();
    }
    return observation;
  }

  observation_t sample() noexcept {
    return sample_impl(nullptr, false);
  }

  picture_sample_t detail::check_picture(
    observation_t candidate, const picture_target_t target, const rect_t output, const std::uintptr_t included_dialog
  ) noexcept {
    if (candidate.status != status_e::ok) {
      return {candidate};
    }
    if (candidate.window != target.window || candidate.process_id != target.process_id) {
      candidate.status = status_e::foreground_changed;
      return {candidate};
    }
    const auto window = reinterpret_cast<HWND>(candidate.window);
    // Use the video bounds for both checks. A hover control must not
    // invalidate the surrounding client's continuity either.
    const auto &video = target.video;
    const auto uncovered = [window, included_dialog, video](const rect_t rect) {
      return rect.valid() && picture_visibility::uncovered(
        window, {rect.left, rect.top, rect.right, rect.bottom}, reinterpret_cast<HWND>(included_dialog),
        {video.left, video.top, video.right, video.bottom});
    };
    const auto client = visible_on_output(candidate.client_screen_rect, output);
    const auto source = visible_on_output(candidate.source_screen_rect(), output);
    const bool source_clear = client.valid() && uncovered(source);
    if (target.video.valid()) {
      // A spanning browser can still have an on-output video. Allow the
      // helper's one physical pixel of endpoint rounding at the client edge.
      const auto &bounds = candidate.client_screen_rect;
      const bool inside = video.left >= bounds.left - 1LL && video.top >= bounds.top - 1LL &&
                          video.right <= bounds.right + 1LL && video.bottom <= bounds.bottom + 1LL;
      if (!inside || !contains(output, video) ||
          (!(source_clear && contains(source, video)) && !uncovered(video))) {
        candidate.status = status_e::covered;
      }
      return {candidate, !source_clear};
    }
    if (!client.valid() || !source.valid()) {
      candidate.status = status_e::outside_output;
      return {candidate};
    }
    if (!source_clear) {
      candidate.status = status_e::covered;
      return {candidate, false, target};
    }
    return {candidate};
  }

  picture_sample_t sample_picture_root(
    const picture_target_t preferred,
    const rect_t output,
    const snapshot_t *after_copy,
    const picture_target_t native_fallback
  ) noexcept {
    // A child must win a fresh census even after the private copy.
    const auto *expected = after_copy && detail::post_copy_revalidation_allowed(*after_copy) ? after_copy : nullptr;
    dpi_scope_t dpi_scope;
    if (!dpi_scope.active()) {
      return {{.status = status_e::dpi_unavailable, .observed_at = std::chrono::steady_clock::now()}};
    }
    const auto foreground = GetForegroundWindow();
    const auto active = resolve_foreground_root(foreground, true);
    // Exempt only the proven dialog itself. Other windows can still cover it.
    const auto dialog = [&](const HWND root) -> std::uintptr_t {
      return active.window == root && active.owner == root ? reinterpret_cast<std::uintptr_t>(foreground) : 0;
    };
    picture_target_t obscured;
    for (const auto &target : {preferred, native_fallback}) {
      const auto window = reinterpret_cast<HWND>(target.window);
      if (!window || !target.process_id || !output.valid()) {
        continue;
      }
      const auto included = target.video.valid() ? 0u : dialog(window);
      auto picture = detail::check_picture(sample_impl(expected, true, included ? nullptr : window), target, output, included);
      picture.root.observed_at = std::chrono::steady_clock::now();
      // Never replace the owner of an in-flight copy with the covering window.
      if (picture.root.status == status_e::ok || after_copy ||
          (active.window == window && (!native_fallback.window || native_fallback.window == target.window ||
                                       picture.root.status == status_e::interactive_move_size))) {
        return picture;
      }
      obscured = picture.obscured;
    }

    auto current = sample_impl(expected, true);
    // Initial discovery and ordinary fallback can only select the active
    // application. A topmost popup can obscure even a focused application.
    // Discovery and the post-copy check must agree when the active window
    // is on another monitor. Admitting it here and rejecting it after every
    // copy would invalidate the depth of an unchanged desktop on every poll.
    if (current.status == status_e::ok) {
      current = detail::check_picture(current, {current.window, current.process_id}, output,
                                      dialog(reinterpret_cast<HWND>(current.window))).root;
      current.observed_at = std::chrono::steady_clock::now();
    }
    return {current, false, obscured};
  }

  std::optional<std::wstring> process_image_path(const std::uint32_t process_id) noexcept {
    if (process_id == 0u) {
      return std::nullopt;
    }
    try {
      const std::unique_ptr<void, decltype(&CloseHandle)> process(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id), CloseHandle
      );
      if (!process) {
        return std::nullopt;
      }

      std::array<wchar_t, MAX_PATH> image;
      DWORD length = static_cast<DWORD>(image.size());
      if (QueryFullProcessImageNameW(process.get(), 0u, image.data(), &length)) {
        if (length == 0u || length >= image.size()) {
          return std::nullopt;
        }
        return std::wstring {image.data(), length};
      }
      if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return std::nullopt;
      }

      // Long paths retain the previous bound and are retried on the same process handle.
      std::wstring long_image(32768u, L'\0');
      length = static_cast<DWORD>(long_image.size());
      if (!QueryFullProcessImageNameW(process.get(), 0u, long_image.data(), &length) ||
          length == 0u || length >= long_image.size()) {
        return std::nullopt;
      }
      long_image.resize(length);
      return long_image;
    } catch (...) {
      return std::nullopt;
    }
  }

  bool interactive_move_size_active() noexcept {
    const HWND foreground = GetForegroundWindow();
    const HWND window = foreground ? GetAncestor(foreground, GA_ROOT) : nullptr;
    if (!window || IsWindow(window) == FALSE || IsWindowVisible(window) == FALSE ||
        IsIconic(window) != FALSE) {
      return false;
    }

    DWORD process_id = 0;
    const DWORD gui_thread_id = GetWindowThreadProcessId(window, &process_id);
    if (gui_thread_id == 0 || process_id == 0 || process_id == GetCurrentProcessId()) {
      return false;
    }

    GUITHREADINFO gui_info {};
    gui_info.cbSize = sizeof(gui_info);
    if (GetGUIThreadInfo(gui_thread_id, &gui_info) == FALSE ||
        (gui_info.flags & GUI_INMOVESIZE) == 0) {
      return false;
    }
    if (gui_info.hwndMoveSize) {
      const HWND move_size_root = GetAncestor(gui_info.hwndMoveSize, GA_ROOT);
      if (!move_size_root || move_size_root != window) {
        return false;
      }
    }

    // Recheck identity after querying the target GUI thread. This mirrors the full observer's
    // narrow race closure without performing any synchronous DWM geometry calls.
    const HWND foreground_after = GetForegroundWindow();
    const HWND window_after = foreground_after ? GetAncestor(foreground_after, GA_ROOT) : nullptr;
    DWORD process_id_after = 0;
    const DWORD gui_thread_id_after =
      window_after ? GetWindowThreadProcessId(window_after, &process_id_after) : 0;
    return window_after == window && IsWindow(window_after) != FALSE &&
           gui_thread_id_after == gui_thread_id && process_id_after == process_id;
  }

  snapshot_t continuity_tracker_t::update(const observation_t &observation) noexcept {
    if (!observation_has_complete_geometry(observation)) {
      key_.reset();
      geometry_valid_since_ = {};
      return {
        .status = observation.status,
        .window = observation.status == status_e::interactive_move_size ? observation.window : 0u,
        .process_id = observation.status == status_e::interactive_move_size ? observation.process_id : 0u,
        .observed_at = observation.observed_at,
      };
    }

    const key_t next_key {
      .status = observation.status,
      .window = observation.window,
      .process_id = observation.process_id,
      .monitor = observation.monitor,
      .monitor_screen_rect = observation.monitor_screen_rect,
      .client_screen_rect = observation.client_screen_rect,
      .content_window = observation.source_window(),
      .content_screen_rect = observation.source_screen_rect(),
      .frame_screen_rect = observation.frame_screen_rect,
    };
    if (
      !key_ || *key_ != next_key ||
      observation.observed_at < geometry_valid_since_
    ) {
      key_ = next_key;
      geometry_valid_since_ = observation.observed_at;
      if (++generation_ == 0) {
        ++generation_;
      }
    }

    return {
      .status = observation.status,
      .generation = generation_,
      .window = observation.window,
      .process_id = observation.process_id,
      .monitor = observation.monitor,
      .monitor_screen_rect = observation.monitor_screen_rect,
      .client_screen_rect = observation.client_screen_rect,
      .content_window = observation.source_window(),
      .content_screen_rect = observation.source_screen_rect(),
      .frame_screen_rect = observation.frame_screen_rect,
      .observed_at = observation.observed_at,
      .geometry_valid_since = geometry_valid_since_,
      .owner_window = observation.owner_window,
    };
  }

  void continuity_tracker_t::reset() noexcept {
    key_.reset();
    geometry_valid_since_ = {};
  }

  bool usable_for_content(
    const snapshot_t &snapshot,
    const std::optional<std::chrono::steady_clock::time_point> &content_timestamp,
    const std::chrono::steady_clock::time_point capture_now,
    const std::chrono::milliseconds maximum_age
  ) noexcept {
    return snapshot_has_complete_geometry(snapshot) && content_timestamp &&
           maximum_age.count() >= 0 && capture_now >= snapshot.observed_at &&
           capture_now - snapshot.observed_at <= maximum_age &&
           *content_timestamp >= snapshot.geometry_valid_since &&
           *content_timestamp <= capture_now;
  }

  bool requires_full_source_causal_fallback(
    const snapshot_t &previous_snapshot,
    const snapshot_t &current_snapshot,
    const std::optional<std::chrono::steady_clock::time_point> &content_timestamp
  ) noexcept {
    const auto extent = [](const rect_t rect) {
      return std::pair {
        static_cast<std::int64_t>(rect.right) - rect.left,
        static_cast<std::int64_t>(rect.bottom) - rect.top,
      };
    };
    return snapshot_has_complete_geometry(previous_snapshot) &&
           snapshot_has_complete_geometry(current_snapshot) &&
           previous_snapshot.window == current_snapshot.window &&
           previous_snapshot.process_id == current_snapshot.process_id &&
           previous_snapshot.monitor == current_snapshot.monitor &&
           previous_snapshot.source_window() == current_snapshot.source_window() &&
           extent(previous_snapshot.source_screen_rect()) ==
             extent(current_snapshot.source_screen_rect()) &&
           content_timestamp &&
           *content_timestamp < current_snapshot.geometry_valid_since;
  }

  const char *mapping_status_name(const mapping_status_e status) noexcept {
    switch (status) {
      case mapping_status_e::ok:
        return "ok";
      case mapping_status_e::invalid_observation:
        return "invalid-observation";
      case mapping_status_e::invalid_capture_target:
        return "invalid-capture-target";
      case mapping_status_e::unsupported_orientation:
        return "unsupported-orientation";
      case mapping_status_e::monitor_mismatch:
        return "monitor-mismatch";
      case mapping_status_e::outside_capture:
        return "outside-capture";
      case mapping_status_e::partially_outside_capture:
        return "partially-outside-capture";
    }
    return "unknown";
  }

  rect_t visible_on_output(const rect_t rect, const rect_t bounds) noexcept {
    const rect_t visible {
      std::max(rect.left, bounds.left),
      std::max(rect.top, bounds.top),
      std::min(rect.right, bounds.right),
      std::min(rect.bottom, bounds.bottom),
    };
    if (!rect.valid() || !bounds.valid() || !visible.valid()) {
      return {};
    }
    const auto hidden_width = span_width(rect) - span_width(visible);
    const auto hidden_height = span_height(rect) - span_height(visible);
    return hidden_width * 50u <= span_width(rect) && hidden_height * 50u <= span_height(rect) ?
             visible :
             rect_t {};
  }

  mapping_result_t map_to_capture(
    const snapshot_t &snapshot,
    const capture_target_t &target
  ) noexcept {
    if (!snapshot_has_complete_geometry(snapshot)) {
      return {.status = mapping_status_e::invalid_observation};
    }
    const auto target_width = static_cast<std::int64_t>(target.screen_rect.right) -
                              target.screen_rect.left;
    const auto target_height = static_cast<std::int64_t>(target.screen_rect.bottom) -
                               target.screen_rect.top;
    if (
      !target.screen_rect.valid() || target.width == 0 || target.height == 0 ||
      target.monitor == 0 || target.width > std::numeric_limits<std::int32_t>::max() ||
      target.height > std::numeric_limits<std::int32_t>::max() ||
      target_width != target.width || target_height != target.height
    ) {
      return {.status = mapping_status_e::invalid_capture_target};
    }
    if (!target.identity_orientation) {
      return {.status = mapping_status_e::unsupported_orientation};
    }
    // Keep target validation above the monitor check: browser subtitle admission can use this
    // specific failure to continue with independent semantic-video mapping on a spanning root.
    // HMONITOR values may differ for duplicated outputs. Exact monitor bounds equal to the
    // selected output's raw DesktopCoordinates prove that both handles use the same physical
    // coordinate domain; all partial/spanning checks below still apply unchanged.
    const bool equivalent_cloned_monitor =
      snapshot.monitor_screen_rect.valid() &&
      snapshot.monitor_screen_rect == target.screen_rect;
    if (snapshot.monitor != target.monitor && !equivalent_cloned_monitor) {
      return {.status = mapping_status_e::monitor_mismatch};
    }
    // The root client remains the foreground authority even when a child content pane narrows
    // analysis: a spanning root, or one hidden beyond the small overhang visible_on_output
    // allows, must not gain ROI authority merely because one descendant happens to fit.
    if (!visible_on_output(snapshot.client_screen_rect, target.screen_rect).valid()) {
      return {
        .status = intersects(target.screen_rect, snapshot.client_screen_rect) ?
                    mapping_status_e::partially_outside_capture :
                    mapping_status_e::outside_capture,
      };
    }

    // What is analysed is the part of the selected source that is on the output. The snapshot
    // keeps the complete rectangles, which remain the identity and continuity evidence.
    const auto source_screen_rect = visible_on_output(snapshot.source_screen_rect(), target.screen_rect);
    if (!source_screen_rect.valid()) {
      return {.status = mapping_status_e::partially_outside_capture};
    }

    const rect_t capture_pixels {
      source_screen_rect.left - target.screen_rect.left,
      source_screen_rect.top - target.screen_rect.top,
      source_screen_rect.right - target.screen_rect.left,
      source_screen_rect.bottom - target.screen_rect.top,
    };
    const bool full_capture = source_screen_rect == target.screen_rect;
    return {
      .status = mapping_status_e::ok,
      .route = full_capture ? route_e::full_capture : route_e::roi,
      .capture_pixels = capture_pixels,
    };
  }
}  // namespace platf::foreground_window
