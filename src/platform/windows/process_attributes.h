/**
 * @file src/platform/windows/process_attributes.h
 * @brief Own the Windows attribute list and its handle values for one launch.
 */
#pragma once

#include <windows.h>

#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
  #define PROC_THREAD_ATTRIBUTE_JOB_LIST ProcThreadAttributeValue(13, FALSE, TRUE, FALSE)
#endif

namespace win_launch {
  // UpdateProcThreadAttribute retains pointers into the caller's storage. The
  // list cannot be moved, or reused for a different job on a subsequent launch.
  class attributes_t {
  public:
    attributes_t(HANDLE log, HANDLE job) noexcept:
        log_ {log},
        job_ {job} {
      SIZE_T bytes = 0;
      constexpr DWORD capacity = 2;
      InitializeProcThreadAttributeList(nullptr, capacity, 0, &bytes);
      if (bytes == 0) {
        error_ = GetLastError();
        return;
      }
      auto *storage = HeapAlloc(GetProcessHeap(), 0, bytes);
      if (!storage) {
        error_ = ERROR_NOT_ENOUGH_MEMORY;
        return;
      }
      auto *list = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage);
      if (!InitializeProcThreadAttributeList(list, capacity, 0, &bytes)) {
        error_ = GetLastError();
        HeapFree(GetProcessHeap(), 0, storage);
        return;
      }
      list_ = list;
      if ((log_ && !add(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, log_)) ||
          (job_ && !add(PROC_THREAD_ATTRIBUTE_JOB_LIST, job_))) {
        error_ = GetLastError();
      }
    }

    attributes_t(const attributes_t &) = delete;
    attributes_t &operator=(const attributes_t &) = delete;

    ~attributes_t() {
      if (list_) {
        DeleteProcThreadAttributeList(list_);
        HeapFree(GetProcessHeap(), 0, list_);
      }
    }

    DWORD error() const noexcept {
      return error_;
    }

    LPPROC_THREAD_ATTRIBUTE_LIST get() const noexcept {
      return error_ == ERROR_SUCCESS ? list_ : nullptr;
    }

  private:
    bool add(DWORD_PTR key, HANDLE &value) noexcept {
      return UpdateProcThreadAttribute(list_, 0, key, &value, sizeof(value), nullptr, nullptr) != FALSE;
    }

    HANDLE log_;
    HANDLE job_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
    DWORD error_ = ERROR_SUCCESS;
  };
}  // namespace win_launch
