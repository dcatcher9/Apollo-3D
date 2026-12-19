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

  void deliver(ext::packet_t packet, DWORD pid) {
    const auto receiver = FindWindowExW(HWND_MESSAGE, nullptr, ext::receiver_class, nullptr);
    if (!receiver) return;
    DWORD foreground_pid = 0;
    const auto foreground = GetForegroundWindow();
    GetWindowThreadProcessId(foreground, &foreground_pid);
    if (foreground_pid != pid) packet = {};
    packet.bridge = GetCurrentProcessId();
    packet.pid = pid;
    packet.window = reinterpret_cast<std::uintptr_t>(foreground);
    packet.sent_ms = GetTickCount64();
    COPYDATASTRUCT payload {ext::message_id, sizeof(packet), &packet};
    DWORD_PTR result {};
    SendMessageTimeoutW(receiver, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&payload),
                        SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &result);
  }
}  // namespace

int main(int argc, char **argv) {
  if (argc < 2 || std::string_view(argv[1]) != origin) return 2;
  const auto pid = browser_pid();
  if (!pid || _setmode(_fileno(stdin), _O_BINARY) < 0) return 3;
  std::array<char, ext::max_bytes> input {};
  std::uint32_t length {};
  while (std::fread(&length, sizeof(length), 1, stdin) == 1) {
    if (!length || length > input.size() || std::fread(input.data(), 1, length, stdin) != length) break;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
    const auto report = ext::decode({input.data(), length}, now);
    deliver(report.value_or(ext::packet_t {}), pid);
  }
  deliver({}, pid);
  return 0;
}
