#pragma once

// OS services used by the launcher: the background hotkey daemon, starting and
// stopping processes, and starting the daemon at login. Implemented per OS in
// system_win.cpp, system_mac.mm and system_linux.cpp (+ system_posix.cpp).

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace screen_ink::sys {

enum Modifier : unsigned {
    MOD_CTRL = 1u << 0,
    MOD_ALT = 1u << 1,
    MOD_SHIFT = 1u << 2,
    MOD_SUPER = 1u << 3, // Windows key / Command / Super
};

struct Hotkey {
    unsigned mods = 0;
    // Upper case: "F1".."F20", "A".."Z", "0".."9" or "SPACE".
    std::string key;
};

// The hotkey used when none is given, as text ("Super+F4", or "Cmd+F4" on macOS).
const char* default_hotkey_text();
// What the Super modifier is called on this OS ("Win", "Cmd" or "Super").
const char* super_key_name();
// What the Alt modifier is called on this OS ("Alt", or "Option" on macOS).
const char* alt_key_name();

// Absolute path of this executable.
std::string executable_path();
// Per-user directory for small state files (created if missing). Empty on failure.
std::string state_dir();

// Starts this executable with `args`, detached from the caller (no console,
// own session). Returns its process id, or 0 on failure.
long spawn_self_detached(const std::vector<std::string>& args);
bool process_alive(long pid);
// Asks the process to exit (SIGTERM; TerminateProcess on Windows).
bool terminate_process(long pid);
// Lets the next process this one starts or signals take the foreground
// (Windows only restricts this; no-op elsewhere).
void allow_foreground_handoff();

// Takes an exclusive, process-lifetime lock on `path` and writes this process's
// id into it. False if another live process holds it.
bool acquire_instance_lock(const std::string& path);
// The process id stored in `path` if the process holding its lock is still
// running, else 0.
long locked_instance_pid(const std::string& path);

// Registers `hotkeys` system-wide and blocks forever, calling `on_press(i)` on
// the calling thread each time hotkeys[i] is pressed, without polling (zero CPU
// while idle). Returns false with `error` set if hotkeys[0] cannot be
// registered; the others are optional (a warning is printed if one fails).
bool run_hotkey_loop(const std::vector<Hotkey>& hotkeys, const std::function<void(std::size_t)>& on_press,
                     std::string& error);

// Called once at daemon start: detaches from the console it was started from
// and makes exited children clean themselves up.
void prepare_daemon_process();

// Makes `<exe> --daemon --hotkey <text>` start at login (or, where a daemon can't
// grab keys, such as Wayland, binds `hotkey` to `<exe> --toggle` and
// `show_hide_hotkey` to `<exe> --show-hide` in the desktop's own shortcut settings). `needs_start` is set when the caller should
// also start the daemon now (it isn't, e.g., when launchd already started it).
// `message` describes what was done.
bool install_autostart(const Hotkey& hotkey, const std::string& hotkey_text, const Hotkey& show_hide_hotkey,
                       bool& needs_start, std::string& message);
bool uninstall_autostart(std::string& message);

} // namespace screen_ink::sys
