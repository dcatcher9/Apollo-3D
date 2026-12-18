/**
 * @file src/offline_sbs_file_handle.h
 * @brief Own a CreateFileW result and inspect a pinned file without reopening its path.
 */
#pragma once

#include <cstdint>
#include <utility>
#include <windows.h>

namespace offline_sbs::safe_filesystem {
  class unique_handle_t {
  public:
    unique_handle_t() = default;

    explicit unique_handle_t(const HANDLE handle):
        handle_(handle) {
    }

    ~unique_handle_t() {
      reset();
    }

    unique_handle_t(const unique_handle_t &) = delete;
    unique_handle_t &operator=(const unique_handle_t &) = delete;

    unique_handle_t(unique_handle_t &&other) noexcept:
        handle_(std::exchange(other.handle_, INVALID_HANDLE_VALUE)) {
    }

    unique_handle_t &operator=(unique_handle_t &&other) noexcept {
      if (this != &other) {
        reset();
        handle_ = std::exchange(other.handle_, INVALID_HANDLE_VALUE);
      }
      return *this;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
      return handle_ != INVALID_HANDLE_VALUE;
    }

    [[nodiscard]] HANDLE get() const noexcept {
      return handle_;
    }

    void reset(const HANDLE replacement = INVALID_HANDLE_VALUE) noexcept {
      if (handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(handle_);
      }
      handle_ = replacement;
    }

  private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
  };

  inline std::uint64_t file_bytes(const BY_HANDLE_FILE_INFORMATION &info) {
    return (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32u) | info.nFileSizeLow;
  }

  struct file_info_t {
    BY_HANDLE_FILE_INFORMATION info {};
    DWORD error = ERROR_SUCCESS;

    explicit file_info_t(HANDLE file) {
      if (!GetFileInformationByHandle(file, &info)) {
        error = GetLastError();
        if (error == ERROR_SUCCESS) {
          error = ERROR_INVALID_DATA;
        }
      }
    }

    [[nodiscard]] bool regular() const {
      return error == ERROR_SUCCESS &&
             !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    }
  };
}  // namespace offline_sbs::safe_filesystem
