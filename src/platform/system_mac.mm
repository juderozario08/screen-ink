#include "platform/system.hpp"

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>

#include <fcntl.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <climits>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>

extern char** environ;

namespace screen_ink::sys {

namespace {

constexpr const char* kAgentLabel = "dev.screen-ink.daemon";

int carbon_key_code(const std::string& key) {
    static const std::unordered_map<std::string, int> codes = {
        {"A", kVK_ANSI_A}, {"B", kVK_ANSI_B}, {"C", kVK_ANSI_C}, {"D", kVK_ANSI_D},
        {"E", kVK_ANSI_E}, {"F", kVK_ANSI_F}, {"G", kVK_ANSI_G}, {"H", kVK_ANSI_H},
        {"I", kVK_ANSI_I}, {"J", kVK_ANSI_J}, {"K", kVK_ANSI_K}, {"L", kVK_ANSI_L},
        {"M", kVK_ANSI_M}, {"N", kVK_ANSI_N}, {"O", kVK_ANSI_O}, {"P", kVK_ANSI_P},
        {"Q", kVK_ANSI_Q}, {"R", kVK_ANSI_R}, {"S", kVK_ANSI_S}, {"T", kVK_ANSI_T},
        {"U", kVK_ANSI_U}, {"V", kVK_ANSI_V}, {"W", kVK_ANSI_W}, {"X", kVK_ANSI_X},
        {"Y", kVK_ANSI_Y}, {"Z", kVK_ANSI_Z},
        {"0", kVK_ANSI_0}, {"1", kVK_ANSI_1}, {"2", kVK_ANSI_2}, {"3", kVK_ANSI_3},
        {"4", kVK_ANSI_4}, {"5", kVK_ANSI_5}, {"6", kVK_ANSI_6}, {"7", kVK_ANSI_7},
        {"8", kVK_ANSI_8}, {"9", kVK_ANSI_9},
        {"F1", kVK_F1}, {"F2", kVK_F2}, {"F3", kVK_F3}, {"F4", kVK_F4},
        {"F5", kVK_F5}, {"F6", kVK_F6}, {"F7", kVK_F7}, {"F8", kVK_F8},
        {"F9", kVK_F9}, {"F10", kVK_F10}, {"F11", kVK_F11}, {"F12", kVK_F12},
        {"F13", kVK_F13}, {"F14", kVK_F14}, {"F15", kVK_F15}, {"F16", kVK_F16},
        {"F17", kVK_F17}, {"F18", kVK_F18}, {"F19", kVK_F19}, {"F20", kVK_F20},
        {"SPACE", kVK_Space},
    };
    auto it = codes.find(key);
    return it == codes.end() ? -1 : it->second;
}

std::string home_dir() {
    const char* home = std::getenv("HOME");
    return home ? home : "";
}

std::string agent_plist_path() {
    return home_dir() + "/Library/LaunchAgents/" + kAgentLabel + ".plist";
}

std::string xml_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c; break;
        }
    }
    return out;
}

// Runs a command (no shell) and returns its exit status, or -1.
int run_command(std::vector<std::string> args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        return -1;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

std::string gui_domain() {
    return "gui/" + std::to_string(static_cast<long>(getuid()));
}

OSStatus hotkey_handler(EventHandlerCallRef, EventRef event, void* userdata) {
    const auto* cb = static_cast<const std::function<void(std::size_t)>*>(userdata);
    EventHotKeyID id{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(id), nullptr,
                          &id) != noErr || id.id == 0) {
        return noErr;
    }
    if (cb && *cb) (*cb)(static_cast<std::size_t>(id.id - 1));
    return noErr;
}

} // namespace

const char* default_hotkey_text() { return "Cmd+F4"; }
const char* super_key_name() { return "Cmd"; }
const char* alt_key_name() { return "Option"; }

std::string executable_path() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string raw(size, '\0');
    if (_NSGetExecutablePath(raw.data(), &size) != 0) {
        return "";
    }
    char resolved[PATH_MAX];
    return realpath(raw.c_str(), resolved) ? std::string(resolved) : std::string(raw.c_str());
}

std::string state_dir() {
    const std::string home = home_dir();
    if (home.empty()) {
        return "";
    }
    const std::string dir = home + "/Library/Application Support/screen-ink";
    mkdir(dir.c_str(), 0755);
    return dir;
}

bool run_hotkey_loop(const std::vector<Hotkey>& hotkeys, const std::function<void(std::size_t)>& on_press,
                     std::string& error) {
    @autoreleasepool {
        // A background app: no Dock icon, no menu bar. Carbon hot keys need no
        // Accessibility permission and wake the run loop only on a press.
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];

        EventTypeSpec spec{kEventClassKeyboard, kEventHotKeyPressed};
        auto* cb = const_cast<std::function<void(std::size_t)>*>(&on_press);
        InstallEventHandler(GetApplicationEventTarget(), &hotkey_handler, 1, &spec, cb, nullptr);

        for (std::size_t i = 0; i < hotkeys.size(); ++i) {
            const Hotkey& hotkey = hotkeys[i];
            const int code = carbon_key_code(hotkey.key);
            UInt32 mods = 0;
            if (hotkey.mods & MOD_CTRL) mods |= controlKey;
            if (hotkey.mods & MOD_ALT) mods |= optionKey;
            if (hotkey.mods & MOD_SHIFT) mods |= shiftKey;
            if (hotkey.mods & MOD_SUPER) mods |= cmdKey;

            std::string why;
            if (code < 0) {
                why = "unsupported key " + hotkey.key;
            } else {
                EventHotKeyRef ref = nullptr;
                const EventHotKeyID id{'SInk', static_cast<UInt32>(i + 1)};
                const OSStatus st = RegisterEventHotKey(static_cast<UInt32>(code), mods, id,
                                                        GetApplicationEventTarget(), 0, &ref);
                if (st == noErr) continue;
                why = "RegisterEventHotKey failed (" + std::to_string(st) +
                      "); another app may already use this shortcut";
            }
            if (i == 0) {
                error = why;
                return false;
            }
            std::cerr << "[screen-ink] Warning: shortcut " << (i + 1) << " not registered: " << why << "\n";
        }
        [NSApp run];
    }
    return true;
}

bool install_autostart(const Hotkey&, const std::string& hotkey_text, const Hotkey&,
                       bool& needs_start, std::string& message) {
    needs_start = false;
    const std::string exe = executable_path();
    const std::string plist = agent_plist_path();
    mkdir((home_dir() + "/Library/LaunchAgents").c_str(), 0755);
    {
        std::ofstream f(plist, std::ios::trunc);
        if (!f) {
            message = "could not write " + plist;
            return false;
        }
        f << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
             "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
          << "<plist version=\"1.0\">\n<dict>\n"
          << "  <key>Label</key><string>" << kAgentLabel << "</string>\n"
          << "  <key>ProgramArguments</key>\n  <array>\n"
          << "    <string>" << xml_escape(exe) << "</string>\n"
          << "    <string>--daemon</string>\n"
          << "    <string>--hotkey</string>\n"
          << "    <string>" << xml_escape(hotkey_text) << "</string>\n"
          << "  </array>\n"
          << "  <key>RunAtLoad</key><true/>\n"
          << "  <key>ProcessType</key><string>Interactive</string>\n"
          << "</dict>\n</plist>\n";
    }
    // Reload: drop any previous version of the agent, then start this one now.
    run_command({"launchctl", "bootout", gui_domain() + "/" + kAgentLabel});
    if (run_command({"launchctl", "bootstrap", gui_domain(), plist}) != 0) {
        message = "wrote " + plist + " but `launchctl bootstrap` failed; it will start at next login";
        return true;
    }
    message = "LaunchAgent " + plist + " installed and started (runs at login)";
    return true;
}

bool uninstall_autostart(std::string& message) {
    run_command({"launchctl", "bootout", gui_domain() + "/" + kAgentLabel});
    const std::string plist = agent_plist_path();
    if (unlink(plist.c_str()) == 0) {
        message = "removed LaunchAgent " + plist;
    } else {
        message = "no LaunchAgent was installed";
    }
    return true;
}

} // namespace screen_ink::sys
