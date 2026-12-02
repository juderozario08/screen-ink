#include "platform/system.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstdlib>
#include <iostream>
#include <string>

namespace screen_ink::sys {

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"screen-ink";
constexpr int kFirstHotkeyId = 1;

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Quotes one argument for CreateProcess / the Run key (MSVC argv rules).
std::wstring quote_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += c;
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out += c;
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    return out + L"\"";
}

std::wstring command_line(const std::vector<std::string>& args) {
    std::wstring cmd = quote_arg(widen(executable_path()));
    for (const auto& a : args) cmd += L" " + quote_arg(widen(a));
    return cmd;
}

UINT virtual_key(const std::string& key) {
    if (key.size() == 1 && ((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9'))) {
        return static_cast<UINT>(key[0]);
    }
    if (key == "SPACE") return VK_SPACE;
    if (key.size() >= 2 && key[0] == 'F') {
        const int n = std::atoi(key.c_str() + 1);
        if (n >= 1 && n <= 24) return static_cast<UINT>(VK_F1 + n - 1);
    }
    return 0;
}

} // namespace

const char* default_hotkey_text() { return "Win+F4"; }
const char* super_key_name() { return "Win"; }
const char* alt_key_name() { return "Alt"; }

std::string executable_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return "";
        if (n < buf.size()) {
            buf.resize(n);
            return narrow(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

std::string state_dir() {
    const wchar_t* base = _wgetenv(L"LOCALAPPDATA");
    if (!base || !*base) return "";
    const std::wstring dir = std::wstring(base) + L"\\screen-ink";
    CreateDirectoryW(dir.c_str(), nullptr);
    return narrow(dir);
}

long spawn_self_detached(const std::vector<std::string>& args) {
    std::wstring cmd = command_line(args);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // No console window for the child; it shows only its overlays.
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi)) {
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<long>(pi.dwProcessId);
}

bool process_alive(long pid) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

bool terminate_process(long pid) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    const bool ok = TerminateProcess(h, 0) != FALSE;
    CloseHandle(h);
    return ok;
}

bool acquire_instance_lock(const std::string& path) {
    // No write sharing: a second daemon can't open it while this one runs.
    // Not inheritable, so started overlays don't keep it open.
    HANDLE h = CreateFileW(widen(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    SetEndOfFile(h);
    const std::string pid = std::to_string(static_cast<long>(GetCurrentProcessId())) + "\n";
    DWORD written = 0;
    WriteFile(h, pid.data(), static_cast<DWORD>(pid.size()), &written, nullptr);
    FlushFileBuffers(h);
    // Deliberately left open: the lock lasts as long as the process.
    return true;
}

long locked_instance_pid(const std::string& path) {
    const std::wstring wpath = widen(path);
    // If we can open it for writing, no daemon holds it.
    HANDLE probe = CreateFileW(wpath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
        return 0;
    }
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    char buf[32]{};
    DWORD n = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &n, nullptr);
    CloseHandle(h);
    return n > 0 ? std::strtol(buf, nullptr, 10) : 0;
}

bool run_hotkey_loop(const std::vector<Hotkey>& hotkeys, const std::function<void(std::size_t)>& on_press,
                     std::string& error) {
    std::vector<int> registered;
    for (std::size_t i = 0; i < hotkeys.size(); ++i) {
        const Hotkey& hotkey = hotkeys[i];
        const int id = kFirstHotkeyId + static_cast<int>(i);
        const UINT vk = virtual_key(hotkey.key);
        UINT mods = MOD_NOREPEAT;
        if (hotkey.mods & MOD_CTRL) mods |= MOD_CONTROL;
        if (hotkey.mods & MOD_ALT) mods |= MOD_ALT;
        if (hotkey.mods & MOD_SHIFT) mods |= MOD_SHIFT;
        if (hotkey.mods & MOD_SUPER) mods |= MOD_WIN;
        if (vk != 0 && RegisterHotKey(nullptr, id, mods, vk)) {
            registered.push_back(id);
            continue;
        }
        const std::string why = vk == 0 ? "unsupported key " + hotkey.key
                                         : "RegisterHotKey failed; another application (or Windows) "
                                           "already uses this shortcut";
        if (i == 0) {
            error = why;
            return false;
        }
        std::cerr << "[screen-ink] Warning: shortcut " << (i + 1) << " not registered: " << why << "\n";
    }
    MSG msg{};
    // GetMessage sleeps until a message arrives: no CPU while idle.
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_HOTKEY) {
            const int id = static_cast<int>(msg.wParam);
            if (id >= kFirstHotkeyId && id < kFirstHotkeyId + static_cast<int>(hotkeys.size())) {
                on_press(static_cast<std::size_t>(id - kFirstHotkeyId));
            }
        }
    }
    for (int id : registered) UnregisterHotKey(nullptr, id);
    return true;
}

void allow_foreground_handoff() {
    AllowSetForegroundWindow(ASFW_ANY);
}

void prepare_daemon_process() {
    // When started from the Run key, Windows gives this console program a console
    // window; let it go so nothing stays on screen.
    FreeConsole();
}

bool install_autostart(const Hotkey&, const std::string& hotkey_text, const Hotkey&,
                       bool& needs_start, std::string& message) {
    needs_start = false;
    const std::wstring cmd = command_line({"--daemon", "--hotkey", hotkey_text});
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        message = "could not open the Run registry key";
        return false;
    }
    const LONG rc = RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                                   static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        message = "could not write the Run registry value";
        return false;
    }
    needs_start = true;
    message = "added HKCU\\...\\Run\\screen-ink (starts at login)";
    return true;
}

bool uninstall_autostart(std::string& message) {
    HKEY key = nullptr;
    bool removed = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        removed = RegDeleteValueW(key, kRunValue) == ERROR_SUCCESS;
        RegCloseKey(key);
    }
    message = removed ? "removed HKCU\\...\\Run\\screen-ink" : "no login entry was installed";
    return true;
}

} // namespace screen_ink::sys
