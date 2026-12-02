#include "launcher.hpp"

#include "platform/platform.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

namespace screen_ink {

namespace {

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool is_function_key(const std::string& key) {
    if (key.size() < 2 || key.size() > 3 || key[0] != 'F') return false;
    if (!std::all_of(key.begin() + 1, key.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
    const int n = std::stoi(key.substr(1));
    return n >= 1 && n <= 20;
}

bool is_supported_key(const std::string& key) {
    if (key.size() == 1) {
        return (key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9');
    }
    return key == "SPACE" || is_function_key(key);
}

std::string daemon_lock_path() {
    const std::string dir = sys::state_dir();
    return dir.empty() ? std::string() : dir + "/daemon.pid";
}

// Sends a command (--quit, --show-hide) to a running overlay. False if none is
// listening.
bool send_to_overlay(const char* command) {
    auto platform = create_platform();
    return platform && platform->send_cli_command(command);
}

// Stops a running daemon (so a reinstall can take the hotkey) and waits for it.
void stop_running_daemon() {
    const std::string lock = daemon_lock_path();
    const long pid = lock.empty() ? 0 : sys::locked_instance_pid(lock);
    if (pid <= 0 || !sys::terminate_process(pid)) {
        return;
    }
    for (int i = 0; i < 40 && sys::locked_instance_pid(lock) != 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::cout << "Stopped the running daemon (pid " << pid << ").\n";
}

} // namespace

std::optional<sys::Hotkey> parse_hotkey(const std::string& text) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : text) {
        if (c == '+') {
            parts.push_back(upper(trim(cur)));
            cur.clear();
        } else {
            cur += c;
        }
    }
    parts.push_back(upper(trim(cur)));
    if (parts.empty() || parts.back().empty()) {
        return std::nullopt;
    }

    sys::Hotkey hk;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        const std::string& m = parts[i];
        unsigned bit = 0;
        if (m == "CTRL" || m == "CONTROL" || m == "CTL") bit = sys::MOD_CTRL;
        else if (m == "ALT" || m == "OPTION" || m == "OPT") bit = sys::MOD_ALT;
        else if (m == "SHIFT") bit = sys::MOD_SHIFT;
        else if (m == "SUPER" || m == "WIN" || m == "WINDOWS" || m == "CMD" || m == "COMMAND" ||
                 m == "META" || m == "SUPER_L") bit = sys::MOD_SUPER;
        if (bit == 0 || (hk.mods & bit) != 0) {
            return std::nullopt; // unknown or repeated modifier
        }
        hk.mods |= bit;
    }
    hk.key = parts.back();
    if (hk.key == "SPC") hk.key = "SPACE";
    if (!is_supported_key(hk.key)) {
        return std::nullopt;
    }
    // A bare letter, digit or Space would swallow normal typing everywhere.
    if (hk.mods == 0 && !is_function_key(hk.key)) {
        return std::nullopt;
    }
    return hk;
}

std::string format_hotkey(const sys::Hotkey& hk) {
    std::string out;
    if (hk.mods & sys::MOD_CTRL) out += "Ctrl+";
    if (hk.mods & sys::MOD_ALT) out += std::string(sys::alt_key_name()) + "+";
    if (hk.mods & sys::MOD_SHIFT) out += "Shift+";
    if (hk.mods & sys::MOD_SUPER) out += std::string(sys::super_key_name()) + "+";
    return out + (hk.key == "SPACE" ? std::string("Space") : hk.key);
}

sys::Hotkey show_hide_hotkey(const sys::Hotkey& start_quit) {
    sys::Hotkey hk = start_quit;
    hk.mods |= (hk.mods & sys::MOD_SHIFT) ? sys::MOD_ALT : sys::MOD_SHIFT;
    return hk;
}

int toggle_overlay() {
    if (send_to_overlay("--quit")) {
        std::cout << "Quit the running screen-ink overlay.\n";
        return 0;
    }
    if (sys::spawn_self_detached({"--show"}) == 0) {
        std::cerr << "[screen-ink] Could not start the overlay\n";
        return 1;
    }
    std::cout << "Started the screen-ink overlay.\n";
    return 0;
}

int run_daemon(const std::string& hotkey_text) {
    const auto hk = parse_hotkey(hotkey_text);
    if (!hk) {
        std::cerr << "[screen-ink] Invalid hotkey \"" << hotkey_text << "\"\n";
        return 2;
    }
    const std::string lock = daemon_lock_path();
    if (!lock.empty() && !sys::acquire_instance_lock(lock)) {
        std::cerr << "[screen-ink] A hotkey daemon is already running\n";
        return 0;
    }
    sys::prepare_daemon_process();
    const sys::Hotkey show_hide = show_hide_hotkey(*hk);
    std::cout << "[screen-ink] Daemon waiting for " << format_hotkey(*hk) << " (start / quit) and "
              << format_hotkey(show_hide) << " (show / hide the toolbar)" << std::endl;

    long child = 0;
    auto last_press = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    auto on_press = [&](std::size_t which) {
        // Ignore key bounce / a press while the previous one is still settling.
        const auto now = std::chrono::steady_clock::now();
        if (now - last_press < std::chrono::milliseconds(350)) {
            return;
        }
        last_press = now;

        // This process just received the hotkey, so it may hand the foreground
        // on: lets the overlay take keyboard focus when it shows its toolbar.
        sys::allow_foreground_handoff();
        if (which == 1) {
            send_to_overlay("--show-hide"); // nothing running: nothing to show
            return;
        }
        if (send_to_overlay("--quit")) {
            child = 0;
            return;
        }
        // Started but not listening for commands yet (or not answering): stop it.
        if (child != 0 && sys::process_alive(child)) {
            sys::terminate_process(child);
            child = 0;
            return;
        }
        child = sys::spawn_self_detached({"--show", "--hotkey", format_hotkey(*hk)});
    };

    std::string error;
    if (!sys::run_hotkey_loop({*hk, show_hide}, on_press, error)) {
        std::cerr << "[screen-ink] Cannot register " << format_hotkey(*hk) << ": " << error << "\n";
        return 1;
    }
    return 0;
}

int install_daemon(const std::optional<std::string>& hotkey_text) {
    std::optional<sys::Hotkey> hk;
    if (hotkey_text) {
        hk = parse_hotkey(*hotkey_text);
        if (!hk) {
            std::cerr << "Invalid hotkey \"" << *hotkey_text << "\"\n";
            return 2;
        }
    } else {
        std::cout << "Choose the shortcut that starts and quits screen-ink.\n"
                  << "Write it as modifiers and a key joined with +, for example\n"
                  << "  " << sys::default_hotkey_text() << "   Ctrl+Shift+F9   Ctrl+Shift+"
                  << sys::super_key_name() << "+F9\n"
                  << "Modifiers: Ctrl, Alt, Shift, " << sys::super_key_name()
                  << ". Keys: A-Z, 0-9, F1-F20, Space.\n";
        for (;;) {
            std::cout << "Shortcut [" << sys::default_hotkey_text() << "]: " << std::flush;
            std::string line;
            if (!std::getline(std::cin, line)) {
                line.clear(); // no terminal: take the default
            }
            line = trim(line);
            hk = parse_hotkey(line.empty() ? sys::default_hotkey_text() : line);
            if (hk) break;
            std::cout << "  \"" << line << "\" is not a valid shortcut; try again.\n";
            if (!std::cin) return 2;
        }
    }
    const std::string text = format_hotkey(*hk);

    stop_running_daemon();
    bool needs_start = false;
    std::string message;
    const bool ok = sys::install_autostart(*hk, text, show_hide_hotkey(*hk), needs_start, message);
    std::cout << (ok ? "" : "Warning: ") << message << "\n";
    if (!ok) {
        return 1;
    }
    if (needs_start) {
        if (sys::spawn_self_detached({"--daemon", "--hotkey", text}) == 0) {
            std::cerr << "Could not start the daemon now; it will start at next login.\n";
        }
    }
    std::cout << "Done. Press " << text << " to start screen-ink, and again to quit it.\n"
              << "Esc hides the toolbar (drawings stay); " << format_hotkey(show_hide_hotkey(*hk))
              << " shows it again (and hides it too).\n";
    return 0;
}

int uninstall_daemon() {
    std::string message;
    sys::uninstall_autostart(message);
    std::cout << message << "\n";
    stop_running_daemon();
    return 0;
}

bool self_test_hotkeys() {
    struct Case {
        const char* text;
        bool valid;
        unsigned mods;
        const char* key;
    };
    const Case cases[] = {
        {"Super+F4", true, sys::MOD_SUPER, "F4"},
        {"cmd+f4", true, sys::MOD_SUPER, "F4"},
        {"Win + F4", true, sys::MOD_SUPER, "F4"},
        {"Ctrl+Alt+Shift+k", true, sys::MOD_CTRL | sys::MOD_ALT | sys::MOD_SHIFT, "K"},
        {"Option+Space", true, sys::MOD_ALT, "SPACE"},
        {"F9", true, 0, "F9"},
        {"K", false, 0, ""},
        {"Ctrl+Ctrl+K", false, 0, ""},
        {"Hyper+K", false, 0, ""},
        {"Ctrl+", false, 0, ""},
        {"Ctrl+F25", false, 0, ""},
    };
    bool ok = true;
    for (const auto& c : cases) {
        const auto hk = parse_hotkey(c.text);
        const bool pass = c.valid ? (hk && hk->mods == c.mods && hk->key == c.key) : !hk;
        if (!pass) {
            std::cerr << "[FAIL] parse_hotkey(\"" << c.text << "\")\n";
            ok = false;
        }
    }
    const auto start = parse_hotkey("Super+F4");
    const auto shifted = parse_hotkey("Ctrl+Shift+F9");
    if (!start || show_hide_hotkey(*start).mods != (sys::MOD_SUPER | sys::MOD_SHIFT) || !shifted ||
        show_hide_hotkey(*shifted).mods != (sys::MOD_CTRL | sys::MOD_SHIFT | sys::MOD_ALT)) {
        std::cerr << "[FAIL] show_hide_hotkey\n";
        ok = false;
    }
    if (ok) std::cout << "[PASS] Hotkey parsing\n";
    return ok;
}

} // namespace screen_ink
