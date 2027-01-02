/**
 * @file tools/video_dom_probe/main.cpp
 * @brief Out-of-process Chromium extension and IAccessible2 video geometry helper.
 */

#define WIN32_LEAN_AND_MEAN

#include "tools/video_dom_probe/ia2_minimal.h"
#include "tools/video_dom_probe/probe_logic.h"
#include "tools/video_dom_probe/extension_receiver.h"
#include "src/platform/windows/picture_visibility.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <dwmapi.h>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <oleacc.h>
#include <optional>
#include <servprov.h>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <windows.h>

namespace {
  using namespace std::chrono_literals;
  namespace probe = video_dom_probe;

  constexpr std::size_t maximum_nodes = 20000;
  constexpr std::size_t maximum_depth = 128;
  constexpr LONG maximum_children_per_node = 10000;
  constexpr auto maximum_scan_work_time = 15s;
  constexpr auto scan_service_interval = 100ms;
  constexpr auto machine_heartbeat_interval = 1s;
  // How long a selection dropped for a foreground or geometry change is kept to be staged again.
  constexpr auto remembered_selection_lifetime = 10min;
  constexpr std::size_t maximum_remembered_selections = 4;
  constexpr unsigned maximum_cold_warmup_scans = 3;
  constexpr LONG coordinate_rounding_tolerance = 1;

  std::atomic_bool keep_running {true};
  std::atomic_uint64_t foreground_change_generation {1};
  std::atomic_uint64_t object_change_generation {1};
  std::atomic_uintptr_t monitored_window_value {};
  probe::extension::receiver_t extension;

  void pump_messages();

  template<typename T>
  class com_ptr_t {
  public:
    com_ptr_t() = default;

    explicit com_ptr_t(T *value):
        value_(value) {}

    ~com_ptr_t() {
      reset();
    }

    com_ptr_t(const com_ptr_t &) = delete;
    com_ptr_t &operator=(const com_ptr_t &) = delete;

    com_ptr_t(com_ptr_t &&other) noexcept:
        value_(std::exchange(other.value_, nullptr)) {}

    com_ptr_t &operator=(com_ptr_t &&other) noexcept {
      if (this != &other) {
        reset(std::exchange(other.value_, nullptr));
      }
      return *this;
    }

    [[nodiscard]] T *get() const noexcept {
      return value_;
    }

    [[nodiscard]] T *operator->() const noexcept {
      return value_;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
      return value_ != nullptr;
    }

    void reset(T *value = nullptr) noexcept {
      if (value_) {
        value_->Release();
      }
      value_ = value;
    }

  private:
    T *value_ {};
  };

  template<typename T>
  [[nodiscard]] com_ptr_t<T> retain_com(T *value) noexcept {
    if (value) {
      value->AddRef();
    }
    return com_ptr_t<T> {value};
  }

  class bstr_t {
  public:
    bstr_t() = default;

    ~bstr_t() {
      if (value_) {
        SysFreeString(value_);
      }
    }

    bstr_t(const bstr_t &) = delete;
    bstr_t &operator=(const bstr_t &) = delete;

    [[nodiscard]] BSTR *put() noexcept {
      return &value_;
    }

    [[nodiscard]] BSTR get() const noexcept {
      return value_;
    }

  private:
    BSTR value_ {};
  };

  struct observed_candidate_t {
    probe::video_candidate_t geometry;
    probe::video_path_t path;
    DWORD state {};
    LONG document_unique_id {};
    probe::rect_t document_rect {};
    com_ptr_t<IAccessible> accessible;
    com_ptr_t<IAccessible> document_accessible;
  };

  enum class scan_status_e {
    ok,
    no_foreground_window,
    unsupported_foreground,
    unavailable_window,
    accessibility_unavailable,
    warming_up,
    traversal_incomplete,
    foreground_changed,
  };

  struct scan_result_t {
    scan_status_e status {scan_status_e::no_foreground_window};
    HWND window {};
    DWORD process_id {};
    std::wstring process_name;
    probe::rect_t client_rect {};
    bool client_fills_monitor {};
    std::size_t visited_nodes {};
    std::size_t small_leaves {};
    unsigned document_retries {};
    std::size_t ia2_nodes {};
    std::vector<LONG> document_ids;
    std::size_t tagged_nodes {};
    std::size_t errors {};
    // For --trace: the source line of each failed step, and why the walk stopped early.
    std::map<int, std::size_t> error_lines;
    std::vector<std::string> error_notes;
    std::size_t vanished_nodes {};
    const char *stopped = "";
    bool settle_used {};
    bool provider_failure {};
    bool extended_properties_ready {};
    std::chrono::microseconds elapsed {};
    std::vector<observed_candidate_t> candidates;
    probe::selection_t selection;
  };

  void note_error(scan_result_t &result, int line) {
    ++result.errors;
    ++result.error_lines[line];
  }

  [[nodiscard]] const char *status_name(scan_status_e status) noexcept {
    switch (status) {
      case scan_status_e::ok:
        return "ok";
      case scan_status_e::no_foreground_window:
        return "no-foreground-window";
      case scan_status_e::unsupported_foreground:
        return "unsupported-foreground";
      case scan_status_e::unavailable_window:
        return "unavailable-window";
      case scan_status_e::accessibility_unavailable:
        return "accessibility-unavailable";
      case scan_status_e::warming_up:
        return "warming-up";
      case scan_status_e::traversal_incomplete:
        return "traversal-incomplete";
      case scan_status_e::foreground_changed:
        return "foreground-changed";
    }
    return "unknown";
  }

  [[nodiscard]] std::string utf8(std::wstring_view input) {
    if (input.empty()) {
      return {};
    }
    const int required = WideCharToMultiByte(
      CP_UTF8,
      WC_ERR_INVALID_CHARS,
      input.data(),
      static_cast<int>(input.size()),
      nullptr,
      0,
      nullptr,
      nullptr
    );
    if (required <= 0) {
      return "<invalid-unicode>";
    }
    std::string output(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), output.data(), required, nullptr, nullptr) != required) {
      return "<invalid-unicode>";
    }
    return output;
  }

  [[nodiscard]] std::wstring lower_ascii(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t character) {
      if (character >= L'A' && character <= L'Z') {
        return static_cast<wchar_t>(character - L'A' + L'a');
      }
      return character;
    });
    return value;
  }

  [[nodiscard]] std::wstring process_name_for_window(HWND window, DWORD &process_id) {
    process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (!process_id) {
      return {};
    }

    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (!process) {
      return {};
    }
    std::array<wchar_t, 32768> path {};
    DWORD path_length = static_cast<DWORD>(path.size());
    const BOOL success = QueryFullProcessImageNameW(process, 0, path.data(), &path_length);
    CloseHandle(process);
    if (!success || path_length == 0 || path_length >= path.size()) {
      return {};
    }
    return std::filesystem::path(std::wstring(path.data(), path_length)).filename().wstring();
  }

  [[nodiscard]] bool supported_browser(std::wstring_view process_name) {
    const auto lowered = lower_ascii(std::wstring(process_name));
    return lowered == L"chrome.exe" || lowered == L"msedge.exe";
  }

  [[nodiscard]] std::optional<probe::rect_t> foreground_client_rect(HWND window) {
    RECT client {};
    if (!GetClientRect(window, &client)) {
      return std::nullopt;
    }
    std::array<POINT, 2> points {
      POINT {client.left, client.top},
      POINT {client.right, client.bottom},
    };
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(window, nullptr, points.data(), 2)) {
      const DWORD error = GetLastError();
      if (error != ERROR_SUCCESS) {
        return std::nullopt;
      }
    }
    probe::rect_t result {points[0].x, points[0].y, points[1].x, points[1].y};
    if (!probe::rect_valid(result)) {
      return std::nullopt;
    }
    return result;
  }

  [[nodiscard]] bool window_available(HWND window) {
    if (!IsWindow(window) || !IsWindowVisible(window) || IsIconic(window)) {
      return false;
    }
    DWORD cloaked = 0;
    const HRESULT cloak_status = DwmGetWindowAttribute(
      window,
      DWMWA_CLOAKED,
      &cloaked,
      sizeof(cloaked)
    );
    return SUCCEEDED(cloak_status) && cloaked == 0;
  }

  // Only the helper's message thread reads or updates this hint. It chooses
  // which browser to query, never supplies geometry to a new observation.
  struct browser_owner_t {
    HWND window {};
    DWORD pid {};
    RECT video {};
    std::chrono::steady_clock::time_point expires {};
  };
  browser_owner_t browser_owner;

  [[nodiscard]] HWND browser_root() {
    if (browser_owner.window) {
      DWORD pid = 0;
      const auto window = browser_owner.window;
      if (std::chrono::steady_clock::now() < browser_owner.expires &&
          GetWindowThreadProcessId(window, &pid) && pid == browser_owner.pid &&
          GetAncestor(window, GA_ROOT) == window && window_available(window)) {
        return window;
      }
      browser_owner = {};
    }
    const auto active = GetForegroundWindow();
    return active ? GetAncestor(active, GA_ROOT) : nullptr;
  }

  [[nodiscard]] bool client_fills_monitor(HWND window, const probe::rect_t &client) {
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    MONITORINFO info {};
    info.cbSize = sizeof(info);
    return monitor && GetMonitorInfoW(monitor, &info) && probe::client_fills_monitor(client, {info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right, info.rcMonitor.bottom});
  }

  /**
   * Whether `window` is still the tracked browser root of `process_id`, with the
   * client rectangle it was observed with. A census and a cached-selection refresh both keep
   * their authority only while this holds.
   */
  [[nodiscard]] bool browser_unchanged(HWND window, DWORD process_id, const probe::rect_t &client_rect) {
    if (!window || GetAncestor(window, GA_ROOT) != window || !window_available(window)) {
      return false;
    }
    DWORD current_process_id = 0;
    GetWindowThreadProcessId(window, &current_process_id);
    const auto client = foreground_client_rect(window);
    return current_process_id == process_id && client && *client == client_rect;
  }

  template<typename T>
  struct interface_query_t {
    HRESULT status {E_POINTER};
    com_ptr_t<T> object;
  };

  [[nodiscard]] interface_query_t<IAccessible> accessible_from_dispatch(IDispatch *dispatch) {
    if (!dispatch) {
      return {.status = E_POINTER};
    }
    IAccessible *accessible = nullptr;
    const HRESULT status = dispatch->QueryInterface(
      IID_IAccessible,
      reinterpret_cast<void **>(&accessible)
    );
    return {.status = status, .object = com_ptr_t<IAccessible> {accessible}};
  }

  [[nodiscard]] interface_query_t<probe::ia2::IAccessible2> query_ia2(
    IAccessible *accessible
  ) {
    if (!accessible) {
      return {.status = E_POINTER};
    }
    IServiceProvider *provider_raw = nullptr;
    const HRESULT provider_status = accessible->QueryInterface(
      IID_IServiceProvider,
      reinterpret_cast<void **>(&provider_raw)
    );
    if (FAILED(provider_status)) {
      return {.status = provider_status};
    }
    com_ptr_t<IServiceProvider> provider {provider_raw};

    probe::ia2::IAccessible2 *ia2_accessible = nullptr;
    const HRESULT ia2_status = provider->QueryService(
      IID_IAccessible,
      probe::ia2::IID_IAccessible2,
      reinterpret_cast<void **>(&ia2_accessible)
    );
    return {
      .status = ia2_status,
      .object = com_ptr_t<probe::ia2::IAccessible2> {ia2_accessible},
    };
  }

  [[nodiscard]] std::optional<DWORD> accessible_state(IAccessible *accessible) {
    VARIANT self;
    VariantInit(&self);
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    VARIANT state;
    VariantInit(&state);
    const HRESULT status = accessible->get_accState(self, &state);
    std::optional<DWORD> result;
    if (SUCCEEDED(status)) {
      if (state.vt == VT_I4) {
        result = static_cast<DWORD>(state.lVal);
      } else if (state.vt == VT_UI4) {
        result = state.ulVal;
      }
    }
    VariantClear(&state);
    return result;
  }

  [[nodiscard]] std::optional<probe::rect_t> accessible_rect(
    IAccessible *accessible, bool nested_document = false, bool busy = false
  ) {
    VARIANT self;
    VariantInit(&self);
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    LONG left = 0;
    LONG top = 0;
    LONG width = -1;
    LONG height = -1;
    const HRESULT status = accessible->accLocation(&left, &top, &width, &height, self);
    if (probe::empty_subdocument(nested_document, busy, status == S_FALSE, width, height)) {
      return probe::rect_t {};
    }
    if (status != S_OK || width <= 0 || height <= 0) {
      return std::nullopt;
    }
    const auto right = static_cast<std::int64_t>(left) + width;
    const auto bottom = static_cast<std::int64_t>(top) + height;
    if (right > std::numeric_limits<LONG>::max() || bottom > std::numeric_limits<LONG>::max()) {
      return std::nullopt;
    }
    probe::rect_t result {
      left,
      top,
      static_cast<LONG>(right),
      static_cast<LONG>(bottom),
    };
    if (!probe::rect_valid(result)) {
      return std::nullopt;
    }
    return result;
  }

  [[nodiscard]] bool confirmed_non_document(IAccessible *accessible) {
    VARIANT self {};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    VARIANT role {};
    const bool confirmed = accessible->get_accRole(self, &role) == S_OK &&
                           role.vt == VT_I4 && role.lVal > 0 && role.lVal != ROLE_SYSTEM_DOCUMENT;
    VariantClear(&role);
    return confirmed;
  }

  [[nodiscard]] interface_query_t<IUnknown> query_com_identity(IAccessible *accessible) {
    IUnknown *identity = nullptr;
    const HRESULT status = accessible->QueryInterface(
      IID_IUnknown,
      reinterpret_cast<void **>(&identity)
    );
    return {.status = status, .object = com_ptr_t<IUnknown> {identity}};
  }

  struct document_context_t {
    LONG unique_id {};
    std::size_t depth {};
    bool embedded {};
    probe::rect_t rect {};
    bool state_available {};
    IAccessible *accessible {};
  };

  // Set by --trace: nodes are described so that a failed step can name its node's parent.
  bool trace_nodes = false;

  [[nodiscard]] std::string narrow(std::wstring_view wide, std::size_t limit) {
    wide = wide.substr(0, limit);
    std::string out(wide.size() * 3u, '\0');
    const int written = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    out.resize(written > 0 ? static_cast<std::size_t>(written) : 0u);
    return out;
  }

  [[nodiscard]] std::shared_ptr<const std::string> describe_node(IAccessible *accessible, std::wstring_view attributes) {
    std::ostringstream out;
    VARIANT self;
    VariantInit(&self);
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    VARIANT role;
    VariantInit(&role);
    const HRESULT role_status = accessible->get_accRole(self, &role);
    out << "role=" << (role_status == S_OK && role.vt == VT_I4 ? std::to_string(role.lVal) : "?");
    VariantClear(&role);
    BSTR name = nullptr;
    if (accessible->get_accName(self, &name) == S_OK && name) {
      out << " name='" << narrow(std::wstring_view(name, SysStringLen(name)), 40u) << "'";
    }
    SysFreeString(name);
    out << " attrs='" << narrow(attributes, 160u) << "'";
    return std::make_shared<const std::string>(out.str());
  }

  struct observed_candidate_t;
  // A video element as the helper records it: where it is and whether it can be selected.
  [[nodiscard]] observed_candidate_t observe_candidate(
    IAccessible *accessible,
    LONG unique_id,
    DWORD state,
    const probe::rect_t &element_rect,
    const std::optional<document_context_t> &document,
    const probe::rect_t &client_rect
  );

  // A node that has children, as the walk met it: what its children need of it, and what the walk
  // needs to read its children again.
  struct lineage_t {
    com_ptr_t<IAccessible> accessible;
    std::shared_ptr<lineage_t> parent;
    LONG index_in_parent = -1;
    std::size_t depth {};
    std::optional<document_context_t> children_document;  // The document context of its children.
    std::shared_ptr<const std::string> described;  // For --trace.
    unsigned rewalks {};  // How often its children were read again.
    unsigned reading {};  // Counts the readings of its children; a child knows which listed it.
    bool reread_pending {};  // Queued to have its children read again.
    bool gone {};  // Taken as having left the tree; its queued descendants are not visited.
  };

  struct queued_node_t {
    com_ptr_t<IAccessible> accessible;
    std::size_t depth {};
    std::optional<document_context_t> document;
    std::shared_ptr<lineage_t> parent;
    LONG index_in_parent = -1;
    unsigned parent_reading {};  // The reading of its parent's children that listed it.
    // Set for a node queued again after a child of it had left the tree: only its children are
    // read, and they are visited before anything else.
    std::shared_ptr<lineage_t> read_again;
  };

  template<typename Service>
  scan_result_t scan_foreground(Service service, bool machine = false) {
    const auto started = std::chrono::steady_clock::now();
    scan_result_t result;

    HWND foreground = browser_root();
    if (!foreground) {
      result.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started
      );
      return result;
    }
    result.window = foreground;
    result.process_name = process_name_for_window(foreground, result.process_id);
    if (!supported_browser(result.process_name)) {
      result.status = scan_status_e::unsupported_foreground;
      result.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started
      );
      return result;
    }
    if (!window_available(foreground)) {
      result.status = scan_status_e::unavailable_window;
      result.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started
      );
      return result;
    }
    const auto client_rect = foreground_client_rect(foreground);
    if (!client_rect) {
      result.status = scan_status_e::unavailable_window;
      result.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started
      );
      return result;
    }
    result.client_rect = *client_rect;
    result.client_fills_monitor = client_fills_monitor(foreground, *client_rect);
    // The first census can pump WinEvents before it finishes. Route its descendant events
    // now, rather than losing them against the previous foreground window or a null HWND.
    monitored_window_value.store(reinterpret_cast<std::uintptr_t>(foreground), std::memory_order_relaxed);
    const auto initial_foreground_generation = foreground_change_generation.load(std::memory_order_relaxed);

    IAccessible *root_raw = nullptr;
    const HRESULT root_status = AccessibleObjectFromWindow(
      foreground,
      OBJID_CLIENT,
      IID_IAccessible,
      reinterpret_cast<void **>(&root_raw)
    );
    if (root_status != S_OK || !root_raw) {
      result.status = scan_status_e::accessibility_unavailable;
      result.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started
      );
      return result;
    }

    bool complete = true;
    bool aborted = false;
    bool foreground_changed = false;
    auto last_service = started;
    auto last_message_check = started;
    const auto foreground_current = [&]() {
      pump_messages();
      if (foreground_change_generation.load(std::memory_order_relaxed) != initial_foreground_generation || browser_root() != foreground || !browser_unchanged(foreground, result.process_id, result.client_rect) || client_fills_monitor(foreground, result.client_rect) != result.client_fills_monitor) {
        foreground_changed = true;
        aborted = true;
        return false;
      }
      return true;
    };
    const auto checkpoint = [&]() {
      const auto now = std::chrono::steady_clock::now();
      // Dispatch an arriving native report promptly even when a cold tree
      // walk is in progress. This does not shorten the COM refresh interval.
      if (machine && now - last_message_check >= 10ms) {
        last_message_check = now;
        pump_messages();
        if (foreground_change_generation.load(std::memory_order_relaxed) != initial_foreground_generation) {
          foreground_changed = aborted = true;
          return false;
        }
      }
      const auto action = probe::census_checkpoint_policy(
        now - started, now - last_service, result.visited_nodes, maximum_nodes,
        maximum_scan_work_time, scan_service_interval
      );
      if (!keep_running.load(std::memory_order_relaxed) || action == probe::census_checkpoint_e::exhausted) {
        result.stopped = "time-or-node-limit";
        complete = false;
        aborted = true;
        return false;
      }
      if (action != probe::census_checkpoint_e::service && !extension.dirty) {
        return true;
      }
      // This runs on the scanning thread: a blocked cross-process COM call also blocks
      // heartbeats, so the host's existing watchdog can still terminate a hung helper.
      if (!foreground_current() || !service(foreground_current, result.candidates)) {
        result.stopped = "foreground-or-service";
        complete = false;
        aborted = true;
        return false;
      }
      last_service = std::chrono::steady_clock::now();
      return true;
    };
    std::deque<queued_node_t> queue;
    queue.push_back({com_ptr_t<IAccessible> {root_raw}, 0, std::nullopt});
    std::unordered_set<std::uintptr_t> visited;
    visited.reserve(4096);
    // A node met again when its parent's children are read again does not always come back as the
    // object it was, so its own identifier is what says it has been visited.
    std::unordered_set<LONG> visited_ids;
    visited_ids.reserve(4096);
    std::vector<com_ptr_t<IUnknown>> retained_identities;
    retained_identities.reserve(4096);
    std::vector<com_ptr_t<IAccessible>> retained_documents;
    retained_documents.reserve(16);
    unsigned census_rewalks = 0;

    while (!queue.empty() && !aborted) {
      if (!checkpoint()) {
        break;
      }
      auto node = std::move(queue.front());
      queue.pop_front();
      if (!node.accessible) {
        note_error(result, __LINE__);
        complete = false;
        continue;
      }
      // A node whose child list failed part-way had queued its first children already, under a
      // lineage then taken as gone. Its parent's children are read again and list the node again,
      // which lists those children afresh. Visited from this older entry they would be counted as
      // visited under the gone lineage, and a later failed step anywhere below them would be
      // dropped instead of read again: a video the page replaced there would be missed by a
      // census that still ends complete.
      if (probe::under_gone_lineage(node.parent)) {
        continue;
      }

      // What this visit has recorded so far, so that a node found to have left the tree is
      // taken out of the census again.
      std::optional<std::uintptr_t> identity;
      std::optional<LONG> counted_id;
      bool counted_ia2 = false;
      bool counted_document = false;
      bool counted_tagged = false;
      bool added_candidate = false;
      // The lineage this node's children refer to; made when its children are read.
      std::shared_ptr<lineage_t> self = node.read_again;
      if (self) {
        self->reread_pending = false;
      }
      auto current_document = node.read_again ? node.read_again->children_document : node.document;
      std::shared_ptr<const std::string> described = node.read_again ? node.read_again->described : nullptr;

      // A page replaces nodes while the walk is on its way to them, and such a node answers no
      // query any more. A failed step is therefore first taken as the node having left the tree:
      // everything recorded of it is withdrawn, and the children of its parent are read again and
      // visited at once, which finds the node again if it is still there. Only when the bounds on
      // that are used up does the step count as the error that leaves the census incomplete.
      const auto left_the_tree = [&](int line, HRESULT status, const char *step = "provider") {
        if (self) {
          self->gone = true;
        }
        const auto up = node.read_again ? node.read_again->parent : node.parent;
        const bool under_gone_ancestor = probe::under_gone_lineage(up);
        const auto decision = probe::vanished_node_policy({
          .has_parent = up != nullptr,
          .under_gone_ancestor = under_gone_ancestor,
          .older_reading = up && !node.read_again && node.parent_reading != up->reading,
          .reread_pending = up && up->reread_pending,
          .parent_rewalks = up ? up->rewalks : 0u,
          .census_rewalks = census_rewalks,
          .reread_failed = node.read_again != nullptr,
          .settle_used = result.settle_used,
        });
        if (decision == probe::vanished_node_e::settle_then_read_parent) {
          result.settle_used = true;
          std::this_thread::sleep_for(probe::parent_settle_delay);
          // COM can deliver a foreground change during the wait. The usual checkpoint
          // at the head of the walk also gates the reread on time, service and node limits.
          if (!foreground_current()) {
            result.stopped = "foreground-or-service";
            complete = false;
            return false;
          }
        }
        if (decision == probe::vanished_node_e::read_parent_again ||
            decision == probe::vanished_node_e::settle_then_read_parent) {
          ++up->rewalks;
          ++census_rewalks;
          up->reread_pending = true;
          queue.push_front({retain_com(up->accessible.get()), up->depth, up->children_document, up->parent, -1, 0u, up});
        }
        if (decision == probe::vanished_node_e::error) {
          if (trace_nodes) {
            std::ostringstream out;
            out << "line " << line << " hr=0x" << std::hex << static_cast<unsigned long>(status) << std::dec << " depth=" << node.depth
                << " child#" << node.index_in_parent << " of {" << (up && up->described ? *up->described : std::string("?")) << "}";
            result.error_notes.push_back(out.str());
          }
          note_error(result, line);
          // No candidate from this scan can become authoritative. Avoid finishing a
          // multi-second traversal just to discard it and start again.
          result.stopped = step;
          result.provider_failure = true;
          complete = false;
          aborted = true;
          return false;
        }
        ++result.vanished_nodes;
        if (identity) {
          visited.erase(*identity);
          --result.visited_nodes;
        }
        if (counted_id) {
          visited_ids.erase(*counted_id);
        }
        result.ia2_nodes -= counted_ia2 ? 1u : 0u;
        result.tagged_nodes -= counted_tagged ? 1u : 0u;
        if (counted_document) {
          // The retained object stays: children already queued under it name it as their document.
          result.document_ids.pop_back();
        }
        if (added_candidate) {
          result.candidates.pop_back();
        }
        return true;
      };

      LONG child_count = 0;
      bool have_child_count = false;
      if (!node.read_again) {
        auto identity_query = query_com_identity(node.accessible.get());
        if (identity_query.status != S_OK || !identity_query.object) {
          (void) left_the_tree(__LINE__, identity_query.status);
          continue;
        }
        const auto identity_value = reinterpret_cast<std::uintptr_t>(identity_query.object.get());
        if (!visited.insert(identity_value).second) {
          continue;
        }
        identity = identity_value;
        retained_identities.push_back(std::move(identity_query.object));
        ++result.visited_nodes;

        // Once the web tree is active, a terminal element whose full bounds
        // cannot qualify for either selection needs no IA2 service lookup.
        // Trace and human mode still report all semantic tags.
        if (machine && !trace_nodes && current_document && result.tagged_nodes > 0) {
          have_child_count = node.accessible->get_accChildCount(&child_count) == S_OK && child_count >= 0;
          if (have_child_count && child_count == 0) {
            const auto bounds = accessible_rect(node.accessible.get());
            if (probe::skip_leaf_metadata(child_count, bounds && confirmed_non_document(node.accessible.get()),
                                          bounds, result.client_rect, coordinate_rounding_tolerance)) {
              ++result.small_leaves;
              continue;
            }
          }
        }

        auto ia2_query = query_ia2(node.accessible.get());
        if (ia2_query.status == S_OK && ia2_query.object) {
          auto &ia2_accessible = ia2_query.object;
          ++result.ia2_nodes;
          counted_ia2 = true;

          LONG unique_id_before = 0;
          LONG role = 0;
          if (ia2_accessible->get_uniqueID(&unique_id_before) != S_OK || unique_id_before == 0 || ia2_accessible->role(&role) != S_OK) {
            (void) left_the_tree(__LINE__, E_FAIL);
            continue;
          }
          if (!visited_ids.insert(unique_id_before).second) {
            // Visited as another object: its children were read then.
            --result.visited_nodes;
            --result.ia2_nodes;
            continue;
          }
          counted_id = unique_id_before;
          // A cold Edge renderer can expose a busy document with no location or children.
          // Asking for its IA2 attributes activates the web tree. Do this before geometry
          // can reject the placeholder, then require the usual complete, stable reading.
          bstr_t attributes;
          const HRESULT attributes_status = ia2_accessible->get_attributes(attributes.put());
          if (FAILED(attributes_status) || (attributes_status == S_OK && !attributes.get())) {
            (void) left_the_tree(__LINE__, attributes_status);
            continue;
          }
          if (role == ROLE_SYSTEM_DOCUMENT) {
            // Reading attributes above can activate the document's children.
            have_child_count = false;
            auto state = accessible_state(node.accessible.get());
            auto document_rect = accessible_rect(
              node.accessible.get(), current_document.has_value(), state && (*state & STATE_SYSTEM_BUSY)
            );
            while (machine && probe::retry_busy_document(state && (*state & STATE_SYSTEM_BUSY),
                                                         document_rect.has_value(), result.document_retries)) {
              ++result.document_retries;
              std::this_thread::sleep_for(probe::document_retry_delay);
              if (!foreground_current() || !checkpoint()) {
                break;
              }
              state = accessible_state(node.accessible.get());
              document_rect = accessible_rect(
                node.accessible.get(), current_document.has_value(), state && (*state & STATE_SYSTEM_BUSY)
              );
            }
            if (aborted) {
              break;
            }
            LONG unique_id_after = 0;
            if (!state || !document_rect) {
              (void) left_the_tree(__LINE__, E_FAIL, !state ? "document-state" :
                (*state & STATE_SYSTEM_BUSY) ? "document-busy" : "document-bounds");
              continue;
            }
            if (ia2_accessible->get_uniqueID(&unique_id_after) != S_OK || unique_id_after != unique_id_before) {
              (void) left_the_tree(__LINE__, E_FAIL, "document-identity");
              continue;
            }
            if (!probe::rect_valid(*document_rect)) {
              // A stable, empty iframe cannot expose visible content. Never let its
              // descendants inherit the enclosing document's video authority.
              continue;
            }
            constexpr DWORD unavailable_states =
              STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN;
            const bool state_available = (*state & unavailable_states) == 0;
            retained_documents.push_back(retain_com(node.accessible.get()));
            current_document = document_context_t {
              .unique_id = unique_id_before,
              .depth = node.depth,
              .embedded = current_document.has_value(),
              .rect = *document_rect,
              .state_available = state_available,
              .accessible = retained_documents.back().get(),
            };
            result.document_ids.push_back(unique_id_before);
            counted_document = true;
          }

          if (trace_nodes) {
            described = describe_node(node.accessible.get(), attributes.get() ? std::wstring_view(attributes.get(), SysStringLen(attributes.get())) : std::wstring_view {});
          }
          if (attributes_status == S_OK) {
            const auto length = static_cast<std::size_t>(SysStringLen(attributes.get()));
            const auto match = probe::match_video_tag(
              std::wstring_view(attributes.get(), length)
            );
            if (!match.valid) {
              (void) left_the_tree(__LINE__, E_FAIL);
              continue;
            }
            if (match.has_tag) {
              ++result.tagged_nodes;
              counted_tagged = true;
            }
            if (match.is_video) {
              const auto state = accessible_state(node.accessible.get());
              const auto element_rect = accessible_rect(node.accessible.get());
              LONG unique_id_after = 0;
              if (!state || !element_rect || ia2_accessible->get_uniqueID(&unique_id_after) != S_OK || unique_id_after == 0 || unique_id_after != unique_id_before) {
                (void) left_the_tree(__LINE__, E_FAIL);
                continue;
              }
              result.candidates.push_back(observe_candidate(
                node.accessible.get(), unique_id_before, *state, *element_rect, current_document, result.client_rect
              ));
              if (current_document && node.parent) {
                auto &path = result.candidates.back().path;
                path.document_depth = current_document->depth;
                path.embedded_document = current_document->embedded;
                path.children.push_back(node.index_in_parent);
                for (auto *up = node.parent.get(); up && up->parent; up = up->parent.get()) {
                  path.children.push_back(up->index_in_parent);
                }
                std::reverse(path.children.begin(), path.children.end());
              }
              added_candidate = true;
            }
          }
        } else if (ia2_query.status != E_NOINTERFACE) {
          (void) left_the_tree(__LINE__, ia2_query.status);
          continue;
        }
      }

      const HRESULT child_count_status = have_child_count ? S_OK : node.accessible->get_accChildCount(&child_count);
      if (child_count_status != S_OK || child_count < 0) {
        (void) left_the_tree(__LINE__, child_count_status, "child-count");
        continue;
      }
      if (child_count > maximum_children_per_node || (node.depth >= maximum_depth && child_count > 0)) {
        note_error(result, __LINE__);
        result.stopped = "child-or-depth-limit";
        complete = false;
        aborted = true;
        break;
      }
      if (child_count == 0) {
        continue;
      }
      if (!self) {
        self = std::make_shared<lineage_t>();
        self->accessible = retain_com(node.accessible.get());
        self->parent = node.parent;
        self->index_in_parent = node.index_in_parent;
        self->depth = node.depth;
      }
      self->children_document = current_document;
      self->described = described;
      // Read again and answering: it is in the tree.
      self->gone = false;
      ++self->reading;
      // The children of a node read again are visited before anything else, while they are fresh.
      const bool at_front = node.read_again != nullptr;
      const auto queue_child = [&](IDispatch *dispatch, LONG index) {
        auto query = accessible_from_dispatch(dispatch);
        if (query.status != S_OK || !query.object) {
          return false;
        }
        queued_node_t child {std::move(query.object), node.depth + 1, current_document, self, index, self->reading};
        if (at_front) {
          queue.push_front(std::move(child));
        } else {
          queue.push_back(std::move(child));
        }
        return true;
      };
      // A child list that changes while it is read is read again as a whole, by the same rule.
      bool children_read = true;
      for (LONG first = 0; first < child_count && children_read;) {
        if (!checkpoint()) {
          break;
        }
        if (queue.size() + result.visited_nodes + 64u >= maximum_nodes) {
          note_error(result, __LINE__);
          complete = false;
          break;
        }
        std::array<VARIANT, 64> children;
        for (auto &child : children) {
          VariantInit(&child);
        }
        const LONG requested = std::min<LONG>(
          static_cast<LONG>(children.size()),
          child_count - first
        );
        LONG obtained = 0;
        const HRESULT children_status = AccessibleChildren(
          node.accessible.get(),
          first,
          requested,
          children.data(),
          &obtained
        );
        children_read = children_status == S_OK && obtained > 0 && obtained <= requested;
        for (LONG index = 0; index < obtained && children_read; ++index) {
          auto &child = children[static_cast<std::size_t>(index)];
          if (child.vt == VT_DISPATCH && child.pdispVal) {
            children_read = queue_child(child.pdispVal, first + index);
          } else if (child.vt == VT_I4) {
            IDispatch *dispatch = nullptr;
            const HRESULT child_status = node.accessible->get_accChild(child, &dispatch);
            // S_FALSE names a simple element without an object of its own: nothing to visit.
            if (child_status == S_OK && dispatch) {
              children_read = queue_child(dispatch, first + index);
              dispatch->Release();
            } else if (child_status == S_OK || FAILED(child_status)) {
              children_read = false;
            }
          } else {
            children_read = false;
          }
        }
        for (auto &child : children) {
          VariantClear(&child);
        }
        if (!children_read) {
          (void) left_the_tree(__LINE__, children_status);
          break;
        }
        first += obtained;
      }
    }

    if (!aborted) {
      // The walk is not one moment: a video element the page replaced during it was met twice,
      // as the node it was and as the node it is. A candidate that no longer answers as itself
      // has left the tree, and is not a second video.
      std::unordered_set<LONG> confirmed;
      result.vanished_nodes += std::erase_if(result.candidates, [&](const observed_candidate_t &candidate) {
        auto ia2_query = query_ia2(candidate.accessible.get());
        LONG unique_id = 0;
        return ia2_query.status != S_OK || !ia2_query.object ||
               ia2_query.object->get_uniqueID(&unique_id) != S_OK || unique_id != candidate.geometry.unique_id ||
               // One element is one video, however often the walk met it.
               !confirmed.insert(unique_id).second;
      });
    }
    if (std::chrono::steady_clock::now() - started >= maximum_scan_work_time) {
      complete = false;
    }
    DWORD process_id_after = 0;
    const auto process_name_after = process_name_for_window(foreground, process_id_after);
    if (foreground_changed || browser_root() != foreground || !browser_unchanged(foreground, result.process_id, result.client_rect) || process_name_after != result.process_name || client_fills_monitor(foreground, result.client_rect) != result.client_fills_monitor) {
      result.status = scan_status_e::foreground_changed;
      result.candidates.clear();
    } else if (!complete) {
      result.status = scan_status_e::traversal_incomplete;
    } else if (result.ia2_nodes == 0 || result.document_ids.empty()) {
      result.status = scan_status_e::accessibility_unavailable;
    } else {
      result.extended_properties_ready = result.tagged_nodes > 0;
      result.status = scan_status_e::warming_up;
    }

    result.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - started
    );
    return result;
  }

  struct cached_selection_t {
    probe::video_path_t path;
    probe::cached_selection_phase_e phase {
      probe::cached_selection_phase_e::provisional
    };
    HWND window {};
    DWORD process_id {};
    probe::rect_t client_rect {};
    LONG document_unique_id {};
    LONG video_unique_id {};
    probe::rect_t document_rect {};
    probe::rect_t element_rect {};
    probe::rect_t visible_rect {};
    bool fullscreen {};
    bool client_fills_monitor {};
    std::string semantic_fingerprint;
    com_ptr_t<IAccessible> accessible;
    com_ptr_t<IAccessible> document_accessible;
    // It has been established, here or in the selection it was staged again from: worth
    // remembering when it is dropped for anything but a census that found no video to select.
    bool established_once {};
    // How often in a row it was staged again from remembered objects without being established.
    unsigned restages {};
  };

  struct accessible_snapshot_t {
    LONG unique_id {};
    LONG role {};
    DWORD state {};
    probe::rect_t rect {};
  };

  [[nodiscard]] std::optional<accessible_snapshot_t> snapshot_accessible(
    IAccessible *accessible,
    LONG expected_unique_id,
    bool require_document,
    bool require_video
  ) {
    auto ia2_query = query_ia2(accessible);
    if (ia2_query.status != S_OK || !ia2_query.object) {
      return std::nullopt;
    }

    LONG unique_id_before = 0;
    LONG role = 0;
    if (ia2_query.object->get_uniqueID(&unique_id_before) != S_OK ||
        unique_id_before == 0 || unique_id_before != expected_unique_id ||
        ia2_query.object->role(&role) != S_OK ||
        (require_document && role != ROLE_SYSTEM_DOCUMENT)) {
      return std::nullopt;
    }

    if (require_video) {
      bstr_t attributes;
      if (ia2_query.object->get_attributes(attributes.put()) != S_OK ||
          !attributes.get()) {
        return std::nullopt;
      }
      const auto match = probe::match_video_tag(std::wstring_view(
        attributes.get(),
        static_cast<std::size_t>(SysStringLen(attributes.get()))
      ));
      if (!match.valid || !match.is_video) {
        return std::nullopt;
      }
    }

    const auto state = accessible_state(accessible);
    const auto rect = accessible_rect(accessible);
    LONG unique_id_after = 0;
    if (!state || !rect ||
        ia2_query.object->get_uniqueID(&unique_id_after) != S_OK ||
        unique_id_after != unique_id_before) {
      return std::nullopt;
    }
    constexpr DWORD unavailable_states =
      STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN;
    if ((*state & unavailable_states) != 0) {
      return std::nullopt;
    }
    return accessible_snapshot_t {
      .unique_id = unique_id_before,
      .role = role,
      .state = *state,
      .rect = *rect,
    };
  }

  [[nodiscard]] std::optional<probe::rect_t> candidate_authority_rect(
    const scan_result_t &result,
    const observed_candidate_t &candidate,
    probe::selection_reason_e reason
  ) {
    const std::array geometry {candidate.geometry};
    const probe::selection_t local_selection {.index = 0, .reason = reason};
    return probe::selection_authority_rect(
      geometry, local_selection, result.client_rect, coordinate_rounding_tolerance
    );
  }

  [[nodiscard]] std::optional<cached_selection_t> cache_complete_ready_selection(
    const scan_result_t &result,
    const probe::selection_t &selection,
    std::string semantics,
    probe::cached_selection_phase_e phase
  ) {
    if (result.status != scan_status_e::warming_up ||
        !result.extended_properties_ready ||
        !probe::selection_can_stage_provisional(selection) ||
        *selection.index >= result.candidates.size()) {
      return std::nullopt;
    }
    const auto &candidate = result.candidates[*selection.index];
    const auto authority_rect = candidate_authority_rect(result, candidate, selection.reason);
    if (!candidate.accessible || !candidate.document_accessible || !authority_rect) {
      return std::nullopt;
    }
    auto path = candidate.path;
    path.sole_windowed_player = selection.reason == probe::selection_reason_e::single;
    return cached_selection_t {
      .path = std::move(path),
      .phase = phase,
      .window = result.window,
      .process_id = result.process_id,
      .client_rect = result.client_rect,
      .document_unique_id = candidate.document_unique_id,
      .video_unique_id = candidate.geometry.unique_id,
      .document_rect = candidate.document_rect,
      .element_rect = candidate.geometry.element_rect,
      .visible_rect = *authority_rect,
      .fullscreen = selection.reason == probe::selection_reason_e::fullscreen,
      .client_fills_monitor = result.client_fills_monitor,
      .semantic_fingerprint = std::move(semantics),
      .accessible = retain_com(candidate.accessible.get()),
      .document_accessible = retain_com(candidate.document_accessible.get()),
    };
  }

  // The exact refresh of a retained selection, and what a failed one failed on.
  [[nodiscard]] probe::cached_refresh_e refresh_outcome(const cached_selection_t &cached) {
    const auto foreground_generation = foreground_change_generation.load(std::memory_order_relaxed);
    const auto foreground_current = [&]() {
      pump_messages();
      const auto events = probe::machine_event_policy(
        {.foreground = foreground_generation},
        {.foreground = foreground_change_generation.load(std::memory_order_relaxed)}
      );
      if (events.invalidate_semantic_state) {
        return false;
      }
      return browser_root() == cached.window && browser_unchanged(cached.window, cached.process_id, cached.client_rect) &&
             (!cached.fullscreen || !cached.client_fills_monitor || client_fills_monitor(cached.window, cached.client_rect));
    };
    if (!foreground_current()) {
      return probe::cached_refresh_e::lost;
    }

    const auto document = snapshot_accessible(
      cached.document_accessible.get(),
      cached.document_unique_id,
      true,
      false
    );
    const auto video = snapshot_accessible(
      cached.accessible.get(),
      cached.video_unique_id,
      false,
      true
    );
    // COM calls may span a foreground/client/topology change, including A->B->A with matching
    // geometry. Pump events and recheck the original foreground epoch plus Win32 authority after
    // querying the retained semantic objects.
    if (!document || !video || !foreground_current()) {
      return probe::cached_refresh_e::lost;
    }

    const bool geometry_matches = cached.fullscreen ?
      probe::fullscreen_cache_refresh_matches(
        cached.video_unique_id,
        video->unique_id,
        cached.visible_rect,
        cached.client_rect,
        video->rect,
        coordinate_rounding_tolerance
      ) :
      probe::windowed_cache_refresh_matches(
        cached.element_rect,
        cached.visible_rect,
        cached.client_rect,
        document->rect,
        video->rect
      );
    return probe::authenticated_refresh_outcome(geometry_matches, cached.element_rect, video->rect);
  }

  [[nodiscard]] bool refresh_cached_selection(const cached_selection_t &cached) {
    return refresh_outcome(cached) == probe::cached_refresh_e::matches;
  }

  [[nodiscard]] std::string rect_string(const probe::rect_t &rect) {
    std::ostringstream output;
    output << rect.left << ':' << rect.top << '-' << rect.right << ':' << rect.bottom;
    return output.str();
  }

  [[nodiscard]] probe::selection_t select_video(const scan_result_t &result) {
    std::vector<probe::video_candidate_t> geometry;
    geometry.reserve(result.candidates.size());
    for (const auto &candidate : result.candidates) {
      geometry.push_back(candidate.geometry);
    }
    return probe::select_authority_candidate(
      geometry,
      result.client_rect,
      coordinate_rounding_tolerance,
      result.client_fills_monitor
    );
  }

  [[nodiscard]] std::string semantic_fingerprint(
    const scan_result_t &result,
    const probe::selection_t &selection
  ) {
    std::ostringstream output;
    output << reinterpret_cast<std::uintptr_t>(result.window) << ':'
           << result.process_id << ':' << rect_string(result.client_rect) << ':'
           << static_cast<int>(probe::semantic_selection_reason(selection.reason)) << ':';
    if (selection.index) {
      const auto &candidate = result.candidates[*selection.index];
      output << candidate.document_unique_id << '@'
             << candidate.geometry.unique_id << '@';
      if (selection.reason == probe::selection_reason_e::fullscreen) {
        // Fullscreen authority is the client. Document clipping and harmless element overscan
        // changes do not alter the semantic identity of the retained video object.
        output << "fullscreen";
      } else {
        output << rect_string(candidate.geometry.element_rect) << '@'
               << rect_string(candidate.geometry.visible_rect);
      }
    }
    return output.str();
  }

  [[nodiscard]] std::string scan_fingerprint(const scan_result_t &result) {
    std::ostringstream output;
    output << static_cast<int>(result.status) << ':'
           << semantic_fingerprint(result, result.selection) << ':';
    output << ':' << static_cast<int>(result.selection.reason) << ':';
    if (result.selection.index) {
      output << result.candidates[*result.selection.index].geometry.unique_id;
    }
    return output.str();
  }

  void print_scan(const scan_result_t &result, bool unchanged = false) {
    std::cout << "status=" << status_name(result.status)
              << " browser=" << utf8(result.process_name)
              << " pid=" << result.process_id
              << " hwnd=0x" << std::hex
              << reinterpret_cast<std::uintptr_t>(result.window) << std::dec
              << " client=" << rect_string(result.client_rect)
              << " client_fills_monitor=" << result.client_fills_monitor
              << " nodes=" << result.visited_nodes
              << " ia2=" << result.ia2_nodes
              << " documents=" << result.document_ids.size()
              << " tagged=" << result.tagged_nodes
              << " candidates=" << result.candidates.size()
              << " errors=" << result.errors
              << " scan_ms=" << std::fixed << std::setprecision(2)
              << static_cast<double>(result.elapsed.count()) / 1000.0;
    if (unchanged) {
      std::cout << " unchanged=1";
    }
    std::cout << '\n';

    if (unchanged) {
      return;
    }
    for (std::size_t index = 0; index < result.candidates.size(); ++index) {
      const auto &candidate = result.candidates[index];
      std::cout << "  video[" << index << "] id=" << candidate.geometry.unique_id
                << " element=" << rect_string(candidate.geometry.element_rect)
                << " visible=" << rect_string(candidate.geometry.visible_rect)
                << " available=" << candidate.geometry.available
                << " fullscreen_available="
                << candidate.geometry.fullscreen_available
                << " contained=" << candidate.geometry.fully_contained
                << " credible=" << candidate.geometry.credible_size
                << " document=" << candidate.document_unique_id
                << " state=0x" << std::hex << candidate.state << std::dec
                << '\n';
    }
    std::cout << "  selection=" << probe::selection_reason_name(result.selection.reason);
    if (result.selection.index && *result.selection.index < result.candidates.size()) {
      const auto &selected = result.candidates[*result.selection.index];
      const auto authority_rect = candidate_authority_rect(result, selected, result.selection.reason);
      std::cout << " id=" << selected.geometry.unique_id
                << " rect=" << rect_string(
                     authority_rect.value_or(selected.geometry.visible_rect)
                   );
    }
    std::cout << '\n'
              << std::flush;
  }

  BOOL WINAPI console_handler(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT) {
      keep_running.store(false, std::memory_order_relaxed);
      return TRUE;
    }
    return FALSE;
  }

  // Out-of-context hooks run on the pumping thread. Defer cross-process
  // accessibility calls until the callback returns, including during a census.
  struct page_event_t {
    HWND root {};
    LONG child {};
    DWORD time {};
    probe::page_event_e kind {};
  };
  std::optional<page_event_t> pending_selection;
  std::optional<page_event_t> page_change;

  void invalidate_page(page_event_t event) {
    page_change = event;
    extension.invalidate_document(event.root);
    // Keep only the root to search again when a covered renderer returns.
    // No old object, rectangle or pending extension report can authorize it.
    browser_owner.video = {};
    // A page switch also vetoes an in-flight refresh or census, even on A -> B -> A.
    foreground_change_generation.fetch_add(1, std::memory_order_relaxed);
  }

  void CALLBACK accessibility_event(
    HWINEVENTHOOK,
    DWORD event,
    HWND window,
    LONG object,
    LONG child,
    DWORD,
    DWORD time
  ) {
    if (event == EVENT_SYSTEM_FOREGROUND) {
      // A different application taking focus does not change the active
      // document. Keep querying it even through temporary coverage; the host
      // independently gates every crop on current Z order. A covering browser
      // can itself become the subject of a new accessibility census.
      const auto owner = browser_root();
      if (browser_owner.window) {
        DWORD pid = 0;
        if (!window || owner == window ||
            platf::picture_visibility::uncovered(owner, browser_owner.video, nullptr, browser_owner.video) ||
            !supported_browser(process_name_for_window(window, pid))) {
          return;
        }
        extension.covered(owner);
        browser_owner = {};
      }
      foreground_change_generation.fetch_add(1, std::memory_order_relaxed);
      object_change_generation.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_DESTROY &&
        event != EVENT_OBJECT_SHOW && event != EVENT_OBJECT_HIDE &&
        event != EVENT_OBJECT_REORDER && event != EVENT_OBJECT_LOCATIONCHANGE &&
        event != EVENT_OBJECT_SELECTION) {
      return;
    }
    const auto monitored = reinterpret_cast<HWND>(
      monitored_window_value.load(std::memory_order_relaxed)
    );
    if (monitored && window && GetAncestor(window, GA_ROOT) == monitored) {
      if (event == EVENT_OBJECT_SELECTION) {
        if (window == monitored && object == OBJID_CLIENT) {
          pending_selection = page_event_t {monitored, child, time, probe::page_event_e::tab_selected};
        }
        return;
      }
      if (event == EVENT_OBJECT_HIDE && object == OBJID_WINDOW && child == CHILDID_SELF) {
        wchar_t name[64] {};
        GetClassNameW(window, name, 64);
        const auto kind = probe::page_event_e::renderer_hidden;
        const bool active = browser_root() == monitored && !IsIconic(monitored);
        if (probe::changes_page(kind, active, window == monitored, name)) {
          invalidate_page({monitored, child, time, kind});
        }
      }
      // DOM churn is only a request to audit. The cached video object is independently
      // revalidated every machine tick, so unrelated adverts or controls must not erase it.
      object_change_generation.fetch_add(1, std::memory_order_relaxed);
    }
  }

  void pump_messages() {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    const auto selection = std::exchange(pending_selection, std::nullopt);
    if (!selection || page_change || selection->root != browser_root()) {
      return;
    }
    IAccessible *raw = nullptr;
    VARIANT child {};
    const auto status = AccessibleObjectFromEvent(selection->root, OBJID_CLIENT, selection->child, &raw, &child);
    com_ptr_t<IAccessible> target {raw};
    VARIANT role {};
    if (status == S_OK && target && target->get_accRole(child, &role) == S_OK &&
        role.vt == VT_I4 && role.lVal == ROLE_SYSTEM_PAGETAB &&
        probe::changes_page(selection->kind, selection->root == browser_root(), true, {})) {
      invalidate_page(*selection);
    }
    VariantClear(&role);
    VariantClear(&child);
  }

  struct options_t {
    std::chrono::milliseconds interval {1000};
    bool all_scans {};
    bool machine {};
    bool trace {};
    bool interval_explicit {};
  };

  [[nodiscard]] std::optional<options_t> parse_options(int argc, char **argv) {
    options_t options;
    for (int index = 1; index < argc; ++index) {
      const std::string_view argument = argv[index];
      if (argument == "--all-scans") {
        options.all_scans = true;
      } else if (argument == "--trace") {
        options.trace = true;
      } else if (argument == "--machine") {
        options.machine = true;
      } else if (argument == "--interval-ms" && index + 1 < argc) {
        const std::string_view value = argv[++index];
        int milliseconds = 0;
        const auto [end, error] = std::from_chars(
          value.data(),
          value.data() + value.size(),
          milliseconds
        );
        if (error != std::errc {} || end != value.data() + value.size() || milliseconds < 50 || milliseconds > 10000) {
          std::cerr << "--interval-ms must be between 50 and 10000\n";
          return std::nullopt;
        }
        options.interval = std::chrono::milliseconds(milliseconds);
        options.interval_explicit = true;
      } else if (argument == "--help" || argument == "-h") {
        std::cout
          << "Usage: video-dom-info [--all-scans] [--interval-ms 50..10000]\n"
          << "       video-dom-info --machine [--interval-ms 50..1000]\n"
          << "Keep Chrome or Edge in the foreground while the probe runs.\n"
          << "Machine mode stages a unique selection from one complete census and authorizes it "
             "only after an exact cached-object refresh on the next tick.\n"
          << "Human diagnostics retain the two-scan semantic display filter.\n"
          << "--machine emits SUNSHINE_VIDEO_DOM_V1/V3/V4 TSV records and diagnostic notes on stdout.\n"
          << "--trace adds one line per census on stderr: how it ended, and the source line of each failed step.\n";
        return std::nullopt;
      } else {
        std::cerr << "Unknown option: " << argument << '\n';
        return std::nullopt;
      }
    }
    if (options.machine && options.all_scans) {
      std::cerr << "--machine and --all-scans cannot be combined\n";
      return std::nullopt;
    }
    if (options.machine) {
      if (!options.interval_explicit) {
        options.interval = 100ms;
      }
      if (options.interval > 1000ms) {
        std::cerr << "--machine interval must not exceed 1000 ms\n";
        return std::nullopt;
      }
    } else if (options.interval < 1000ms) {
      std::cerr << "human diagnostic interval must be at least 1000 ms\n";
      return std::nullopt;
    }
    return options;
  }

  struct machine_record_t {
    std::string_view status {"warming"};
    std::uintptr_t window {};
    DWORD process_id {};
    LONG document_unique_id {};
    LONG video_unique_id {};
    probe::rect_t rect {};
    long media_id = -1;
    std::string_view media_cause {};
    probe::rect_t browser_client {};
    bool clipped {};
    probe::rect_t picture {};
    bool embedded_document {};  // IA2-only evidence. Never sent in a machine record.

    [[nodiscard]] bool operator==(const machine_record_t &) const = default;
  };

  [[nodiscard]] machine_record_t invalid_machine_record(std::string_view status) {
    return {.status = status};
  }

  [[nodiscard]] bool bridge_running(DWORD pid) {
    std::array<wchar_t, 4096> helper {}, bridge {};
    const auto length = GetModuleFileNameW(nullptr, helper.data(), helper.size());
    if (!length || length >= helper.size()) return false;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    DWORD size = static_cast<DWORD>(bridge.size());
    const BOOL success = QueryFullProcessImageNameW(process, 0, bridge.data(), &size);
    CloseHandle(process);
    const auto expected = std::filesystem::path(helper.data()).parent_path() / L"sunshine-video-bridge.exe";
    return success && _wcsicmp(expected.c_str(), bridge.data()) == 0;
  }

  std::string extension_miss_note(const probe::extension::selection_detail_t &detail) {
    if (!extension.fresh()) return std::string(extension.loss_reason());
    std::ostringstream message;
    message << detail.reason;
    const auto size = [&](std::string_view label, probe::rect_t box) {
      if (probe::rect_valid(box)) message << ' ' << label << '=' << box.right - box.left << 'x' << box.bottom - box.top;
    };
    size("element", detail.player);
    size("visible", detail.visible);
    size("iframe", detail.frame);
    size("overlap", detail.overlap);
    size("viewport", detail.viewport);
    size("client", detail.client);
    return message.str();
  }

  // Native reports contain no trusted screen origin. Resolve the visible
  // renderer under the current physical browser client on every poll.
  [[nodiscard]] std::optional<probe::rect_t> extension_viewport(
      const probe::extension::packet_t &packet, const probe::rect_t &client, bool full_monitor) {
    const auto window = reinterpret_cast<HWND>(packet.window);
    return probe::extension::fullscreen_viewport(packet, client, full_monitor) ?
             std::optional {client} : probe::extension::renderer_viewport(window, client, packet);
  }

  [[nodiscard]] std::optional<probe::rect_t> empty_extension_viewport(HWND window, DWORD pid, probe::rect_t client) {
    const auto &packet = extension.packet;
    if (!window || reinterpret_cast<HWND>(packet.window) != window || packet.pid != pid || !extension.fresh() ||
        std::ranges::find(packet.pictures, probe::extension::empty_picture) == packet.pictures.end() ||
        !bridge_running(packet.bridge)) return {};
    return extension_viewport(packet, client, client_fills_monitor(window, client));
  }

  [[nodiscard]] bool empty_extension_player(const machine_record_t &fallback) {
    if (!fallback.window || fallback.media_id >= 0) return false;
    const auto viewport = empty_extension_viewport(
      reinterpret_cast<HWND>(fallback.window), fallback.process_id, fallback.browser_client);
    return viewport && probe::extension::matches_empty_player(
      extension.packet, fallback.browser_client, *viewport, fallback.rect, fallback.embedded_document);
  }

  // A challenger must pass the same browser, bridge and viewport checks as
  // publication before it can displace another window's binding.
  [[nodiscard]] std::optional<machine_record_t> validated_extension_record(
      const probe::extension::packet_t &packet, probe::extension::selection_detail_t &detail) {
    const auto window = reinterpret_cast<HWND>(packet.window);
    DWORD pid = 0;
    const auto client = foreground_client_rect(window);
    if (!client || !supported_browser(process_name_for_window(window, pid)) ||
        pid != packet.pid || !bridge_running(packet.bridge)) {
      detail.reason = "browser-window-unavailable";
      return {};
    }
    const bool full_monitor = client_fills_monitor(window, *client);
    const auto viewport = extension_viewport(packet, *client, full_monitor);
    if (!viewport || !probe::rect_contains_with_tolerance(*client, *viewport, 1)) {
      detail.reason = "viewport-mismatch";
      detail.viewport = {0, 0, packet.width, packet.height};
      detail.client = *client;
      return {};
    }
    const auto selected = probe::extension::select(packet, *client, *viewport, full_monitor, &detail);
    if (!browser_unchanged(window, pid, *client)) {
      detail.reason = "foreground-transition";
      return {};
    }
    if (detail.known_clipped_player) return invalid_machine_record("no-video");
    if (!selected) return {};
    return machine_record_t {
      .status = selected->cause == "buffering" ?
                  (selected->fullscreen ? "buffering-fullscreen" : "buffering") :
                  (selected->fullscreen ? "ok-fullscreen" : "ok"),
      .window = packet.window,
      .process_id = pid,
      .document_unique_id = packet.document,
      .video_unique_id = selected->id,
      .rect = selected->rect,
      .media_id = selected->media_id,
      .media_cause = selected->cause,
      .browser_client = *client,
      .clipped = selected->clipped,
      .picture = selected->picture
    };
  }

  [[nodiscard]] bool uncovered_player(HWND window, const probe::rect_t &rect) {
    const RECT bounds {rect.left, rect.top, rect.right, rect.bottom};
    return platf::picture_visibility::uncovered(window, bounds, nullptr, bounds);
  }

  [[nodiscard]] bool can_take_over(const probe::extension::packet_t &packet) {
    probe::extension::selection_detail_t detail;
    const auto record = validated_extension_record(packet, detail);
    const auto window = reinterpret_cast<HWND>(packet.window);
    return record && record->window && window == GetForegroundWindow() && uncovered_player(window, record->rect);
  }

  [[nodiscard]] std::optional<machine_record_t> extension_record(probe::extension::selection_detail_t &detail) {
    if (!extension.fresh()) return {};
    const auto packet = extension.packet;
    const auto record = validated_extension_record(packet, detail);
    if (!extension.fresh()) return {};
    if (record && !extension.can_publish(record->rect, uncovered_player, [](HWND focused) {
          DWORD pid {};
          return supported_browser(process_name_for_window(focused, pid));
        })) {
      // The focused browser may only have an embedded player. Its census
      // must not be interrupted by another heartbeat from the covered page.
      if (browser_owner.window == reinterpret_cast<HWND>(packet.window)) browser_owner = {};
      detail.reason = "covered";
      return {};
    }
    return record;
  }

  [[nodiscard]] machine_record_t machine_record_for_result(
    const scan_result_t &result
  ) {
    switch (result.status) {
      case scan_status_e::no_foreground_window:
        return invalid_machine_record("no-foreground");
      case scan_status_e::unsupported_foreground:
        return invalid_machine_record("unsupported");
      case scan_status_e::unavailable_window:
        return invalid_machine_record("unavailable");
      case scan_status_e::accessibility_unavailable:
        return invalid_machine_record("accessibility");
      case scan_status_e::warming_up:
        return invalid_machine_record("warming");
      case scan_status_e::traversal_incomplete:
        return invalid_machine_record("incomplete");
      case scan_status_e::foreground_changed:
        return invalid_machine_record("changed");
      case scan_status_e::ok:
        break;
    }
    if (result.selection.reason == probe::selection_reason_e::ambiguous) {
      return invalid_machine_record("ambiguous");
    }
    if (!result.selection.index || *result.selection.index >= result.candidates.size()) {
      return invalid_machine_record("no-video");
    }
    const auto &candidate = result.candidates[*result.selection.index];
    const auto authority_rect = candidate_authority_rect(result, candidate, result.selection.reason);
    if (!authority_rect ||
        result.window == nullptr || result.process_id == 0 ||
        candidate.document_unique_id == 0 || candidate.geometry.unique_id == 0) {
      return invalid_machine_record("incomplete");
    }
    return {
      .status = result.selection.reason == probe::selection_reason_e::fullscreen ?
                  "ok-fullscreen" :
                  "ok",
      .window = reinterpret_cast<std::uintptr_t>(result.window),
      .process_id = result.process_id,
      .document_unique_id = candidate.document_unique_id,
      .video_unique_id = candidate.geometry.unique_id,
      .rect = *authority_rect,
      .browser_client = result.client_rect,
      .clipped = result.selection.reason != probe::selection_reason_e::fullscreen &&
                 !probe::rect_contains_with_tolerance(*authority_rect, candidate.geometry.element_rect, 1),
      .embedded_document = candidate.path.embedded_document,
    };
  }

  [[nodiscard]] machine_record_t machine_record_for_cache(
    const cached_selection_t &cached
  ) {
    return {
      .status = cached.fullscreen ? "ok-fullscreen" : "ok",
      .window = reinterpret_cast<std::uintptr_t>(cached.window),
      .process_id = cached.process_id,
      .document_unique_id = cached.document_unique_id,
      .video_unique_id = cached.video_unique_id,
      .rect = cached.visible_rect,
      .browser_client = cached.client_rect,
      .clipped = !cached.fullscreen && !probe::rect_contains_with_tolerance(cached.visible_rect, cached.element_rect, 1),
      .embedded_document = cached.path.embedded_document,
    };
  }

  // Why a census that published no video found none, for the host's log: how the walk ended,
  // how far it got, the source lines of its failed steps, and the video it chose if any. The
  // key leaves out what changes from census to census (time, node count) so that one cause is
  // sent once, not every second.
  struct census_note_t {
    std::string key;
    std::string text;
  };

  [[nodiscard]] census_note_t census_note(const scan_result_t &result, std::string_view published) {
    std::ostringstream key;
    key << "census " << status_name(result.status) << " published=" << published;
    if (result.selection.reason == probe::selection_reason_e::clipped_strip) {
      key << " skipped=clipped-strip";
    }
    if (*result.stopped) {
      key << " stopped=" << result.stopped;
    }
    if (!result.error_lines.empty()) {
      key << " failed-steps=";
      for (const auto &[line, count] : result.error_lines) {
        key << line << ' ';
      }
    }
    if (result.selection.index && *result.selection.index < result.candidates.size()) {
      const auto &chosen = result.candidates[*result.selection.index].geometry;
      key << " video=" << rect_string(chosen.visible_rect) << " in-window=" << rect_string(result.client_rect)
          << " credible=" << chosen.credible_size << " contained=" << chosen.fully_contained;
    } else {
      key << " videos=" << result.candidates.size();
    }
    std::ostringstream text;
    text << key.str() << " nodes=" << result.visited_nodes << " ms=" << result.elapsed.count() / 1000
         << " small-leaves=" << result.small_leaves << " document-retries=" << result.document_retries;
    if (result.settle_used) {
      text << " settle-ms=" << probe::parent_settle_delay.count();
    }
    auto clean = [](std::string value) {
      for (auto &c : value) {
        if (c < 0x20 || c > 0x7e) {
          c = ' ';
        }
      }
      value.resize(std::min<std::size_t>(value.size(), 400));
      return value;
    };
    return {clean(key.str()), clean(text.str())};
  }

  // A note is a line of its own beside the records: it carries no sequence and no authority.
  void print_machine_note(const std::string &text) {
    std::cout << "SUNSHINE_VIDEO_DOM_NOTE\t" << text << '\n' << std::flush;
  }

  void print_machine_record(std::uint64_t sequence, const machine_record_t &record) {
    const bool with_picture = probe::rect_valid(record.picture);
    std::cout << (with_picture ? "SUNSHINE_VIDEO_DOM_V4\t" :
                  record.window ? "SUNSHINE_VIDEO_DOM_V3\t" : "SUNSHINE_VIDEO_DOM_V1\t") << sequence
              << '\t' << record.status
              << '\t' << record.window
              << '\t' << record.process_id
              << '\t' << record.document_unique_id
              << '\t' << record.video_unique_id
              << '\t' << record.rect.left
              << '\t' << record.rect.top
              << '\t' << record.rect.right
              << '\t' << record.rect.bottom;
    if (record.window) {
      const auto &client = record.browser_client;
      if (record.media_id >= 0) std::cout << '\t' << record.media_id;
      else std::cout << "\tia2";
      std::cout << '\t' << client.left << '\t' << client.top
                << '\t' << client.right << '\t' << client.bottom << '\t' << (record.clipped ? 1 : 0);
      if (with_picture) {
        std::cout << '\t' << record.picture.left << '\t' << record.picture.top
                  << '\t' << record.picture.right << '\t' << record.picture.bottom;
      }
    }
    std::cout << '\n' << std::flush;
  }

  int run_human(const options_t &options) {
    std::cout
      << "This human mode is diagnostics only; production uses --machine.\n"
      << "Switch to a Chrome or Edge window. Press Ctrl+C to stop.\n";

    std::string last_fingerprint;
    std::string pending_semantic_fingerprint;
    unsigned stable_ready_scans = 0;
    auto last_report = std::chrono::steady_clock::time_point {};
    do {
      pump_messages();
      auto result = scan_foreground([](const auto &, const auto &) { return true; });
      const auto tentative_selection = select_video(result);
      if (result.status == scan_status_e::warming_up && result.extended_properties_ready) {
        const auto current_semantics = semantic_fingerprint(result, tentative_selection);
        if (current_semantics == pending_semantic_fingerprint) {
          ++stable_ready_scans;
        } else {
          pending_semantic_fingerprint = current_semantics;
          stable_ready_scans = 1;
        }
        if (stable_ready_scans >= 2) {
          result.status = scan_status_e::ok;
        }
      } else {
        pending_semantic_fingerprint.clear();
        stable_ready_scans = 0;
      }

      if (result.status == scan_status_e::ok) {
        result.selection = tentative_selection;
      }
      const auto fingerprint = scan_fingerprint(result);
      const auto now = std::chrono::steady_clock::now();
      const bool changed = fingerprint != last_fingerprint;
      const bool heartbeat = now - last_report >= 5s;
      if (options.all_scans || changed || heartbeat) {
        print_scan(result, !changed && !options.all_scans);
        last_report = now;
      }
      last_fingerprint = fingerprint;
      std::this_thread::sleep_for(options.interval);
    } while (keep_running.load(std::memory_order_relaxed));
    return 0;
  }

  observed_candidate_t observe_candidate(
    IAccessible *accessible,
    const LONG unique_id,
    const DWORD state,
    const probe::rect_t &element_rect,
    const std::optional<document_context_t> &document,
    const probe::rect_t &client_rect
  ) {
    constexpr DWORD unavailable_states =
      STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN;
    const auto visible_rect = document ?
                                probe::windowed_video_viewport(client_rect, document->rect, element_rect) :
                                std::nullopt;
    const bool state_available = (state & unavailable_states) == 0;
    observed_candidate_t candidate;
    candidate.geometry.unique_id = unique_id;
    candidate.geometry.element_rect = element_rect;
    candidate.geometry.visible_rect = visible_rect.value_or(probe::rect_t {});
    candidate.geometry.available =
      state_available && visible_rect.has_value() && document && document->state_available;
    candidate.geometry.fully_contained =
      document &&
      probe::clip_if_within_tolerance(client_rect, element_rect, coordinate_rounding_tolerance).has_value() &&
      probe::clip_if_within_tolerance(document->rect, element_rect, coordinate_rounding_tolerance).has_value();
    candidate.geometry.credible_size = probe::credible_video_extent(element_rect, client_rect);
    candidate.geometry.fullscreen_available = probe::fullscreen_semantic_available(
      state_available,
      document.has_value(),
      document && document->state_available
    );
    candidate.state = state;
    candidate.document_unique_id = document ? document->unique_id : 0;
    candidate.document_rect = document ? document->rect : probe::rect_t {};
    candidate.accessible = retain_com(accessible);
    candidate.document_accessible = retain_com(document ? document->accessible : nullptr);
    return candidate;
  }

  [[nodiscard]] std::optional<observed_candidate_t> read_live_player(
    IAccessible *document_object, LONG document_id, IAccessible *video_object, LONG video_id,
    const probe::rect_t &client
  ) {
    const auto document = snapshot_accessible(document_object, document_id, true, false);
    const auto video = snapshot_accessible(video_object, video_id, false, true);
    if (!document || !video) return std::nullopt;
    const document_context_t context {
      .unique_id = document->unique_id,
      .rect = document->rect,
      .state_available = true,  // snapshot_accessible() accepts no other.
      .accessible = document_object,
    };
    return observe_candidate(video_object, video->unique_id, video->state, video->rect, context, client);
  }

  // A checkpoint can verify a player after the walk already passed it. Read
  // that candidate again from the census handles before ranking every player.
  void resample_censused_player(scan_result_t &result, const cached_selection_t &verified) {
    if (verified.phase != probe::cached_selection_phase_e::established || verified.fullscreen ||
        verified.window != result.window || verified.process_id != result.process_id ||
        verified.client_rect != result.client_rect) return;
    for (auto &candidate : result.candidates) {
      if (!probe::needs_player_resample(candidate.geometry, candidate.document_unique_id,
                                       verified.document_unique_id, verified.video_unique_id,
                                       verified.element_rect, verified.visible_rect)) continue;
      auto live = read_live_player(candidate.document_accessible.get(), candidate.document_unique_id,
                                   candidate.accessible.get(), candidate.geometry.unique_id, result.client_rect);
      if (!live) return;
      if (browser_root() != result.window || !browser_unchanged(result.window, result.process_id, result.client_rect)) {
        result.status = scan_status_e::foreground_changed;
        return;
      }
      live->path = std::move(candidate.path);
      candidate = std::move(*live);
      return;
    }
  }

  // The window the helper had a video in is in front again, or was moved or resized, and its page
  // is most likely the one it was. The retained document and video objects are asked again: if
  // they are the same available objects, the selection is staged from them as a census stages
  // it, with the geometry they have now. Like every staged selection it is published only after
  // the next tick's exact refresh, and the caller has a census follow at once as its audit, which
  // revokes it if the page has since gained a second video.
  [[nodiscard]] std::optional<cached_selection_t> restage_remembered_selection(const cached_selection_t &old) {
    if (browser_root() != old.window || !window_available(old.window)) {
      return std::nullopt;
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(old.window, &process_id);
    const auto client = foreground_client_rect(old.window);
    if (process_id != old.process_id || !client) {
      return std::nullopt;
    }
    auto player = read_live_player(old.document_accessible.get(), old.document_unique_id,
                                   old.accessible.get(), old.video_unique_id, *client);
    if (!player) {
      return std::nullopt;
    }
    scan_result_t result;
    result.status = scan_status_e::warming_up;
    result.extended_properties_ready = true;
    result.window = old.window;
    result.process_id = process_id;
    result.client_rect = *client;
    result.client_fills_monitor = client_fills_monitor(old.window, *client);
    result.candidates.push_back(std::move(*player));
    const auto selection = select_video(result);
    auto staged = cache_complete_ready_selection(
      result,
      selection,
      semantic_fingerprint(result, selection),
      probe::cached_selection_phase_e::provisional
    );
    if (staged) {
      staged->path = old.path;
      staged->established_once = true;
      staged->restages = old.restages + 1u;
    }
    return staged;
  }

  // Reopen just one branch from the current browser root. A hidden tab's
  // still-responsive COM objects cannot satisfy this lookup.
  [[nodiscard]] com_ptr_t<IAccessible> child_at(IAccessible *parent, LONG index) {
    VARIANT child {};
    LONG count = 0;
    com_ptr_t<IAccessible> result;
    if (AccessibleChildren(parent, index, 1, &child, &count) == S_OK && count == 1) {
      if (child.vt == VT_DISPATCH) {
        result = accessible_from_dispatch(child.pdispVal).object;
      } else if (child.vt == VT_I4) {
        IDispatch *dispatch = nullptr;
        if (parent->get_accChild(child, &dispatch) == S_OK) {
          result = accessible_from_dispatch(dispatch).object;
        }
        if (dispatch) {
          dispatch->Release();
        }
      }
    }
    VariantClear(&child);
    return result;
  }

  [[nodiscard]] std::optional<cached_selection_t> stage_known_video(
    const probe::tab_history_t &history, HWND window, LONG outgoing, std::uint64_t generation,
    const cached_selection_t *required = nullptr, const probe::scroll_lookup_t *scroll = nullptr
  ) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const auto client = foreground_client_rect(window);
    if (!client || !pid || browser_root() != window || !window_available(window)) {
      return std::nullopt;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto current = [&]() {
      pump_messages();
      return foreground_change_generation.load(std::memory_order_relaxed) == generation &&
             std::chrono::steady_clock::now() - start < 50ms;
    };
    std::optional<cached_selection_t> staged;
    const auto try_path = [&](const probe::tab_hint_t &hint) {
      // A broken COM handle during a same-page load may be reopened only
      // for the precise player that was established before the interruption.
      if (required && (required->process_id != pid ||
                       !probe::remembered_selection_survives_census(required->document_unique_id,
                                                                  required->video_unique_id,
                                                                  hint.document, hint.video))) {
        return false;
      }
      if (!current()) {
        return false;
      }
      IAccessible *raw = nullptr;
      const auto status = AccessibleObjectFromWindow(window, OBJID_CLIENT, IID_IAccessible,
                                                     reinterpret_cast<void **>(&raw));
      com_ptr_t<IAccessible> node {raw};
      if (status != S_OK || !node) {
        return false;
      }
      cached_selection_t live;
      live.window = window;
      live.process_id = pid;
      live.document_unique_id = hint.document;
      live.video_unique_id = hint.video;
      for (std::size_t i = 0; i < hint.path.children.size(); ++i) {
        if (!current()) {
          return false;
        }
        node = child_at(node.get(), hint.path.children[i]);
        if (!node) {
          return false;
        }
        if (i + 1 == hint.path.document_depth) {
          auto ia2 = query_ia2(node.get());
          LONG id = 0;
          if (!ia2.object || ia2.object->get_uniqueID(&id) != S_OK || id != hint.document) {
            return false;
          }
          live.document_accessible = retain_com(node.get());
        }
      }
      live.accessible = std::move(node);
      live.path = hint.path;
      auto candidate = restage_remembered_selection(live);
      // A scroll lookup has no old viewport. Both IDs and the fresh client
      // still have to match, and the next tick must read these bounds again.
      if (!candidate || !current()) return false;
      const auto matches = [&](const auto &lookup) {
        return lookup.matches(candidate->document_unique_id, candidate->video_unique_id, candidate->client_rect,
                              candidate->visible_rect, candidate->fullscreen);
      };
      if (scroll ? !matches(*scroll) : !matches(hint)) {
        return false;
      }
      // Only a same-page recovery has continuity with the previous player.
      candidate->established_once = required != nullptr;
      if (required) {
        candidate->restages = required->restages + 1u;
      }
      staged = std::move(candidate);
      return true;
    };
    const auto handle = reinterpret_cast<std::uintptr_t>(window);
    if (scroll) {
      if (scroll->same_root(handle, pid, *client)) try_path(scroll->hint);
    } else {
      history.find(handle, pid, outgoing, *client, start - remembered_selection_lifetime, try_path);
    }
    return staged;
  }

  int run_machine(const options_t &options) {
    if (!extension.start(can_take_over)) {
      print_machine_note("extension receiver unavailable, using accessibility");
    }
    bool extension_active = false;
    std::optional<std::chrono::steady_clock::time_point> viewport_retry_until;
    std::optional<ULONGLONG> loading_since;
    bool reported_extension_miss = false;
    std::optional<cached_selection_t> cached;
    probe::tab_history_t tab_history;
    probe::scroll_lookup_t scroll_lookup;
    LONG last_published_document = 0;
    std::optional<DWORD> tab_switch_time;
    std::optional<probe::player_retry_t> staged_retry;
    // The selection last dropped for a foreground or geometry change, or a refresh that failed:
    // staged again, without a census, when its window is in front. See
    // restage_remembered_selection().
    struct remembered_t {
      cached_selection_t selection;
      std::chrono::steady_clock::time_point at;
      probe::player_retry_t retry;
    };
    std::vector<remembered_t> remembered;  // One for each of the last few windows.
    const auto forget_window = [&](const HWND window) {
      std::erase_if(remembered, [&](const remembered_t &entry) {
        return entry.selection.window == window;
      });
    };
    const auto set_aside = [&](std::uint64_t retry_generation = 0) {
      if (cached && probe::selection_worth_remembering(cached->established_once, cached->restages)) {
        forget_window(cached->window);
        if (remembered.size() >= maximum_remembered_selections) {
          remembered.erase(remembered.begin());
        }
        const auto now = std::chrono::steady_clock::now();
        // A failed second observation must not extend the recovery budget.
        const auto retry = staged_retry && staged_retry->generation == retry_generation ?
                             *staged_retry : probe::player_retry_t {retry_generation, now};
        remembered.push_back({std::move(*cached), now, retry});
      }
      staged_retry.reset();
      cached.reset();
    };
    const auto note_phase = [&]() {
      if (cached && cached->phase == probe::cached_selection_phase_e::established) {
        cached->established_once = true;
        cached->restages = 0u;
      }
    };
    unsigned cold_warmup_scans = 0;
    bool provider_retry_used = false;
    machine_record_t current = invalid_machine_record("warming");
    machine_record_t last_emitted = invalid_machine_record("changed");
    std::uint64_t sequence = 0;
    auto last_emit = std::chrono::steady_clock::time_point {};
    std::string last_note_key;
    auto last_note = std::chrono::steady_clock::time_point {};
    auto next_full_scan = std::chrono::steady_clock::now();
    auto last_full_scan = std::chrono::steady_clock::time_point {};
    probe::census_schedule_t scan_schedule;
    auto observed_foreground_generation = foreground_change_generation.load(
      std::memory_order_relaxed
    );
    auto observed_object_generation = object_change_generation.load(
      std::memory_order_relaxed
    );

    auto publish = [&](machine_record_t record, bool force = false) {
      // A COM call may have pumped a page change since the last validation.
      if (page_change) {
        record = invalid_machine_record("changed");
      } else if (empty_extension_player(record)) {
        record = invalid_machine_record("no-video");
      }
      const auto now = std::chrono::steady_clock::now();
      current = record;
      if (record.window && record.process_id && record.video_unique_id) {
        const auto &r = record.rect;
        browser_owner = {reinterpret_cast<HWND>(record.window), record.process_id,
                         {r.left, r.top, r.right, r.bottom}, now + 2500ms};
      } else if (record.status == "no-video" &&
                 scroll_lookup.active(foreground_change_generation.load(std::memory_order_relaxed), now)) {
        // Keep querying this unfocused browser without retaining any rectangle.
        // Repeated empty reports cannot extend the original lookup deadline.
        browser_owner = {reinterpret_cast<HWND>(scroll_lookup.hint.window), scroll_lookup.hint.process, {}, scroll_lookup.expires};
      } else if (record.status == "no-video" || record.status == "ambiguous" ||
                 record.status == "unavailable" || record.status == "unsupported") {
        browser_owner = {};
      }
      // A full audit can discover competing players without changing the
      // emitted winner. Update its path and ranking even on a quiet heartbeat.
      if (current.document_unique_id && cached && cached->phase == probe::cached_selection_phase_e::established &&
          !cached->path.children.empty()) {
        tab_history.remember({
          current.window, current.process_id, current.document_unique_id, current.video_unique_id,
          cached->client_rect, current.rect, cached->fullscreen, std::move(cached->path), now
        });
      }
      if (force || current != last_emitted ||
          now - last_emit >= machine_heartbeat_interval) {
        print_machine_record(++sequence, current);
        if (current.document_unique_id && cached &&
            cached->phase == probe::cached_selection_phase_e::established) {
          last_published_document = current.document_unique_id;
          if (staged_retry) {
            print_machine_note("same-page player verified attempts=" + std::to_string(staged_retry->attempts) +
                               " recovery_ms=" + std::to_string(
                                 std::chrono::duration_cast<std::chrono::milliseconds>(now - staged_retry->started).count()));
            staged_retry.reset();
          }
          if (tab_switch_time) {
            print_machine_note("returning tab verified event_age_ms=" + std::to_string(GetTickCount() - *tab_switch_time));
            tab_switch_time.reset();
          }
        }
        last_emitted = current;
        last_emit = now;
        // The records go to the host that started this helper. Once it no longer reads them it
        // has ended, however it ended, and a helper nobody reads has no reason to go on walking
        // every browser page that comes to the front.
        if (!std::cout) {
          keep_running.store(false, std::memory_order_relaxed);
        }
      }
    };
    // Stages the selection remembered for the window in front again, without a census.
    const auto stage_remembered = [&](const std::vector<observed_candidate_t> *during_census = nullptr) {
      std::erase_if(remembered, [](const remembered_t &entry) {
        return std::chrono::steady_clock::now() - entry.at > remembered_selection_lifetime;
      });
      const HWND root = browser_root();
      const auto entry = std::find_if(remembered.begin(), remembered.end(), [&](const remembered_t &candidate) {
        return candidate.selection.window == root;
      });
      if (!root || entry == remembered.end()) {
        return false;
      }
      const auto generation = foreground_change_generation.load(std::memory_order_relaxed);
      const bool same_page = entry->retry.generation && entry->retry.generation == generation;
      if (during_census) {
        if (!same_page) return false;
        for (const auto &candidate : *during_census) {
          if (!probe::remembered_selection_survives_census(
                entry->selection.document_unique_id, entry->selection.video_unique_id,
                candidate.document_unique_id, candidate.geometry.unique_id)) return false;
        }
      }
      if (same_page && !entry->retry.begin(generation, std::chrono::steady_clock::now())) {
        remembered.erase(entry);
        return false;
      }
      auto staged = restage_remembered_selection(entry->selection);
      if (same_page) {
        if (!staged) {
          staged = stage_known_video(tab_history, root, 0, generation, &entry->selection);
        }
        pump_messages();
        if (!entry->retry.current(foreground_change_generation.load(std::memory_order_relaxed),
                                  std::chrono::steady_clock::now())) {
          remembered.erase(entry);
          return false;
        }
        if (!staged) {
          // The DOM is still changing. Leave the census running and try
          // this identity again at its next checkpoint.
          return false;
        }
        staged_retry = entry->retry;
      }
      remembered.erase(entry);
      if (!staged) {
        return false;
      }
      cached = std::move(staged);
      // The census that audits it follows the exact refresh of the next tick.
      next_full_scan = std::chrono::steady_clock::now();
      if (options.trace) {
        std::cerr << "staged again without a census" << std::endl;
      }
      return true;
    };
    const auto stage_scroll_return = [&]() {
      const auto generation = foreground_change_generation.load(std::memory_order_relaxed);
      if (cached || !scroll_lookup.hint.window ||
          !scroll_lookup.due(generation, object_change_generation.load(std::memory_order_relaxed),
                             std::chrono::steady_clock::now())) {
        return false;
      }
      const auto root = reinterpret_cast<HWND>(scroll_lookup.hint.window);
      auto staged = stage_known_video(tab_history, root, 0, generation, nullptr, &scroll_lookup);
      if (!staged || page_change || extension.dirty ||
          !scroll_lookup.active(foreground_change_generation.load(std::memory_order_relaxed), std::chrono::steady_clock::now())) {
        return false;
      }
      scroll_lookup = {};
      cached = std::move(staged);
      next_full_scan = std::chrono::steady_clock::now();
      print_machine_note("scroll return located, verifying current bounds");
      return true;
    };
    // Process tab changes during the ordinary tick delay. Other WinEvents
    // cannot accelerate provisional promotion or cause a busy refresh loop.
    const auto wait_for_tick = [&](bool retry_player = false) {
      const auto deadline = std::chrono::steady_clock::now() + (retry_player ? 20ms : options.interval);
      while (!page_change && !extension.dirty && keep_running.load(std::memory_order_relaxed)) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining <= 0ms ||
            MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(remaining.count()), QS_ALLINPUT, MWMO_INPUTAVAILABLE) != WAIT_OBJECT_0) {
          break;
        }
        pump_messages();
      }
    };
    publish(current, true);

    while (keep_running.load(std::memory_order_relaxed)) {
      pump_messages();
      const auto foreground_generation = foreground_change_generation.load(
        std::memory_order_relaxed
      );
      if (extension.dirty || extension_active) {
        extension.dirty = false;
        probe::extension::selection_detail_t detail;
        const auto report = extension_record(detail);
        // Window and top-layer geometry can change in either order. Revoke
        // the old bounds immediately and give the next resize sample a short,
        // bounded opportunity before starting an accessibility census.
        if (extension_active && !page_change && !report && detail.reason == "viewport-mismatch" && extension.fresh()) {
          const auto now = std::chrono::steady_clock::now();
          if (!viewport_retry_until) {
            viewport_retry_until = now + 120ms;
            publish(invalid_machine_record("changed"), true);
            print_machine_note("extension awaiting " + extension_miss_note(detail));
          }
          if (now < *viewport_retry_until) {
            wait_for_tick(true);
            continue;
          }
        }
        viewport_retry_until.reset();
        if (report && !page_change) {
          scroll_lookup = {};
          if (!extension_active || monitored_window_value.load(std::memory_order_relaxed) != extension.packet.window) {
            cached.reset();
            staged_retry.reset();
            tab_switch_time.reset();
            forget_window(reinterpret_cast<HWND>(extension.packet.window));
            monitored_window_value.store(extension.packet.window, std::memory_order_relaxed);
            observed_foreground_generation = foreground_generation;
            publish(invalid_machine_record("changed"), true);
          }
          const bool same_player = extension_active && report->window == current.window &&
                                   report->document_unique_id == current.document_unique_id &&
                                   report->video_unique_id == current.video_unique_id;
          if (detail.known_clipped_player) {
            // Keep listening for scroll updates but grant no rectangle or
            // subtitle permission for a thin strip, matte or poster.
            if (!extension_active || current.status != "no-video") {
              print_machine_note("extension player outside usable area reason=" + extension_miss_note(detail));
            }
            loading_since.reset();
          } else if (!same_player || report->media_id != current.media_id || report->status != current.status) {
            const auto sent = extension.packet.sent_ms;
            std::string note = report->media_cause == "buffering" ? "extension player buffering" :
                               report->media_id == 0 ? "extension player loading" : "extension video verified";
            note += " delivery_ms=" + std::to_string(GetTickCount64() - sent) +
                    " media=" + std::to_string(report->media_id) +
                    " document=" + std::to_string(report->document_unique_id) +
                    " player=" + std::to_string(report->video_unique_id) +
                    " cause=" + std::string(report->media_cause) + " status=" + std::string(report->status);
            if (probe::rect_valid(report->picture)) {
              note += " picture=" + rect_string(report->picture);
            }
            if (same_player && loading_since && sent >= *loading_since && report->media_id > 0) {
              note += " loading_ms=" + std::to_string(sent - *loading_since);
            }
            loading_since.reset();
            if (report->media_id == 0) loading_since = sent;
            print_machine_note(note);
          }
          extension_active = true;
          reported_extension_miss = false;
          publish(*report);
          wait_for_tick();
          continue;
        }
        if (extension_active) {
          extension_active = false;
          publish(invalid_machine_record("changed"), true);
          print_machine_note("extension video released, resuming accessibility reason=" +
                             (page_change ? std::string("page-event") : extension_miss_note(detail)));
          next_full_scan = std::chrono::steady_clock::now();
          provider_retry_used = false;
          cold_warmup_scans = 0;
        } else if (!reported_extension_miss && extension.fresh() && !report) {
          print_machine_note("extension using accessibility reason=" + extension_miss_note(detail));
          reported_extension_miss = true;
        }
        if (report && page_change) extension.dirty = true;
      }
      if (const auto change = std::exchange(page_change, std::nullopt)) {
        scroll_lookup = {};
        // The old document can still answer with valid geometry. Never stage it
        // again from remembered objects, even when the HWND and rectangle match.
        observed_foreground_generation = foreground_generation;
        staged_retry.reset();
        publish(invalid_machine_record("changed"), true);
        const auto reason = change->kind == probe::page_event_e::tab_selected ? "tab-selected" : "renderer-hidden";
        print_machine_note(std::string("page switch reason=") + reason +
                           " event_age_ms=" + std::to_string(GetTickCount() - change->time));
        if (cached && cached->window == change->root) {
          cached.reset();
        } else {
          set_aside();
        }
        forget_window(change->root);
        cold_warmup_scans = 0;
        provider_retry_used = false;
        next_full_scan = std::chrono::steady_clock::now();
        tab_switch_time.reset();
        cached = stage_known_video(tab_history, change->root, last_published_document, foreground_generation);
        if (cached) {
          // Run the next exact refresh immediately, then publish before
          // starting the normal full-page audit below.
          tab_switch_time = change->time;
        }
        continue;
      }
      if (foreground_generation != observed_foreground_generation) {
        scroll_lookup = {};
        tab_switch_time.reset();
        observed_foreground_generation = foreground_generation;
        observed_object_generation = object_change_generation.load(
          std::memory_order_relaxed
        );
        set_aside();
        cold_warmup_scans = 0;
        provider_retry_used = false;
        next_full_scan = std::chrono::steady_clock::now();
        publish(invalid_machine_record("changed"), true);
        wait_for_tick();
        continue;
      }

      if (stage_scroll_return()) {
        continue;
      }
      if (!cached && !remembered.empty() && stage_remembered()) {
        publish(invalid_machine_record("warming"));
        if (!staged_retry) {
          wait_for_tick();
        }
        continue;
      }
      // Reopening an inaccessible player can pump a tab or focus change.
      // Handle that event before starting a potentially long new scan.
      if (foreground_change_generation.load(std::memory_order_relaxed) != foreground_generation) {
        continue;
      }

      const auto now = std::chrono::steady_clock::now();
      const auto object_generation = object_change_generation.load(
        std::memory_order_relaxed
      );
      const auto tick_event_policy = probe::machine_event_policy(
        {
          .foreground = observed_foreground_generation,
          .object = observed_object_generation,
        },
        {
          .foreground = foreground_generation,
          .object = object_generation,
        }
      );
      observed_object_generation = object_generation;
      if (tick_event_policy.request_follow_up_audit) {
        const auto earliest_event_audit =
          last_full_scan.time_since_epoch().count() == 0 ?
            now : std::max(now, last_full_scan + scan_schedule.on_activity);
        next_full_scan = std::min(next_full_scan, earliest_event_audit);
      }
      if (cached) {
        const auto refreshed = refresh_outcome(*cached);
        const auto refresh_policy = probe::cached_refresh_policy(
          cached->phase,
          refreshed == probe::cached_refresh_e::matches,
          tick_event_policy
        );
        if (!refresh_policy.retain_selection) {
          tab_switch_time.reset();
          const bool restage_now = probe::restage_in_failing_tick(
            refreshed, tick_event_policy, cached->established_once, cached->restages
          );
          const bool retry_player = probe::selection_worth_remembering(cached->established_once, cached->restages);
          set_aside(foreground_generation);
          next_full_scan = now;
          publish(invalid_machine_record("changed"), true);
          if (restage_now) {
            // The page only moved the video. What was just set aside is staged again at once and
            // stays unpublished: the next tick must read the same geometry before `ok`.
            stage_remembered();
          }
          if (!staged_retry) {
            wait_for_tick(retry_player);
          }
          continue;
        }
        cached->phase = refresh_policy.next_phase;
        note_phase();
        current = refresh_policy.publish_ok ?
                    machine_record_for_cache(*cached) :
                    invalid_machine_record("warming");
        if (now < next_full_scan) {
          publish(current);
          wait_for_tick();
          continue;
        }
      } else if (now < next_full_scan) {
        publish(current);
        wait_for_tick();
        continue;
      }

      // Starting any census consumes the previous activity retry, including
      // when the new traversal is interrupted or the provider fails.
      scan_schedule = {};
      const auto foreground_generation_before_scan = foreground_change_generation.load(
        std::memory_order_relaxed
      );
      const auto object_generation_before_scan = object_change_generation.load(
        std::memory_order_relaxed
      );
      // A complete tree walk may outlast the heartbeat budget. Checkpoints retain its traversal
      // progress while independently refreshing only existing authority; partial candidates stay
      // private until the complete census and the following tick's exact refresh succeed.
      publish(current, true);
      bool scroll_return = false;
      auto result = scan_foreground([&](const auto &foreground_current, const auto &candidates) {
        if (extension.dirty) {
          probe::extension::selection_detail_t detail;
          if (extension_record(detail)) return false;
          extension.dirty = false;
          if (!reported_extension_miss && extension.fresh()) {
            print_machine_note("extension using accessibility reason=" + extension_miss_note(detail));
            reported_extension_miss = true;
          }
        }
        if (scroll_lookup.hint.window) {
          for (const auto &candidate : candidates) {
            scroll_lookup.observe_candidate(candidate.document_unique_id, candidate.geometry.unique_id);
            if (!scroll_lookup.hint.window) break;
          }
        }
        if (stage_scroll_return()) {
          // The walk started before the player returned. Restart its audit
          // after the independent exact refresh of the newly opened path.
          scroll_return = true;
          return false;
        }
        return probe::service_census_checkpoint([&]() {
          if (!cached && !remembered.empty()) {
            stage_remembered(&candidates);
          }
          if (cached) {
            const auto refresh_policy = probe::cached_refresh_policy(
              cached->phase, refresh_cached_selection(*cached), {}
            );
            if (!refresh_policy.retain_selection) {
              set_aside(foreground_generation_before_scan);
              return invalid_machine_record("changed");
            }
            cached->phase = refresh_policy.next_phase;
            note_phase();
            return refresh_policy.publish_ok ? machine_record_for_cache(*cached) :
                                               invalid_machine_record("warming");
          }
          return invalid_machine_record("warming");
        }, foreground_current, [&](const auto &record) { publish(record); });
      }, true);
      if (scroll_return) continue;
      if (cached && result.status == scan_status_e::warming_up && result.extended_properties_ready) {
        resample_censused_player(result, *cached);
      }
      if (extension.dirty) {
        probe::extension::selection_detail_t detail;
        if (extension_record(detail)) continue;
      }
      if (options.trace) {
        std::cerr << "census status=" << status_name(result.status) << " nodes=" << result.visited_nodes
                  << " candidates=" << result.candidates.size() << " errors=" << result.errors
                  << " ms=" << result.elapsed.count() / 1000 << " vanished=" << result.vanished_nodes
                  << " settled=" << result.settle_used
                  << " stopped=" << result.stopped << " failed-steps=";
        for (const auto &[line, count] : result.error_lines) {
          std::cerr << line << 'x' << count << ' ';
        }
        std::cerr << std::endl;
        for (const auto &note : result.error_notes) {
          std::cerr << "  " << note << std::endl;
        }
        for (const auto &candidate : result.candidates) {
          std::cerr << "  video id=" << candidate.geometry.unique_id << " document=" << candidate.document_unique_id
                    << " element=" << rect_string(candidate.geometry.element_rect) << " visible=" << rect_string(candidate.geometry.visible_rect)
                    << " available=" << candidate.geometry.available << " credible=" << candidate.geometry.credible_size
                    << " contained=" << candidate.geometry.fully_contained << " state=0x" << std::hex << candidate.state << std::dec << std::endl;
        }
      }
      // Successful scans route events before their first checkpoint. Also clear stale routing
      // when the census returned early for an unsupported foreground window.
      monitored_window_value.store(
        reinterpret_cast<std::uintptr_t>(
          result.status == scan_status_e::unsupported_foreground ? nullptr :
                                                                   result.window
        ),
        std::memory_order_relaxed
      );
      pump_messages();
      const auto foreground_generation_after_scan = foreground_change_generation.load(
        std::memory_order_relaxed
      );
      const auto object_generation_after_scan = object_change_generation.load(
        std::memory_order_relaxed
      );
      last_full_scan = std::chrono::steady_clock::now();
      const auto scan_event_policy = probe::machine_event_policy(
        {
          .foreground = foreground_generation_before_scan,
          .object = object_generation_before_scan,
        },
        {
          .foreground = foreground_generation_after_scan,
          .object = object_generation_after_scan,
        }
      );
      if (scan_event_policy.discard_completed_scan) {
        observed_foreground_generation = foreground_generation_after_scan;
        observed_object_generation = object_generation_after_scan;
        set_aside();
        cold_warmup_scans = 0;
        provider_retry_used = false;
        current = invalid_machine_record("changed");
        publish(current, true);
        next_full_scan = std::chrono::steady_clock::now() + options.interval;
        continue;
      }
      const bool object_changed_during_scan =
        scan_event_policy.request_follow_up_audit;

      if (
        result.status == scan_status_e::warming_up &&
        !result.extended_properties_ready
      ) {
        ++cold_warmup_scans;
        if (cold_warmup_scans >= maximum_cold_warmup_scans) {
          // Some Chromium policies/providers never expose extended IA2 properties. Do not keep
          // walking the entire tree every second forever; WinEvents still request an earlier audit.
          result.status = scan_status_e::accessibility_unavailable;
        }
      } else if (result.status == scan_status_e::warming_up) {
        cold_warmup_scans = 0;
      }
      if (result.candidates.size() > 1 && extension.packet.frame_count) {
        if (const auto viewport = empty_extension_viewport(result.window, result.process_id, result.client_rect)) {
          probe::extension::resolve_embedded_replacement(extension.packet, result.client_rect, *viewport, result.candidates);
        }
      }
      const auto tentative_selection = select_video(result);
      const bool ready_observation =
        result.status == scan_status_e::warming_up &&
        result.extended_properties_ready;
      std::string semantics;
      bool staged_provisional = false;
      if (ready_observation) {
        if (!result.candidates.empty() || (scroll_lookup.hint.window &&
            std::find(result.document_ids.begin(), result.document_ids.end(), scroll_lookup.hint.document) == result.document_ids.end())) {
          scroll_lookup = {};
        }
        semantics = semantic_fingerprint(result, tentative_selection);
        result.selection = tentative_selection;
        const bool same_established_selection =
          cached &&
          cached->phase == probe::cached_selection_phase_e::established &&
          semantics == cached->semantic_fingerprint;
        const auto census_policy = probe::complete_census_policy(
          tentative_selection,
          same_established_selection
        );
        if (census_policy.stage_selection) {
          auto replacement = cache_complete_ready_selection(
            result,
            tentative_selection,
            semantics,
            census_policy.phase
          );
          if (!replacement) {
            result.status = scan_status_e::traversal_incomplete;
            result.selection = {};
          } else {
            // The census has chosen. Another video of this window, set aside while the census
            // ran, is forgotten: staged again from memory it would be published as soon as the
            // one chosen here failed its first exact refresh.
            std::erase_if(remembered, [&](const remembered_t &entry) {
              return entry.selection.window == result.window &&
                     !probe::remembered_selection_survives_census(
                       entry.selection.document_unique_id,
                       entry.selection.video_unique_id,
                       replacement->document_unique_id,
                       replacement->video_unique_id
                     );
            });
            cached = std::move(replacement);
            note_phase();
            if (census_policy.publish_ok) {
              // The same established object was authenticated before this census. Replacing its
              // retained COM handles does not reduce its already-established authority.
              result.status = scan_status_e::ok;
            } else {
              // Do not publish from the census alone. The next machine tick must strictly refresh
              // these exact retained objects before this selection becomes authoritative.
              staged_provisional = true;
            }
          }
        } else if (census_policy.revoke_cached_selection) {
          // A complete census is immediately authoritative for fail-closed negative results.
          // Partial or equal-largest candidates are represented as ambiguous by select_video().
          result.status = scan_status_e::ok;
          cached.reset();
          forget_window(result.window);
          // A negative page has no outgoing video. A -> no video -> A must
          // still be able to revalidate A from the live browser root.
          scan_schedule = probe::census_schedule_t::after_negative(
            tentative_selection.reason, last_published_document, result.document_ids
          );
          if (result.candidates.empty() && last_published_document &&
              std::find(result.document_ids.begin(), result.document_ids.end(), last_published_document) != result.document_ids.end()) {
            tab_history.find(reinterpret_cast<std::uintptr_t>(result.window), result.process_id, 0,
                             result.client_rect, last_full_scan - remembered_selection_lifetime, [&](const auto &hint) {
              return hint.document == last_published_document &&
                     scroll_lookup.arm(hint, foreground_generation_after_scan, object_generation_before_scan, last_full_scan);
            });
          }
          tab_history.forget_documents(reinterpret_cast<std::uintptr_t>(result.window), result.document_ids);
          last_published_document = 0;
        } else {
          result.status = scan_status_e::traversal_incomplete;
          result.selection = {};
        }
      }

      bool retained_cache_after_inconclusive_scan = false;
      if (!staged_provisional && result.status != scan_status_e::ok && (
        result.status == scan_status_e::warming_up ||
        result.status == scan_status_e::traversal_incomplete ||
        result.status == scan_status_e::accessibility_unavailable
      )) {
        // A partial census cannot disprove an exact selected DOM object that still independently
        // authenticates. Keep it through transient provider/tree failures and retry the census.
        retained_cache_after_inconclusive_scan =
          cached && refresh_cached_selection(*cached);
        if (!retained_cache_after_inconclusive_scan) {
          set_aside(foreground_generation_before_scan);
        }
      } else if (!staged_provisional && result.status != scan_status_e::ok) {
        // Foreground/window failures invalidate the old browser identity immediately.
        set_aside();
      }

      if (cached &&
          cached->phase == probe::cached_selection_phase_e::established &&
          (result.status == scan_status_e::ok ||
           retained_cache_after_inconclusive_scan)) {
        current = machine_record_for_cache(*cached);
      } else if (cached &&
                 cached->phase == probe::cached_selection_phase_e::provisional &&
                 (staged_provisional || retained_cache_after_inconclusive_scan)) {
        current = invalid_machine_record("warming");
      } else {
        current = machine_record_for_result(result);
      }
      pump_messages();
      const auto foreground_generation_before_publish = foreground_change_generation.load(
        std::memory_order_relaxed
      );
      const auto object_generation_before_publish = object_change_generation.load(
        std::memory_order_relaxed
      );
      const auto publish_event_policy = probe::machine_event_policy(
        {
          .foreground = foreground_generation_after_scan,
          .object = object_generation_after_scan,
        },
        {
          .foreground = foreground_generation_before_publish,
          .object = object_generation_before_publish,
        }
      );
      if (publish_event_policy.discard_completed_scan) {
        observed_foreground_generation = foreground_generation_before_publish;
        observed_object_generation = object_generation_before_publish;
        set_aside();
        cold_warmup_scans = 0;
        provider_retry_used = false;
        publish(invalid_machine_record("changed"), true);
        next_full_scan = std::chrono::steady_clock::now() + options.interval;
        continue;
      }
      const bool object_changed_before_publish =
        publish_event_policy.request_follow_up_audit;
      const bool object_changed_before_observation =
        object_changed_during_scan || object_changed_before_publish;
      observed_object_generation = object_generation_before_publish;
      if (object_changed_before_observation && cached) {
        // Descendant DOM activity is not proof that the selected video changed. In particular,
        // dynamic controls and adverts can emit location/reorder events throughout every full
        // tree walk. Established authority is revalidated here. A newly staged provisional stays
        // internal until the next machine tick; object churn neither promotes nor vetoes it, and
        // the event still requests an earlier full audit below.
        if (cached->phase == probe::cached_selection_phase_e::established) {
          const auto refresh_policy = probe::cached_refresh_policy(
            cached->phase,
            refresh_cached_selection(*cached),
            publish_event_policy
          );
          if (!refresh_policy.retain_selection) {
            set_aside(foreground_generation_before_publish);
            publish(invalid_machine_record("changed"), true);
            next_full_scan = last_full_scan + options.interval;
            wait_for_tick();
            continue;
          }
          cached->phase = refresh_policy.next_phase;
          note_phase();
          current = machine_record_for_cache(*cached);
        }
      }
      if (current.status == "ok" || current.status == "ok-fullscreen" || current.status == "unsupported" ||
          current.status == "no-foreground") {
        last_note_key.clear();
      } else if (result.status != scan_status_e::unsupported_foreground) {
        // The same cause again only every 30 seconds, so that a long failure shows it lasted.
        const auto note = census_note(result, current.status);
        const auto now = std::chrono::steady_clock::now();
        if (note.key != last_note_key || now - last_note >= 30s) {
          print_machine_note(note.text);
          last_note_key = note.key;
          last_note = now;
        }
      }
      publish(current);
      const auto object_generation_after_publish = object_change_generation.load(
        std::memory_order_relaxed
      );
      const bool object_change_observed =
        object_changed_before_observation ||
        object_generation_after_publish != observed_object_generation;
      observed_object_generation = object_generation_after_publish;
      if (staged_provisional || result.status == scan_status_e::ok) {
        provider_retry_used = false;
        // An event that arrived during the audit has already been consumed
        // above. Give it the same deadline as an event on a later tick.
        next_full_scan = last_full_scan + scan_schedule.delay(object_change_observed);
      } else if (retained_cache_after_inconclusive_scan) {
        next_full_scan = last_full_scan + scan_schedule.on_activity;
      } else {
        const auto outcome =
          result.status == scan_status_e::warming_up ?
            probe::uncached_scan_outcome_e::warming_up :
          result.status == scan_status_e::traversal_incomplete && result.provider_failure ?
            probe::uncached_scan_outcome_e::provider_failure :
          result.status == scan_status_e::traversal_incomplete ?
            probe::uncached_scan_outcome_e::traversal_incomplete :
          result.status == scan_status_e::accessibility_unavailable ?
            probe::uncached_scan_outcome_e::accessibility_unavailable :
            probe::uncached_scan_outcome_e::other;
        // One prompt restart after an unrecoverable provider failure. A persistently
        // broken tree keeps the normal cadence until a complete reading or focus change.
        auto retry_delay = probe::uncached_scan_retry_delay(outcome, provider_retry_used);
        if (outcome == probe::uncached_scan_outcome_e::provider_failure) {
          provider_retry_used = true;
        }
        if (object_change_observed) {
          retry_delay = std::min(retry_delay, scan_schedule.on_activity);
        }
        next_full_scan = last_full_scan + retry_delay;
      }
      // A complete census still cannot publish a new video. Run its
      // independent exact refresh on the next iteration without a fixed sleep.
      if (!staged_provisional) {
        wait_for_tick();
      }
    }
    monitored_window_value.store(0, std::memory_order_relaxed);
    return 0;
  }
}  // namespace

int main(int argc, char **argv) {
  const auto options = parse_options(argc, argv);
  trace_nodes = options && options->trace;
  if (!options) {
    return argc > 1 && (std::string_view(argv[1]) == "--help" ||
                        std::string_view(argv[1]) == "-h") ?
             0 :
             2;
  }

  SetConsoleOutputCP(CP_UTF8);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (!AreDpiAwarenessContextsEqual(
        GetThreadDpiAwarenessContext(),
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
      )) {
    std::cerr << "Per-monitor-v2 DPI awareness is unavailable; refusing mixed coordinate spaces.\n";
    return 1;
  }
  SetConsoleCtrlHandler(console_handler, TRUE);

  const HRESULT com_status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com_status)) {
    std::cerr << "CoInitializeEx failed: 0x" << std::hex
              << static_cast<unsigned long>(com_status) << '\n';
    return 1;
  }

  HWINEVENTHOOK foreground_hook = nullptr;
  HWINEVENTHOOK object_hook = nullptr;
  if (options->machine) {
    foreground_hook = SetWinEventHook(
      EVENT_SYSTEM_FOREGROUND,
      EVENT_SYSTEM_FOREGROUND,
      nullptr,
      accessibility_event,
      0,
      0,
      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
    );
    object_hook = SetWinEventHook(
      EVENT_OBJECT_CREATE,
      EVENT_OBJECT_LOCATIONCHANGE,
      nullptr,
      accessibility_event,
      0,
      0,
      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
    );
    if (!foreground_hook || !object_hook) {
      std::cerr << "SetWinEventHook failed; refusing stale machine geometry\n";
      if (foreground_hook) {
        UnhookWinEvent(foreground_hook);
      }
      if (object_hook) {
        UnhookWinEvent(object_hook);
      }
      CoUninitialize();
      return 1;
    }
  }

  const int result = options->machine ? run_machine(*options) : run_human(*options);

  if (foreground_hook) {
    UnhookWinEvent(foreground_hook);
  }
  if (object_hook) {
    UnhookWinEvent(object_hook);
  }

  CoUninitialize();
  return result;
}
