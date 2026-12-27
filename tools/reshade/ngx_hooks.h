// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <Windows.h>
#include <cstdint>

namespace sunshine_ngx_hooks {
  // The add-on's one NGX hook host: the NGX entry hooks (CreateFeature,
  // EvaluateFeature, ReleaseFeature), which carry production NGX depth
  // capture (ngx_depth_source.h, `capture`). Owner serializes
  // initialize/poll/shutdown outside loader lock. Hooks are additive and
  // process-pinned, never removed while a game can be inside an original.
  // Shutdown makes them pure pass-through.
  void initialize(HMODULE addon, bool capture);
  void shutdown();
  bool capture_enabled();
  void poll();

  // A Streamline evaluation the NGX hooks nest in: whether it claimed the
  // depth capture.
  class streamline_scope {
  public:
    streamline_scope();
    // Nesting alone does not establish an SL depth source. Claim only after
    // its adapter validates capture authority, including a pending copy.
    void claim_depth_capture(bool owns);
    ~streamline_scope();
    streamline_scope(const streamline_scope &) = delete;
    streamline_scope &operator=(const streamline_scope &) = delete;
  private:
    unsigned previous_capture_depth_{};
    bool capture_claimed_{};
  };

#ifdef SUNSHINE_NGX_TEST
  namespace testing {
    struct summary {
      std::uint64_t scans{};
      bool truncated{}, load_notifications{};
    };
    summary counts();
    // Discovery scheduled by poll() completes on a pool thread.
    void wait_discovery();
    // Enumeration entries that are not modules, examined ahead of the real
    // ones by every later scan (the module-count bound).
    void set_synthetic_modules(unsigned count);
    // Modules discovery never patches: DLSS Frame Generation refuses a patched module.
    bool frame_generation_module(const wchar_t *path);
  }
#endif
}
