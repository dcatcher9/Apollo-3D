/**
 * @file src/platform/windows/misc.h
 * @brief Miscellaneous declarations for Windows.
 *
 * Also an umbrella for the focused headers below; new code should include the focused header
 * that owns the declaration it needs.
 */
#pragma once

// standard includes
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef SUNSHINE_TESTS
  #include <memory>
#endif

// platform includes
#include <Windows.h>
#include <winnt.h>

// local includes
#include "explorer_restart.h"
#include "process_launch.h"
#include "scheduling_win32.h"

namespace platf {
  namespace detail {
    /**
     * Run an input injection attempt with at most one retry after synchronizing the thread's
     * input desktop. This keeps a persistent injection failure from monopolizing the input worker.
     */
    template<class Attempt, class SynchronizeDesktop>
    bool run_with_desktop_retry(Attempt &&attempt, SynchronizeDesktop &&synchronize_desktop) {
      if (std::invoke(attempt)) {
        return true;
      }
      if (!std::invoke(synchronize_desktop)) {
        return false;
      }
      return std::invoke(attempt);
    }

    /**
     * Replace the handle that backs this thread's desktop association.
     *
     * A failed SetThreadDesktop leaves the previous association intact and closes only the
     * candidate. A successful switch retains the candidate (CloseDesktop must not be called on a
     * handle in use by a thread) and closes the superseded handle.
     */
    template<class Handle, class Operations>
    bool replace_thread_desktop_handle(Handle &active, Operations &operations) {
      const auto candidate = operations.open_input_desktop();
      if (!candidate) {
        return false;
      }
      if (!operations.set_thread_desktop(candidate)) {
        operations.close_desktop(candidate);
        return false;
      }
      if (active) {
        operations.close_desktop(active);
      }
      active = candidate;
      return true;
    }
  }  // namespace detail

  void print_status(const std::string_view &prefix, HRESULT status);
  bool syncThreadDesktop();

  /**
   * @brief Convert a UTF-8 string into a UTF-16 wide string.
   * @param string The UTF-8 string.
   * @return The converted UTF-16 wide string.
   */
  std::wstring from_utf8(const std::string_view &string);

  /**
   * @brief Convert a UTF-16 wide string into a UTF-8 string.
   * @param string The UTF-16 wide string.
   * @return The converted UTF-8 string.
   */
  std::string to_utf8(const std::wstring_view &string);
}  // namespace platf
