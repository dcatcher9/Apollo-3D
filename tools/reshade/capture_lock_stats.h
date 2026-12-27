// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// The capture owner's mutex, which counts how long threads wait for it
// (docs/reshade-sbs.md, Capture lock waits). Every capture-owner entry point
// (selection on the present thread; recording, barriers, submission and the
// Streamline/NGX hooks on game threads) serializes on this one mutex.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace sunshine_streamline::depth_capture {
  // The contended acquisitions by one role's threads since the last report.
  struct lock_waits {
    std::uint64_t count{};
    double sum_ms{}, longest_ms{};
    // Who held the lock when the longest wait began: its lock call's return
    // address shifted left by one, bit 0 set for the present thread. 0: no
    // wait, or the holder was just taking or releasing the lock.
    std::uint64_t longest_holder{};
  };

  // An uncontended lock() costs a thread ID, a try_lock and a store; only a
  // contended one is timed. No constructor or destructor beyond std::mutex's,
  // so the object is initialized and destroyed where a plain mutex would be.
  class capture_mutex {
  public:
    // Out of line, so that a holder's site is its caller's return address.
    void lock();
    void unlock();

    // The newest Present's thread (present()): its waits are the present
    // role's, every other thread's the game role's.
    std::atomic<unsigned long> present_thread{};
    // Read and written by the lock's holder.
    lock_waits game, present;
#ifdef SUNSHINE_STREAMLINE_PROBE_TEST
    std::uint64_t acquisitions{};
#endif

  private:
    std::mutex native_;
    std::atomic<std::uint64_t> holder_{};
  };

  // The bounded "Sunshine depth capture lock:" line of a window of 10 s or
  // more: only for one in which a game thread waited a millisecond or more,
  // or every one when always is set (Diagnostics). The first call starts the
  // first window and prints nothing.
  bool capture_lock_report(std::uint64_t now_ms, bool always, char *out, std::size_t size);
}
