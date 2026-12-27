// SPDX-License-Identifier: GPL-3.0-only
// The capture lock's wait counter (capture_lock_stats.h, depth_capture/
// lock_stats.inl) on CPU threads (docs/reshade-sbs.md, Capture lock waits):
// the capture owner's own mutex, its present() naming the present thread, and
// capture_lock_report driven with a clock of the test's own (10 s per window).
//   reshade_capture_lock_tests [row]   runs one row alone (a fresh process).
#include "depth_capture/state.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
  namespace capture = sunshine_streamline::depth_capture;

  void require(bool value, const std::string &message) {
    if (!value) throw std::runtime_error(message);
  }

  std::uint64_t clock_ms = 1000;

  // The next window's report (10 s after the previous call): its line, or
  // empty when it printed none.
  std::string report(bool always) {
    char line[320]{};
    clock_ms += 10000;
    return capture::capture_lock_report(clock_ms, always, line, sizeof(line)) ? std::string(line) : std::string();
  }
  std::string field(const std::string &line, const std::string &name) {
    const auto key = " " + name + "=";
    const auto at = line.find(key);
    require(at != std::string::npos, "the line has no " + name + "=: " + line);
    const auto start = at + key.size();
    return line.substr(start, line.find(' ', start) - start);
  }
  // Whether the line gives role this many waits, the longest at least
  // longest_ms and part of the sum, and a holder that starts with holder.
  bool states(const std::string &line, const std::string &role, unsigned waits, double longest_ms, const char *holder) {
    const auto longest = std::stod(field(line, role + "_max_ms"));
    return std::stoul(field(line, role + "_waits")) == waits && longest >= longest_ms &&
      std::stod(field(line, role + "_wait_ms")) >= longest && field(line, role + "_max_holder").rfind(holder, 0) == 0;
  }
  bool none(const std::string &line, const std::string &role) {
    return states(line, role, 0, 0., "none") && std::stod(field(line, role + "_wait_ms")) == 0.;
  }

  // One wait of a millisecond or more in the waiter's role: the present
  // thread (this one) waits while another thread holds the lock, or another
  // thread waits while this one holds it. A waiter scheduled too late waits
  // less or not at all: that attempt is taken back and repeated.
  void contend(bool present_waits) {
    auto &role = present_waits ? capture::mutex.present : capture::mutex.game;
    const auto before = role;
    for (unsigned attempt = 0; attempt != 20; ++attempt) {
      std::atomic<bool> held{}, waiting{};
      const auto hold = [&] {
        capture::mutex.lock();
        held.store(true, std::memory_order_release);
        while (!waiting.load(std::memory_order_acquire)) std::this_thread::yield();
        Sleep(4);
        capture::mutex.unlock();
      };
      const auto wait = [&] {
        while (!held.load(std::memory_order_acquire)) std::this_thread::yield();
        waiting.store(true, std::memory_order_release);
        capture::mutex.lock();
        capture::mutex.unlock();
      };
      if (present_waits) {
        std::thread other(hold);
        wait();
        other.join();
      } else {
        std::thread other(wait);
        hold();
        other.join();
      }
      if (role.count == before.count + 1 && role.sum_ms - before.sum_ms >= 1.) return;
      role = before;
    }
    require(false, "no wait of a millisecond was counted in 20 attempts");
  }

  // The first call starts the first window, so a wait from before it (the
  // game's start) is in no line.
  void first_window() {
    capture::present(0, 0);
    contend(true);
    require(report(true).empty(), "the first report call printed a line instead of starting the first window");
    const auto line = report(true);
    require(!line.empty() && none(line, "present") && none(line, "game"),
      "the first window held a wait from before it: " + line);
    std::puts("PASS capture lock first window: a wait from before it is in no line");
  }

  // A wait counts once, in its waiter's role, with its holder's role and
  // call, and only in its own window; an uncontended acquisition is no wait.
  void roles() {
    capture::present(0, 0);
    report(true);
    capture::mutex.lock();
    capture::mutex.unlock();
    contend(true);
    auto line = report(true);
    require(states(line, "present", 1, 1., "g+0x") && none(line, "game"),
      "the present thread's wait on a game thread was not counted so: " + line);
    contend(false);
    line = report(true);
    require(states(line, "game", 1, 1., "p+0x") && none(line, "present"),
      "a game thread's wait on the present thread was not counted so: " + line);
    std::puts("PASS capture lock roles: a wait counts once, in its waiter's role and window, with its holder");
  }

  // A shorter wait adds to the count and the sum, and leaves the longest wait
  // and its holder: an address in the add-on, printed as its offset.
  void longest_wait() {
    capture::present(0, 0);
    report(true);
    const auto address = reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr)) + 0x1234;
    capture::mutex.game = {1, 60000., 60000., address << 1 | 1};
    contend(false);
    const auto line = report(true);
    require(states(line, "game", 2, 60000., "p+0x1234") && field(line, "game_max_ms") == "60000.000" &&
        std::stod(field(line, "game_wait_ms")) >= 60001., "a shorter wait replaced the longest one or was not summed: " + line);
    std::puts("PASS capture lock longest wait: a shorter wait adds to the sum and leaves the longest and its holder");
  }

  // Without Diagnostics a window prints only when a game thread waited a
  // millisecond or more; with Diagnostics every window prints.
  void gate() {
    capture::present(0, 0);
    report(false);
    require(report(false).empty(), "a window without waits printed a line without Diagnostics");
    contend(true);
    require(report(false).empty(), "a window with only the present thread's wait printed a line without Diagnostics");
    contend(false);
    auto line = report(false);
    require(!line.empty() && states(line, "game", 1, 1., "p+0x"), "a game thread's wait of a millisecond printed no line: " + line);
    line = report(true);
    require(!line.empty() && none(line, "game"), "a Diagnostics window printed no line, or kept waits: " + line);
    std::puts("PASS capture lock gate: a window prints without Diagnostics only for a game thread's wait of a millisecond or more");
  }

  const std::vector<std::pair<const char *, void (*)()>> rows{
    {"first_window", first_window}, {"roles", roles}, {"longest_wait", longest_wait}, {"gate", gate}};
}

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  try {
    bool ran = false;
    for (const auto &[name, row] : rows)
      if (argc < 2 || std::strcmp(argv[1], name) == 0) {
        row();
        ran = true;
      }
    require(ran, "no such row");
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
  return 0;
}
