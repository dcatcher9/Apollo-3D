/**
 * @file src/platform/windows/scheduling_win32.h
 * @brief Presentation CPU scheduling, MouseKeys and QPC time declarations for Windows.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstdint>
#include <functional>
#include <utility>

#ifdef SUNSHINE_TESTS
  #include <memory>
#endif

// platform includes
#include <Windows.h>

namespace platf {
  /** Whether the existing active presentation CPU settings support a bounded completion
   * notification wait on this thread. Read-only; unavailable keeps the yielded-query path.
   */
  [[nodiscard]] bool host_sbs_completion_wait_available() noexcept;

#ifdef SUNSHINE_TESTS
  class deinit_t;
  namespace testing {
    /** Own the real presentation timer/process settings without DWM or NVIDIA profile changes.
     * Does not change the caller's thread priority. Keep alive until every test owner joins.
     */
    [[nodiscard]] std::unique_ptr<deinit_t> acquire_presentation_cpu_scheduling_for_test();
  }
#endif

  namespace detail {
    class mouse_keys_controller_t {
    public:
      template<class Getter, class Setter>
      bool refresh(bool mouse_present, Getter &&getter, Setter &&setter) {
        if (enabled_by_host_ || mouse_present) {
          return false;
        }

        MOUSEKEYS current {};
        current.cbSize = sizeof(current);
        if (!std::invoke(std::forward<Getter>(getter), current)) {
          return false;
        }

        constexpr DWORD required_flags = MKF_MOUSEKEYSON | MKF_AVAILABLE;
        if ((current.dwFlags & required_flags) == required_flags) {
          return false;
        }

        auto replacement = current;
        replacement.dwFlags |= required_flags;
        if (!std::invoke(std::forward<Setter>(setter), replacement)) {
          return false;
        }

        previous_state_ = current;
        enabled_by_host_ = true;
        return true;
      }

      template<class Setter>
      bool restore(Setter &&setter) {
        if (!enabled_by_host_) {
          return false;
        }

        if (!std::invoke(std::forward<Setter>(setter), previous_state_)) {
          return false;
        }

        enabled_by_host_ = false;
        previous_state_ = {};
        return true;
      }

      [[nodiscard]] bool enabled_by_host() const {
        return enabled_by_host_;
      }

    private:
      bool enabled_by_host_ = false;
      MOUSEKEYS previous_state_ {};
    };
  }  // namespace detail

  int64_t qpc_counter();

  int64_t qpc_frequency();

  std::chrono::nanoseconds qpc_time_difference(int64_t performance_counter1, int64_t performance_counter2);
}  // namespace platf
