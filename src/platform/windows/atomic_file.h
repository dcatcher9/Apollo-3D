/**
 * @file src/platform/windows/atomic_file.h
 * @brief Staged file replacement and a sibling-file document lock for atomic writes.
 */
#pragma once

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <windows.h>

namespace file_handler {
  // Only the temporary file created by this operation may be removed on failure.
  class staged_file {
  public:
    explicit staged_file(std::filesystem::path target): target_(std::move(target)), temporary_(target_) {
      static std::atomic<unsigned long long> serial {0};
      temporary_ += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++serial);
      file_ = CreateFileW(temporary_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
      owned_ = file_ != INVALID_HANDLE_VALUE;
    }
    staged_file(const staged_file &) = delete;
    staged_file &operator=(const staged_file &) = delete;
    ~staged_file() {
      if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
      }
      if (owned_) {
        DeleteFileW(temporary_.c_str());
      }
    }
    bool append(std::string_view bytes) noexcept {
      DWORD written = 0;
      return file_ != INVALID_HANDLE_VALUE && bytes.size() <= MAXDWORD &&
             (bytes.empty() || (WriteFile(file_, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                                written == bytes.size()));
    }
    bool commit() noexcept {
      if (file_ == INVALID_HANDLE_VALUE || !FlushFileBuffers(file_)) {
        return false;
      }
      const bool closed = CloseHandle(file_);
      file_ = INVALID_HANDLE_VALUE;
      if (!closed || !MoveFileExW(temporary_.c_str(), target_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return false;
      }
      owned_ = false;
      return true;
    }

  private:
    std::filesystem::path target_, temporary_;
    HANDLE file_;
    bool owned_;
  };

  inline bool replace_contents(const std::filesystem::path &path, std::string_view bytes) {
    staged_file staged(path);
    return staged.append(bytes) && staged.commit();
  }

  // Lock a stable sibling, since the data file changes identity when replaced.
  // Windows releases the byte-range lock on close, including process exit.
  class document_lock {
  public:
    explicit document_lock(std::filesystem::path path) {
      path += L".lock";
      handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      OVERLAPPED offset {};
      if (handle_ == INVALID_HANDLE_VALUE || !LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset)) {
        const auto error = GetLastError();
        if (handle_ != INVALID_HANDLE_VALUE) {
          CloseHandle(handle_);
        }
        throw std::system_error(static_cast<int>(error), std::system_category(), "Cannot lock state file");
      }
    }
    document_lock(const document_lock &) = delete;
    document_lock &operator=(const document_lock &) = delete;
    ~document_lock() {
      OVERLAPPED offset {};
      UnlockFileEx(handle_, 0, 1, 0, &offset);
      CloseHandle(handle_);
    }
  private:
    HANDLE handle_;
  };
}
