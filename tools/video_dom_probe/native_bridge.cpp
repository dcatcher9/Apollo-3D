/**
 * Native messaging host for the unpacked Sunshine 3D extension. Chromium owns
 * its lifetime. Forward bounded geometry only to the local helper desktop.
 */
#define WIN32_LEAN_AND_MEAN
#include "tools/video_dom_probe/extension_protocol.h"
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <tlhelp32.h>

namespace {
  namespace ext = video_dom_probe::extension;
  constexpr std::string_view origin = "chrome-extension://jhlopembimeeidmidpohkbddnjlpkgpc/";

  // Chromium can launch through cmd.exe. Bind reports to the owning browser,
  // so a focus race cannot apply an Edge observation to a Chrome window.
  DWORD browser_pid() {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    DWORD current = GetCurrentProcessId();
    DWORD result = 0;
    for (unsigned depth = 0; depth < 5 && current; ++depth) {
      PROCESSENTRY32W entry {};
      entry.dwSize = sizeof(entry);
      DWORD parent = 0;
      if (Process32FirstW(snapshot, &entry)) {
        do {
          if (entry.th32ProcessID != current) continue;
          if (!_wcsicmp(entry.szExeFile, L"chrome.exe") || !_wcsicmp(entry.szExeFile, L"msedge.exe")) {
            result = current;
          }
          parent = entry.th32ParentProcessID;
          break;
        } while (Process32NextW(snapshot, &entry));
      }
      if (result) break;
      current = parent;
    }
    CloseHandle(snapshot);
    return result;
  }

  bool deliver(ext::packet_t packet, DWORD pid, ext::window_binding_t &binding, bool continuation = false) {
    packet.sent_ms = GetTickCount64();
    binding.expire(packet.sent_ms);
    if (packet.count) {
      packet.window = binding.target(packet.document, continuation, reinterpret_cast<std::uintptr_t>(GetForegroundWindow()));
      const auto window = reinterpret_cast<HWND>(packet.window);
      DWORD actual_pid = 0;
      if (!window || !IsWindow(window) || GetAncestor(window, GA_ROOT) != window ||
          !GetWindowThreadProcessId(window, &actual_pid) || actual_pid != pid) return false;
    } else if (!binding.release(packet)) {
      return false;
    }
    const auto receiver = FindWindowExW(HWND_MESSAGE, nullptr, ext::receiver_class, nullptr);
    if (!receiver) return false;
    packet.bridge = GetCurrentProcessId();
    packet.pid = pid;
    COPYDATASTRUCT payload {continuation ? ext::continuation_message_id : ext::message_id, sizeof(packet), &packet};
    DWORD_PTR result {};
    if (!SendMessageTimeoutW(receiver, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&payload),
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &result) || !result) return false;
    if (packet.count) binding = {packet.document, packet.window};
    return true;
  }

  // Echo only the worker's own token, sample time and acceptance bit.
  bool reply(long document, std::int64_t reported_ms, bool accepted) {
    char json[64];
    const auto size = std::snprintf(json, sizeof(json), "[%ld,%lld,%d]", document,
                                    static_cast<long long>(reported_ms), accepted ? 1 : 0);
    if (size <= 0 || size >= static_cast<int>(sizeof(json))) return false;
    const auto length = static_cast<std::uint32_t>(size);
    return std::fwrite(&length, sizeof(length), 1, stdout) == 1 &&
           std::fwrite(json, 1, length, stdout) == length && std::fflush(stdout) == 0;
  }
}  // namespace

int main(int argc, char **argv) {
  if (argc < 2 || std::string_view(argv[1]) != origin) return 2;
  const auto pid = browser_pid();
  if (!pid || _setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0) return 3;
  std::array<char, ext::max_bytes> input {};
  ext::window_binding_t binding;
  std::uint32_t length {};
  while (std::fread(&length, sizeof(length), 1, stdin) == 1) {
    if (!length || length > input.size() || std::fread(input.data(), 1, length, stdin) != length) break;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
    bool continuation = false;
    std::int64_t reported_ms {};
    const auto report = ext::decode({input.data(), length}, now, &continuation, &reported_ms);
    if (!report) continue;
    const bool accepted = deliver(*report, pid, binding, continuation);
    if (report->count && !continuation && !reply(report->document, reported_ms, accepted)) break;
  }
  deliver({}, pid, binding);
  return 0;
}
