#include "platform/system.hpp"

#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<X11/Xlib.h>)
#define SCREEN_INK_HAS_X11 1
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif
#endif

extern char** environ;

namespace screen_ink::sys {

namespace {

constexpr const char* kGnomeSchema = "org.gnome.settings-daemon.plugins.media-keys";
constexpr const char* kGnomeBindingPath =
    "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/screen-ink/";
constexpr const char* kGnomeShowHidePath =
    "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/screen-ink-show-hide/";

bool env_set(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr && v[0] != '\0';
}

bool is_wayland() { return env_set("WAYLAND_DISPLAY"); }

std::string home_dir() {
    const char* home = std::getenv("HOME");
    return home ? home : "";
}

void make_dirs(const std::string& path) {
    for (std::size_t i = 1; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            mkdir(path.substr(0, i).c_str(), 0755);
        }
    }
}

std::string config_dir() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    return (xdg && xdg[0]) ? std::string(xdg) : home_dir() + "/.config";
}

std::string autostart_path() { return config_dir() + "/autostart/screen-ink-daemon.desktop"; }

// Runs a command (no shell); returns its exit status (-1 on failure) and stdout.
int run_command(std::vector<std::string> args, std::string* out = nullptr) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    int pipe_fds[2] = {-1, -1};
    if (out && pipe(pipe_fds) != 0) {
        return -1;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (out) {
        posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
    } else {
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    }
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (out) {
        close(pipe_fds[1]);
        if (rc == 0) {
            char buf[512];
            ssize_t n = 0;
            while ((n = read(pipe_fds[0], buf, sizeof(buf))) > 0) out->append(buf, static_cast<std::size_t>(n));
        }
        close(pipe_fds[0]);
    }
    if (rc != 0) {
        return -1;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// "Super+F4" style hotkey -> GNOME accelerator "<Super>F4".
std::string gnome_accelerator(const Hotkey& hk) {
    std::string accel;
    if (hk.mods & MOD_CTRL) accel += "<Control>";
    if (hk.mods & MOD_ALT) accel += "<Alt>";
    if (hk.mods & MOD_SHIFT) accel += "<Shift>";
    if (hk.mods & MOD_SUPER) accel += "<Super>";
    if (hk.key == "SPACE") {
        accel += "space";
    } else if (hk.key.size() == 1) {
        accel += static_cast<char>(std::tolower(static_cast<unsigned char>(hk.key[0])));
    } else {
        accel += hk.key;
    }
    return accel;
}

// GVariant text for a single-quoted string.
std::string gvariant_string(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'' || c == '\\') out += '\\';
        out += c;
    }
    return out + "'";
}

bool gnome_available() {
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    if (!desktop || std::string(desktop).find("GNOME") == std::string::npos) {
        return false;
    }
    std::string out;
    return run_command({"gsettings", "get", kGnomeSchema, "custom-keybindings"}, &out) == 0;
}

// The custom-keybindings list, as GVariant text, with our path added or removed.
std::string gnome_binding_list(bool add) {
    std::string current;
    run_command({"gsettings", "get", kGnomeSchema, "custom-keybindings"}, &current);
    std::vector<std::string> paths;
    std::size_t pos = 0;
    while ((pos = current.find('\'', pos)) != std::string::npos) {
        const std::size_t end = current.find('\'', pos + 1);
        if (end == std::string::npos) break;
        std::string p = current.substr(pos + 1, end - pos - 1);
        if (p != kGnomeBindingPath && p != kGnomeShowHidePath) paths.push_back(p);
        pos = end + 1;
    }
    if (add) {
        paths.push_back(kGnomeBindingPath);
        paths.push_back(kGnomeShowHidePath);
    }
    if (paths.empty()) return "@as []";
    std::string list = "[";
    for (std::size_t i = 0; i < paths.size(); ++i) {
        if (i) list += ", ";
        list += gvariant_string(paths[i]);
    }
    return list + "]";
}

bool set_gnome_binding(const char* path, const char* name, const std::string& command, const Hotkey& hk) {
    const std::string relocatable = std::string(kGnomeSchema) + ".custom-keybinding:" + path;
    return run_command({"gsettings", "set", relocatable, "name", name}) == 0 &&
           run_command({"gsettings", "set", relocatable, "command", command}) == 0 &&
           run_command({"gsettings", "set", relocatable, "binding", gnome_accelerator(hk)}) == 0;
}

bool install_gnome_binding(const Hotkey& hk, const Hotkey& show_hide, std::string& message) {
    const std::string exe = "\"" + executable_path() + "\"";
    const bool ok =
        set_gnome_binding(kGnomeBindingPath, "screen-ink", exe + " --toggle", hk) &&
        set_gnome_binding(kGnomeShowHidePath, "screen-ink show/hide toolbar", exe + " --show-hide", show_hide) &&
        run_command({"gsettings", "set", kGnomeSchema, "custom-keybindings", gnome_binding_list(true)}) == 0;
    message = ok ? "GNOME shortcuts: " + gnome_accelerator(hk) + " runs `" + exe + " --toggle`, " +
                       gnome_accelerator(show_hide) + " runs `" + exe + " --show-hide`"
                 : "could not set the GNOME custom shortcuts with gsettings";
    return ok;
}

#ifdef SCREEN_INK_HAS_X11
bool g_grab_failed = false;
int grab_error_handler(Display*, XErrorEvent* ev) {
    if (ev->error_code == BadAccess) g_grab_failed = true;
    return 0;
}
#endif

} // namespace

const char* default_hotkey_text() { return "Super+F4"; }
const char* super_key_name() { return "Super"; }
const char* alt_key_name() { return "Alt"; }

std::string executable_path() {
    char buf[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string();
}

std::string state_dir() {
    const char* xdg = std::getenv("XDG_STATE_HOME");
    const std::string base = (xdg && xdg[0]) ? std::string(xdg) : home_dir() + "/.local/state";
    if (base.empty() || base[0] != '/') {
        return "";
    }
    const std::string dir = base + "/screen-ink";
    make_dirs(dir);
    return dir;
}

bool run_hotkey_loop(const std::vector<Hotkey>& hotkeys, const std::function<void(std::size_t)>& on_press,
                     std::string& error) {
    if (is_wayland()) {
        error = "Wayland does not let applications grab global hotkeys. Run "
                "`screen-ink --install` to bind them in your desktop's shortcut settings, "
                "or bind shortcuts to `screen-ink --toggle` and `screen-ink --show-hide` yourself";
        return false;
    }
#ifdef SCREEN_INK_HAS_X11
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        error = "cannot open the X display";
        return false;
    }
    struct Grab {
        KeyCode code;
        unsigned int mods;
        std::size_t index;
    };
    std::vector<Grab> grabs;
    const Window root = DefaultRootWindow(dpy);
    for (std::size_t i = 0; i < hotkeys.size(); ++i) {
        const Hotkey& hotkey = hotkeys[i];
        std::string sym_name = hotkey.key;
        if (sym_name == "SPACE") {
            sym_name = "space";
        } else if (sym_name.size() == 1) {
            sym_name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(sym_name[0])));
        }
        const KeySym sym = XStringToKeysym(sym_name.c_str());
        const KeyCode code = (sym != NoSymbol) ? XKeysymToKeycode(dpy, sym) : 0;
        unsigned int mods = 0;
        if (hotkey.mods & MOD_CTRL) mods |= ControlMask;
        if (hotkey.mods & MOD_ALT) mods |= Mod1Mask;
        if (hotkey.mods & MOD_SHIFT) mods |= ShiftMask;
        if (hotkey.mods & MOD_SUPER) mods |= Mod4Mask;

        std::string why;
        if (code == 0) {
            why = "unsupported key " + hotkey.key;
        } else {
            g_grab_failed = false;
            XErrorHandler old = XSetErrorHandler(&grab_error_handler);
            // Also grab with Caps Lock / Num Lock on, which X counts as modifiers.
            for (unsigned int extra : {0u, static_cast<unsigned>(LockMask), static_cast<unsigned>(Mod2Mask),
                                       static_cast<unsigned>(LockMask | Mod2Mask)}) {
                XGrabKey(dpy, code, mods | extra, root, False, GrabModeAsync, GrabModeAsync);
            }
            XSync(dpy, False);
            XSetErrorHandler(old);
            if (!g_grab_failed) {
                grabs.push_back({code, mods, i});
                continue;
            }
            why = "another application already uses this shortcut";
        }
        if (i == 0) {
            error = why;
            XCloseDisplay(dpy);
            return false;
        }
        std::cerr << "[screen-ink] Warning: shortcut " << (i + 1) << " not registered: " << why << "\n";
    }
    XSelectInput(dpy, root, KeyPressMask | KeyReleaseMask);
    // Holding the key auto-repeats; with detectable auto-repeat the repeats come
    // without releases, so only a press after a release counts.
    XkbSetDetectableAutoRepeat(dpy, True, nullptr);
    const unsigned int relevant = ControlMask | Mod1Mask | ShiftMask | Mod4Mask;
    KeyCode held = 0;
    for (;;) {
        XEvent ev{};
        XNextEvent(dpy, &ev); // blocks until an event: no CPU while idle
        if (ev.type == KeyRelease) {
            if (ev.xkey.keycode == held) held = 0;
            continue;
        }
        if (ev.type != KeyPress || ev.xkey.keycode == held) {
            continue;
        }
        for (const Grab& g : grabs) {
            if (g.code == ev.xkey.keycode && g.mods == (ev.xkey.state & relevant)) {
                held = g.code;
                on_press(g.index);
                break;
            }
        }
    }
#else
    (void)hotkeys;
    (void)on_press;
    error = "built without X11 support";
    return false;
#endif
}

bool install_autostart(const Hotkey& hotkey, const std::string& hotkey_text, const Hotkey& show_hide_hotkey,
                       bool& needs_start, std::string& message) {
    needs_start = false;
    if (is_wayland()) {
        if (gnome_available()) {
            return install_gnome_binding(hotkey, show_hide_hotkey, message);
        }
        message = "Wayland does not let applications grab global hotkeys, and this is not GNOME. "
                  "Add a custom shortcut for " + hotkey_text + " in your desktop's keyboard "
                  "settings that runs:\n    \"" + executable_path() + "\" --toggle\n"
                  "and one that shows / hides the toolbar:\n    \"" + executable_path() + "\" --show-hide";
        return false;
    }
    const std::string path = autostart_path();
    make_dirs(config_dir() + "/autostart");
    std::ofstream f(path, std::ios::trunc);
    if (!f) {
        message = "could not write " + path;
        return false;
    }
    f << "[Desktop Entry]\n"
      << "Type=Application\n"
      << "Name=screen-ink hotkey daemon\n"
      << "Comment=Starts and quits the screen-ink overlay with " << hotkey_text << "\n"
      << "Exec=\"" << executable_path() << "\" --daemon --hotkey " << hotkey_text << "\n"
      << "NoDisplay=true\n"
      << "X-GNOME-Autostart-enabled=true\n";
    needs_start = true;
    message = "autostart entry " + path + " installed";
    return true;
}

bool uninstall_autostart(std::string& message) {
    message.clear();
    if (unlink(autostart_path().c_str()) == 0) {
        message = "removed autostart entry " + autostart_path();
    }
    std::string bindings;
    if (run_command({"gsettings", "get", kGnomeSchema, "custom-keybindings"}, &bindings) == 0 &&
        (bindings.find(kGnomeBindingPath) != std::string::npos ||
         bindings.find(kGnomeShowHidePath) != std::string::npos)) {
        run_command({"gsettings", "set", kGnomeSchema, "custom-keybindings", gnome_binding_list(false)});
        for (const char* path : {kGnomeBindingPath, kGnomeShowHidePath}) {
            const std::string relocatable = std::string(kGnomeSchema) + ".custom-keybinding:" + path;
            for (const char* key : {"name", "command", "binding"}) {
                run_command({"gsettings", "reset", relocatable, key});
            }
        }
        if (!message.empty()) message += "; ";
        message += "removed the GNOME custom shortcuts";
    }
    if (message.empty()) message = "nothing was installed";
    return true;
}

} // namespace screen_ink::sys
