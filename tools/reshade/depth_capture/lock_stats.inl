// SPDX-License-Identifier: GPL-3.0-only
// The capture mutex's wait counter (capture_lock_stats.h), a part of
// streamline_depth_capture.cpp (included at its end with the other parts).
// Counts only: nothing here changes which thread gets the lock or when.
namespace sunshine_streamline::depth_capture {
  __attribute__((noinline)) void capture_mutex::lock() {
    const auto address = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    const bool presenting = GetCurrentThreadId() == present_thread.load(std::memory_order_relaxed);
    if (!native_.try_lock()) {
      const auto holder = holder_.load(std::memory_order_relaxed);
      const sunshine_game3d::stopwatch watch;
      native_.lock();
      const auto ms = watch.ms();
      auto &waits = presenting ? present : game;
      ++waits.count;
      waits.sum_ms += ms;
      if (ms > waits.longest_ms) {
        waits.longest_ms = ms;
        waits.longest_holder = holder;
      }
    }
    holder_.store(std::uint64_t(address) << 1 | std::uint64_t(presenting), std::memory_order_relaxed);
#ifdef SUNSHINE_STREAMLINE_PROBE_TEST
    ++acquisitions;
#endif
  }

  void capture_mutex::unlock() {
    holder_.store(0, std::memory_order_relaxed);
    native_.unlock();
  }

  bool capture_lock_report(std::uint64_t now_ms, bool always, char *out, std::size_t size) {
    static std::atomic<std::uint64_t> next{};
    static std::uint64_t window_start{};  // Under mutex.
    if (!sunshine_diagnostics::claim_line(next, now_ms, 10000)) return false;
    std::uint64_t start{};
    lock_waits game, present;
    {
      std::lock_guard lock(mutex);
      start = std::exchange(window_start, now_ms);
      game = std::exchange(mutex.game, {});
      present = std::exchange(mutex.present, {});
    }
    if (!start || (!always && game.longest_ms < 1.0)) return false;
    HMODULE module{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      reinterpret_cast<LPCWSTR>(&mutex), &module);
    // A holder as its role and its lock call's offset in the add-on.
    const auto site = [module](std::uint64_t holder) {
      std::array<char, 24> text{"none"};
      if (holder)
        std::snprintf(text.data(), text.size(), "%c+0x%llx", holder & 1 ? 'p' : 'g',
          static_cast<unsigned long long>((holder >> 1) - reinterpret_cast<std::uintptr_t>(module)));
      return text;
    };
    std::snprintf(out, size, "Sunshine depth capture lock: window_ms=%llu "
      "game_waits=%llu game_wait_ms=%.3f game_max_ms=%.3f game_max_holder=%s "
      "present_waits=%llu present_wait_ms=%.3f present_max_ms=%.3f present_max_holder=%s",
      static_cast<unsigned long long>(now_ms - start),
      static_cast<unsigned long long>(game.count), game.sum_ms, game.longest_ms, site(game.longest_holder).data(),
      static_cast<unsigned long long>(present.count), present.sum_ms, present.longest_ms, site(present.longest_holder).data());
    return true;
  }
}
