#pragma once

// Starting and quitting the overlay from a global hotkey: the background daemon,
// `--toggle`, and installing the daemon to run at login. Platform-neutral; the
// OS work is in platform/system.hpp.

#include "platform/system.hpp"

#include <optional>
#include <string>

namespace screen_ink {

// Parses "Super+F4", "cmd+f4", "Ctrl+Alt+Shift+K" ... (case-insensitive; Win, Cmd,
// Command, Meta and Super all mean the Super key; Option means Alt).
std::optional<sys::Hotkey> parse_hotkey(const std::string& text);
// Canonical text for a hotkey, e.g. "Ctrl+Shift+F4" or "Cmd+F4".
std::string format_hotkey(const sys::Hotkey& hotkey);

// Quits a running overlay if there is one, else starts one. Returns an exit code.
int toggle_overlay();
// Runs the hotkey daemon (blocks). Returns an exit code.
int run_daemon(const std::string& hotkey_text);
// Installs the daemon to start at login and starts it. With no hotkey given,
// asks for one on stdin (Enter keeps the default).
int install_daemon(const std::optional<std::string>& hotkey_text);
int uninstall_daemon();

// Hotkey parsing checks for --self-test. Returns true when all pass.
bool self_test_hotkeys();

} // namespace screen_ink
