// SPDX-License-Identifier: GPL-3.0-only
// The add-on's one NGX hook host (ngx_hooks.h): the NGX entry detours, which
// run production NGX depth capture (ngx_depth_source.h), their discovery and
// installation, loader notifications, and the Streamline scope they nest in.
#include "ngx_hooks.h"
#include "addon_lifetime.h"
#include "addon_win32.h"
#include "game3d_pool_submit.h"
#include "hook_host.h"
#include "ngx_depth_source.h"

#include <MinHook.h>
#include <TlHelp32.h>
#include <array>
#include <atomic>
#include <cwchar>
#include <cwctype>
#include <string>
#include <utility>
#include "game3d_clock.h"

namespace sunshine_ngx_hooks {
  namespace {
    enum class operation { create, evaluate, release };
    constexpr unsigned target_limit = 64; // Hooked exports, each with its own detour.
    // ABI authority: NVIDIA/DLSS include/nvsdk_ngx.h (CreateFeature,
    // EvaluateFeature, ReleaseFeature) and nvsdk_ngx_defs.h, inspected 2026-09-16:
    // https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx.h
    // https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx_defs.h
    // Win64 C ABI; enum/result are 32 bits, all other arguments are opaque
    // pointers. The SDK/core and snippet variants differ only in constness for
    // these three functions. We never inspect the parameter object's C++ ABI.
    using result = std::uint32_t;
    using create_function = result (__cdecl *)(void *, std::uint32_t, void *, void **);
    using progress_function = void (__cdecl *)(float, bool &);
    using evaluate_function = result (__cdecl *)(void *, const void *, const void *, progress_function);
    using release_function = result (__cdecl *)(void *);
    struct target {
      void *entry{};
      HMODULE owner{};
      sunshine_ngx::parameter_api parameters;
      std::atomic<void *> original{};
    };
    using sunshine_addon_win32::last_error_guard;
    // No destructible locks/containers or workers: detours stay valid after the
    // add-on's normal shutdown and continue calling their immutable originals.
    SRWLOCK poll_lock = SRWLOCK_INIT;
    std::array<target, target_limit> targets;
    std::atomic<HMODULE> addon_module{};
    std::uint64_t next_poll{};
    unsigned target_count{};
    bool minhook_ready{};
    // A full export scan of ~200 game modules costs a few ms, so rescan only
    // after the loader reports a new module. The notification only counts
    // loads; poll schedules discovery, which runs outside the loader lock.
    // Without notifications, keep the periodic rescan.
    using loader_notification = void (NTAPI *)(ULONG reason, const void *data, void *context);
    using loader_register = LONG (NTAPI *)(ULONG flags, loader_notification callback, void *context, void **cookie);
    using loader_unregister = LONG (NTAPI *)(void *cookie);
    constexpr ULONG module_loaded_reason = 1; // LDR_DLL_NOTIFICATION_REASON_LOADED
    std::atomic<std::uint64_t> module_loads{1};
    std::uint64_t scanned_loads{}; // poll-owned
    // One scan examines at most this many modules: a bound against a
    // pathological enumeration, not a module count any game reaches. A scan
    // that hits it is truncated, and the next poll rescans from the first
    // module it did not examine. Written by discovery under poll_lock.
    constexpr unsigned module_scan_limit = 65536;
    std::atomic<bool> scan_truncated{};
    unsigned scan_resume{};
#ifdef SUNSHINE_NGX_TEST
    unsigned synthetic_modules{}; // Enumeration entries ahead of the real modules (no module).
    std::uint64_t scans{};
#endif
    std::atomic<void *> loader_cookie{}; // Written by initialize/shutdown; poll reads it.
    void NTAPI module_loaded(ULONG reason, const void *, void *);
    void watch_modules();
    void unwatch_modules();
    // The calling thread's Streamline evaluations that claimed depth capture
    // (streamline_scope).
    thread_local unsigned tls_capture_depth{};
    thread_local unsigned ngx_capture_depth{};
    thread_local unsigned ngx_diagnostic_depth{};

    bool succeeded(result value) { return (value & 0xfff00000u) != 0xbad00000u; }
    template<unsigned Index> result __cdecl create_hook(void *commands,
        std::uint32_t feature, void *parameters, void **output);
    template<unsigned Index> result __cdecl evaluate_hook(void *commands,
        const void *handle, const void *parameters, progress_function callback);
    template<unsigned Index> result __cdecl release_hook(void *handle);
    template<std::size_t... Indices> auto create_entries(std::index_sequence<Indices...>) {
      return std::array<void *, sizeof...(Indices)>{reinterpret_cast<void *>(&create_hook<Indices>)...};
    }
    template<std::size_t... Indices> auto evaluate_entries(std::index_sequence<Indices...>) {
      return std::array<void *, sizeof...(Indices)>{reinterpret_cast<void *>(&evaluate_hook<Indices>)...};
    }
    template<std::size_t... Indices> auto release_entries(std::index_sequence<Indices...>) {
      return std::array<void *, sizeof...(Indices)>{reinterpret_cast<void *>(&release_hook<Indices>)...};
    }
    const auto create_detours = create_entries(std::make_index_sequence<target_limit>{});
    const auto evaluate_detours = evaluate_entries(std::make_index_sequence<target_limit>{});
    const auto release_detours = release_entries(std::make_index_sequence<target_limit>{});

    void queue(void *entry, operation op);
    bool frame_generation_module(const wchar_t *path);
    void discover();
    // Discovery runs on a pool thread, so the present thread neither scans
    // modules nor waits for MinHook's system-wide thread snapshot; it is
    // suspended only while new hooks are written. The pool thread holds
    // poll_lock, and a present-path poll meanwhile skips as on contention.
    // The add-on is pinned, so a pending callback never outlives its code.
    std::atomic<bool> discovery_pending{};
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
    // TEST add-on only: the add-on lifecycle fixture holds the next pool
    // discovery, before it scans or hooks anything, across ReShade's unload
    // (SunshineSbsTestHoldDiscovery).
    std::atomic<HANDLE> discovery_gate_entered {}, discovery_gate_release {};
#endif
    void CALLBACK discover_on_pool(PTP_CALLBACK_INSTANCE, void *);
    class capture_scope {
    public:
      sunshine_ngx::evaluation value;
      bool finished{};
      bool diagnostic_owner{};
      capture_scope(const target &hook, std::uint64_t command, const void *handle, const void *parameters) {
        if (ngx_capture_depth || !sunshine_ngx::enabled()) return;
        // SDK/core wrappers can evaluate recursively even after an outer depth
        // nomination was rejected. Query/copy the dump resources once while
        // still allowing the inner wrapper to supply a usable depth input.
        diagnostic_owner = !ngx_diagnostic_depth && hook.parameters && command && handle && parameters &&
          sunshine_game3d::diagnostic_metadata_generation();
        if (diagnostic_owner) ++ngx_diagnostic_depth;
        value = sunshine_ngx::before_evaluate(hook.owner, hook.parameters, command, handle, parameters,
          tls_capture_depth == 0, diagnostic_owner);
        if (value.capture_authority) ++ngx_capture_depth;
      }
      void finish(bool success) {
        if (finished) return;
        finished = true;
        sunshine_ngx::after_evaluate(value, success);
      }
      ~capture_scope() {
        if (!finished) finish(false);
        if (value.capture_authority) --ngx_capture_depth;
        if (diagnostic_owner) --ngx_diagnostic_depth;
      }
    };

    void NTAPI module_loaded(ULONG reason, const void *, void *) {
      if (reason == module_loaded_reason) module_loads.fetch_add(1, std::memory_order_release);
    }

    void watch_modules() {
      if (loader_cookie.load(std::memory_order_acquire)) return;
      const auto ntdll = GetModuleHandleW(L"ntdll.dll");
      const auto watch = ntdll ? reinterpret_cast<loader_register>(reinterpret_cast<void *>(GetProcAddress(ntdll, "LdrRegisterDllNotification"))) : nullptr;
      void *cookie{};
      if (watch && watch(0, &module_loaded, nullptr, &cookie) == 0) loader_cookie.store(cookie, std::memory_order_release);
    }

    void unwatch_modules() {
      const auto cookie = loader_cookie.exchange(nullptr, std::memory_order_acq_rel);
      if (!cookie) return;
      const auto ntdll = GetModuleHandleW(L"ntdll.dll");
      const auto unwatch = ntdll ? reinterpret_cast<loader_unregister>(reinterpret_cast<void *>(GetProcAddress(ntdll, "LdrUnregisterDllNotification"))) : nullptr;
      if (unwatch) unwatch(cookie);
    }

    template<unsigned Index> result __cdecl create_hook(void *commands,
        std::uint32_t feature, void *parameters, void **output) {
      const DWORD incoming = GetLastError();
      const auto creation = sunshine_ngx::before_create(targets[Index].parameters, feature, parameters);
      const auto original = reinterpret_cast<create_function>(targets[Index].original.load(std::memory_order_acquire));
      SetLastError(incoming);
      const result value = original(commands, feature, parameters, output);
      last_error_guard outgoing;
      void *handle = nullptr;
      SIZE_T copied = 0;
      if (!sunshine_addon_lifetime::stopping() && creation.epoch && succeeded(value) && output &&
          (!ReadProcessMemory(GetCurrentProcess(), output, &handle, sizeof(handle), &copied) || copied != sizeof(handle)))
        handle = nullptr;
      sunshine_ngx::after_create(targets[Index].owner, handle, creation, succeeded(value));
      return value;
    }

    template<unsigned Index> result __cdecl evaluate_hook(void *commands,
        const void *handle, const void *parameters, progress_function callback) {
      const DWORD incoming = GetLastError();
      capture_scope capture(targets[Index], reinterpret_cast<std::uint64_t>(commands), handle, parameters);
      const auto original = reinterpret_cast<evaluate_function>(targets[Index].original.load(std::memory_order_acquire));
      SetLastError(incoming);
      const result value = original(commands, handle, parameters, callback);
      last_error_guard outgoing;
      capture.finish(succeeded(value));
      return value;
    }

    template<unsigned Index> result __cdecl release_hook(void *handle) {
      const DWORD incoming = GetLastError();
      const auto capture_epoch = sunshine_ngx::epoch();
      const auto original = reinterpret_cast<release_function>(targets[Index].original.load(std::memory_order_acquire));
      SetLastError(incoming);
      const result value = original(handle);
      last_error_guard outgoing;
      sunshine_ngx::after_release(targets[Index].owner, handle, capture_epoch, succeeded(value));
      return value;
    }

    // Creates a new target's detour and queues its enable. Every MinHook
    // enable or apply first snapshots all threads on the system (~50 ms with
    // ~10k threads) and then suspends this process's, so a scan commits all
    // of its new targets in one apply.
    void queue(void *entry, operation op) {
      for (unsigned i = 0; i != target_count; ++i)
        if (targets[i].entry == entry) return;
      if (target_count == target_limit) return;
      MEMORY_BASIC_INFORMATION memory{};
      HMODULE owner{}, addon{};
      const auto executable = VirtualQuery(entry, &memory, sizeof(memory)) &&
        sunshine_game3d::hook_host::executable_image(memory);
      if (!executable || !sunshine_addon_win32::pin_module_of(entry, &owner) ||
          !sunshine_addon_win32::pin_module_of(&initialize, &addon) || addon != addon_module.load()) return;
      if (!sunshine_game3d::hook_host::minhook_ready(minhook_ready)) return;
      const unsigned index = target_count++;
      auto &hook = targets[index];
      hook.entry = entry;
      hook.owner = owner;
      hook.parameters = sunshine_ngx::resolve_parameter_api(owner);
      void *original{};
      void *detour = op == operation::create ? create_detours[index] :
        op == operation::evaluate ? evaluate_detours[index] : release_detours[index];
      if (MH_CreateHook(entry, detour, &original) != MH_OK || !original) return;
      hook.original.store(original, std::memory_order_release);
      MH_QueueEnableHook(entry);
    }

    // nvngx_dlssg*.dll, or a driver model under an NGX models\dlssg directory;
    // never a folder that merely contains "dlssg" in its name.
    bool frame_generation_module(const wchar_t *path) {
      std::wstring lower(path);
      for (auto &c : lower) c = static_cast<wchar_t>(towlower(c));
      const auto slash = lower.find_last_of(L"\\/");
      const auto name = slash == std::wstring::npos ? lower : lower.substr(slash + 1);
      return name.rfind(L"nvngx_dlssg", 0) == 0 || lower.find(L"\\ngx\\models\\dlssg\\") != std::wstring::npos;
    }

    void discover() {
      struct commit {
        unsigned first{target_count};
        ~commit() { if (first != target_count) MH_ApplyQueued(); }
      } queued;
      HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
      if (snapshot == INVALID_HANDLE_VALUE) return;
      MODULEENTRY32W value{};
      value.dwSize = sizeof(value);
      // Entries before scan_resume were examined by the truncated scan before.
      const unsigned skip = std::exchange(scan_resume, 0u);
      unsigned position = 0, examined = 0;
      bool truncated = false;
      const auto admit = [&] {
        if (position++ < skip) return false;
        if (examined == module_scan_limit) { truncated = true; return false; }
        ++examined;
        return true;
      };
#ifdef SUNSHINE_NGX_TEST
      ++scans;
      for (unsigned i = 0; i != synthetic_modules && !truncated; ++i) admit();
#endif
      if (!truncated && Module32FirstW(snapshot, &value)) do {
        if (!admit()) {
          if (truncated) break;
          continue;
        }
        // DLSS Frame Generation refuses to create its feature once its module's
        // NGX entry points are patched: The Witcher 3 got NVSDK_NGX_Result
        // FAIL_PlatformError (0xBAD00002) on every attempt while hooked, and
        // generated frames once the hooks were off. So never patch its module,
        // shipped as nvngx_dlssg.dll or as a driver model under NGX\models\dlssg.
        // Where its evaluation passes through another module's hooked export, it
        // can still supply FG depth (ngx_depth_source.cpp).
        if (frame_generation_module(value.szExePath)) continue;
        // Static SDKs can export NGX from any game/plugin module. Discover by
        // exact public exports, independently of DLL filename or SDK version.
        HMODULE retained{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(value.hModule), &retained)) continue;
        // D3D11 NGX supplies no depth capture. The _C form changes only the
        // progress callback's pointee signature (bool* vs bool&); our
        // pass-through never invokes it.
        constexpr std::pair<const char *, operation> entries[]{{"NVSDK_NGX_D3D12_CreateFeature", operation::create},
          {"NVSDK_NGX_D3D12_EvaluateFeature", operation::evaluate}, {"NVSDK_NGX_D3D12_EvaluateFeature_C", operation::evaluate},
          {"NVSDK_NGX_D3D12_ReleaseFeature", operation::release}};
        for (const auto &[name, op] : entries)
          if (const auto entry = GetProcAddress(retained, name)) queue(reinterpret_cast<void *>(entry), op);
        FreeLibrary(retained);
      } while (Module32NextW(snapshot, &value));
      CloseHandle(snapshot);
      if (truncated) scan_resume = position - 1;
      scan_truncated.store(truncated, std::memory_order_release);
    }

    void CALLBACK discover_on_pool(PTP_CALLBACK_INSTANCE, void *) {
#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
      if (const auto entered = discovery_gate_entered.exchange(nullptr, std::memory_order_acq_rel)) {
        const auto release = discovery_gate_release.exchange(nullptr, std::memory_order_acq_rel);
        SetEvent(entered);
        if (release) {
          WaitForSingleObject(release, 60000);
        }
      }
#endif
      AcquireSRWLockExclusive(&poll_lock);
      if (!sunshine_addon_lifetime::stopping()) discover();
      discovery_pending.store(false, std::memory_order_release);
      ReleaseSRWLockExclusive(&poll_lock);
    }
  }

#ifdef SUNSHINE_SBS_RUNTIME_TEST_ADDON
  // TEST add-on only: the next pool discovery signals entered, then waits for
  // release (at most 60 s) before it scans modules or installs a hook, which
  // pins the add-on as a hook's owner. The add-on lifecycle fixture arms it
  // as ReShade initializes a startup device, so that device's unload comes
  // while its discovery is certainly in flight and unpinned by any hook
  // (Assassin's Creed Shadows' crash in discover(), fixed by 5148a6da).
  extern "C" __declspec(dllexport) BOOL SunshineSbsTestHoldDiscovery(HANDLE entered, HANDLE release) {
    if (!entered || !release) {
      return FALSE;
    }
    discovery_gate_release.store(release, std::memory_order_release);
    discovery_gate_entered.store(entered, std::memory_order_release);
    return TRUE;
  }
#endif

#ifdef SUNSHINE_NGX_TEST
  namespace testing {
    bool frame_generation_module(const wchar_t *path) { return sunshine_ngx_hooks::frame_generation_module(path); }
    summary counts() { return {scans, scan_truncated.load(), loader_cookie.load() != nullptr}; }
    void wait_discovery() {
      while (discovery_pending.load(std::memory_order_acquire)) Sleep(1);
      AcquireSRWLockExclusive(&poll_lock); // The pool thread releases it after clearing pending.
      ReleaseSRWLockExclusive(&poll_lock);
    }
    void set_synthetic_modules(unsigned count) {
      AcquireSRWLockExclusive(&poll_lock);
      synthetic_modules = count;
      ReleaseSRWLockExclusive(&poll_lock);
    }
  }
#endif

  void initialize(HMODULE addon, bool capture) {
    if (sunshine_addon_lifetime::stopping()) return;
    last_error_guard error;
    next_poll = 0;
    scanned_loads = 0;
    addon_module.store(addon);
    sunshine_ngx::initialize(capture);
    if (capture) watch_modules();
  }

  void shutdown() {
    sunshine_ngx::shutdown();
    unwatch_modules();
  }

  bool capture_enabled() { return sunshine_ngx::enabled(); }

  void poll() {
    last_error_guard error;
    if (!capture_enabled() || !TryAcquireSRWLockExclusive(&poll_lock)) return;
    const auto now = sunshine_game3d::clock::game_now();
    const auto loads = module_loads.load(std::memory_order_acquire);
    const bool notified = loader_cookie.load(std::memory_order_acquire) != nullptr;
    const bool pending = discovery_pending.load(std::memory_order_acquire);
    if (!pending && now >= next_poll &&
        (!notified || loads != scanned_loads || scan_truncated.load(std::memory_order_acquire))) {
      // Loads observed during this scan leave the count changed for the next one.
      scanned_loads = loads;
      next_poll = now + (notified ? 250 : 1000);
      discovery_pending.store(true, std::memory_order_release);
      if (!sunshine_game3d::pool::submit(sunshine_game3d::pool::family::ngx_discover, discover_on_pool, nullptr)) {
        discover();
        discovery_pending.store(false, std::memory_order_release);
      }
    }
    sunshine_ngx::poll();
    ReleaseSRWLockExclusive(&poll_lock);
  }

  streamline_scope::streamline_scope() : previous_capture_depth_(tls_capture_depth) {}

  void streamline_scope::claim_depth_capture(bool owns) {
    if (owns && !capture_claimed_) {
      ++tls_capture_depth;
      capture_claimed_ = true;
    }
  }

  streamline_scope::~streamline_scope() {
    tls_capture_depth = previous_capture_depth_;
  }
}
