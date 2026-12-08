#include "platform/platform.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#ifdef SCREEN_INK_HAS_WAYLAND
#include <wayland-client.h>
#ifdef SCREEN_INK_HAS_LAYER_SHELL
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#endif
#endif

#if defined(__has_include)
#if __has_include(<X11/Xlib.h>)
#define SCREEN_INK_HAS_X11 1
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#if __has_include(<X11/extensions/shape.h>)
#include <X11/extensions/shape.h>
#define SCREEN_INK_HAS_XSHAPE 1
#endif
#if __has_include(<X11/extensions/XShm.h>)
#include <sys/ipc.h>
#include <sys/shm.h>
#include <X11/extensions/XShm.h>
#define SCREEN_INK_HAS_XSHM 1
#endif
#endif
#endif

// Linux backend. Three ways to put the overlay on screen, picked at start-up
// (before_video_init):
//
//  * Wayland + wlr-layer-shell (Hyprland, Sway, river, KDE, ...): each overlay is
//    an SDL window whose wl_surface gets a layer-shell role on the "overlay"
//    layer, anchored to every edge of its monitor. That is the only way to stay
//    above every window (and panels) and not be tiled by a tiling compositor.
//    Click-through empties the input region and drops keyboard focus. Screen
//    capture uses `grim` (wlr-screencopy).
//  * X11, and Wayland desktops without layer-shell (GNOME) through XWayland:
//    always-on-top borderless windows, XShape for click-through, XGetImage /
//    XShm for capture, and an Esc key grab while the toolbar shows.
//  * Plain Wayland (no layer-shell, no XWayland): a best-effort normal window.
//
// Commands from `--toggle` / `--show-hide` / `--zoom` arrive over a UNIX socket
// in $XDG_RUNTIME_DIR.

namespace screen_ink {

namespace {

std::string socket_path() {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (runtime != nullptr && runtime[0] == '/') {
        return std::string(runtime) + "/screen-ink.sock";
    }
    return "/tmp/screen-ink-" + std::to_string(::getuid()) + ".sock";
}

bool env_set(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr && v[0] != '\0';
}

enum class Backend { UNKNOWN, LAYER_SHELL, X11, WAYLAND_PLAIN };

#ifdef SCREEN_INK_HAS_LAYER_SHELL
// Asks a compositor, over a short-lived connection of our own, whether it offers
// zwlr_layer_shell_v1.
bool compositor_has_layer_shell() {
    wl_display* dpy = wl_display_connect(nullptr);
    if (dpy == nullptr) {
        return false;
    }
    bool found = false;
    wl_registry* reg = wl_display_get_registry(dpy);
    static const wl_registry_listener listener = {
        [](void* data, wl_registry*, uint32_t, const char* iface, uint32_t) {
            if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
                *static_cast<bool*>(data) = true;
            }
        },
        [](void*, wl_registry*, uint32_t) {},
    };
    wl_registry_add_listener(reg, &listener, &found);
    wl_display_roundtrip(dpy);
    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);
    return found;
}
#endif

class LinuxPlatform final : public IPlatform {
public:
    LinuxPlatform() {
        is_wayland_ = env_set("WAYLAND_DISPLAY");
        has_x11_ = env_set("DISPLAY");
    }

    ~LinuxPlatform() override {
        stop_live_capture();
        close_ipc_socket();
#ifdef SCREEN_INK_HAS_LAYER_SHELL
        release_wayland();
#endif
#ifdef SCREEN_INK_HAS_X11
        if (esc_display_ != nullptr) {
            XCloseDisplay(esc_display_);
            esc_display_ = nullptr;
        }
        if (x11_display_ != nullptr && x11_owns_display_) {
            XCloseDisplay(x11_display_);
            x11_display_ = nullptr;
        }
#endif
    }

    // ---- Start-up -----------------------------------------------------------------

    void before_video_init() override {
        // The user can force a driver with SDL_VIDEO_DRIVER=x11 / wayland.
        const char* forced = std::getenv("SDL_VIDEO_DRIVER");
        const std::string want = forced ? forced : "";
        backend_ = Backend::X11;
        if (is_wayland_ && want != "x11") {
#ifdef SCREEN_INK_HAS_LAYER_SHELL
            if (compositor_has_layer_shell()) {
                backend_ = Backend::LAYER_SHELL;
                SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
                return;
            }
#endif
            if (has_x11_ && want != "wayland") {
                // No layer-shell (e.g. GNOME): a native Wayland window can't stay on
                // top, but an XWayland window can.
                SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
                std_cerr("This Wayland compositor has no layer-shell; using XWayland for the overlay.");
                return;
            }
            backend_ = Backend::WAYLAND_PLAIN;
        }
    }

    void prepare_overlay_properties(std::uint32_t sdl_props) override {
        resolve_backend();
        const auto props = static_cast<SDL_PropertiesID>(sdl_props);
        auto flags = static_cast<SDL_WindowFlags>(
            SDL_GetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, 0));
        if (backend_ == Backend::LAYER_SHELL) {
            // SDL makes the surface and its EGL window; we give it the layer role.
            // High pixel density: SDL then scales the buffer to the monitor's scale.
            SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_WAYLAND_SURFACE_ROLE_CUSTOM_BOOLEAN, true);
            flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
        } else if (backend_ == Backend::X11) {
            // Utility windows stay out of the taskbar and Alt+Tab, like Windows'
            // tool windows.
            flags |= SDL_WINDOW_UTILITY;
        }
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(flags));
    }

    void assign_overlay_display(void* native_handle, std::uint32_t display_id) override {
        if (native_handle != nullptr) {
            window_display_[static_cast<SDL_Window*>(native_handle)] = display_id;
        }
    }

    bool can_hide_windows() const override { return backend_ != Backend::LAYER_SHELL; }

    // Layer surfaces are never promoted to full-screen, so they can cover the
    // monitor exactly (and are sized by the compositor anyway).
    bool overlay_may_cover_monitor() const override { return backend_ == Backend::LAYER_SHELL; }

    // ---- Overlay windows ----------------------------------------------------------

    void configure_overlay_window(void* native_handle) override {
        auto* sdl_win = static_cast<SDL_Window*>(native_handle);
        if (!sdl_win) {
            return;
        }
        resolve_backend();
#ifdef SCREEN_INK_HAS_LAYER_SHELL
        if (backend_ == Backend::LAYER_SHELL) {
            ensure_layer_surface(sdl_win);
            return;
        }
#endif
#ifdef SCREEN_INK_HAS_WAYLAND
        if (backend_ == Backend::WAYLAND_PLAIN) {
            ensure_wayland_globals();
            return;
        }
#endif
#ifdef SCREEN_INK_HAS_X11
        if (backend_ == Backend::X11) {
            ensure_x11_display(sdl_win);
        }
#endif
    }

    void set_click_through(void* native_handle, bool enabled) override {
        auto* sdl_win = static_cast<SDL_Window*>(native_handle);
        if (!sdl_win) {
            return;
        }
        resolve_backend();
        SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
#ifdef SCREEN_INK_HAS_WAYLAND
        if (backend_ == Backend::LAYER_SHELL || backend_ == Backend::WAYLAND_PLAIN) {
            ensure_wayland_globals();
            auto* wl_surf = static_cast<wl_surface*>(
                SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
            if (wl_surf && wl_compositor_) {
                if (enabled) {
                    wl_region* empty_region = wl_compositor_create_region(wl_compositor_);
                    wl_surface_set_input_region(wl_surf, empty_region);
                    wl_region_destroy(empty_region);
                } else {
                    wl_surface_set_input_region(wl_surf, nullptr);
                }
#ifdef SCREEN_INK_HAS_LAYER_SHELL
                // Click-through also hands the keyboard back to the user's apps;
                // otherwise the overlay holds it so its shortcuts (and Esc) work.
                auto it = layers_.find(sdl_win);
                if (it != layers_.end() && it->second->surface != nullptr) {
                    zwlr_layer_surface_v1_set_keyboard_interactivity(
                        it->second->surface,
                        enabled ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE
                                : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
                }
#endif
                wl_surface_commit(wl_surf);
                if (wl_display_) wl_display_flush(wl_display_);
            }
            return;
        }
#endif
#ifdef SCREEN_INK_HAS_X11
        if (backend_ == Backend::X11) {
            ensure_x11_display(sdl_win);
            Window xwin = static_cast<Window>(
                SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
            if (x11_display_ && xwin != 0) {
#ifdef SCREEN_INK_HAS_XSHAPE
                if (enabled) {
                    XRectangle rect{0, 0, 0, 0};
                    XShapeCombineRectangles(x11_display_, xwin, ShapeInput, 0, 0, &rect, 0, ShapeSet, Unsorted);
                } else {
                    XShapeCombineMask(x11_display_, xwin, ShapeInput, 0, 0, None, ShapeSet);
                }
                XFlush(x11_display_);
#else
                (void)enabled;
#endif
            }
        }
#else
        (void)props;
        (void)enabled;
#endif
    }

    // Focus goes back to the app under the (now click-through) overlay. On
    // layer-shell, dropping keyboard interactivity (set_click_through) already did.
    void yield_focus() override {
#ifdef SCREEN_INK_HAS_X11
        if (backend_ == Backend::X11 && x11_display_) {
            XSetInputFocus(x11_display_, PointerRoot, RevertToPointerRoot, CurrentTime);
            XFlush(x11_display_);
        }
#endif
    }

    // While the toolbar shows, Esc hides it even if another X11 app took the
    // keyboard (a passive grab on the root window, read on its own connection).
    // Layer-shell overlays hold the keyboard while the toolbar shows, so they
    // always get Esc themselves.
    void set_escape_hotkey(bool enabled) override {
#ifdef SCREEN_INK_HAS_X11
        if (backend_ != Backend::X11 || enabled == esc_grabbed_) {
            return;
        }
        if (esc_display_ == nullptr) {
            esc_display_ = XOpenDisplay(nullptr);
            if (esc_display_ == nullptr) {
                return;
            }
        }
        const Window root = DefaultRootWindow(esc_display_);
        const KeyCode code = XKeysymToKeycode(esc_display_, XK_Escape);
        if (code == 0) {
            return;
        }
        // Also with Caps Lock / Num Lock on, which X counts as modifiers.
        for (unsigned int mods : {0u, static_cast<unsigned>(LockMask), static_cast<unsigned>(Mod2Mask),
                                  static_cast<unsigned>(LockMask | Mod2Mask)}) {
            if (enabled) {
                XGrabKey(esc_display_, code, mods, root, False, GrabModeAsync, GrabModeAsync);
            } else {
                XUngrabKey(esc_display_, code, mods, root);
            }
        }
        XSync(esc_display_, False);
        esc_grabbed_ = enabled;
#else
        (void)enabled;
#endif
    }

    bool register_hotkeys() override {
        return start_ipc_server(); // commands arrive over the IPC socket
    }

    // Called every frame: also the place to handle our own Wayland / X11 events.
    HotkeyAction poll_hotkey() override {
#ifdef SCREEN_INK_HAS_LAYER_SHELL
        dispatch_wayland();
#endif
#ifdef SCREEN_INK_HAS_X11
        if (esc_display_ != nullptr) {
            while (XPending(esc_display_) > 0) {
                XEvent ev{};
                XNextEvent(esc_display_, &ev);
                if (ev.type == KeyPress && esc_grabbed_ &&
                    XLookupKeysym(&ev.xkey, 0) == XK_Escape) {
                    return HotkeyAction::ESCAPE;
                }
            }
        }
#endif
        return poll_ipc_socket();
    }

    void forget_window(void* native_handle) override {
        auto* sdl_win = static_cast<SDL_Window*>(native_handle);
#ifdef SCREEN_INK_HAS_LAYER_SHELL
        auto it = layers_.find(sdl_win);
        if (it != layers_.end()) {
            if (it->second->surface != nullptr) {
                zwlr_layer_surface_v1_destroy(it->second->surface);
            }
            layers_.erase(it);
        }
#endif
        window_display_.erase(sdl_win);
    }

    // ---- Screen capture -----------------------------------------------------------

    void select_capture_monitor(void* native_handle) override {
        has_capture_rect_ = false;
        auto it = window_display_.find(static_cast<SDL_Window*>(native_handle));
        if (it != window_display_.end()) {
            SDL_Rect r{};
            if (SDL_GetDisplayBounds(static_cast<SDL_DisplayID>(it->second), &r) && r.w > 0 && r.h > 0) {
                capture_rect_ = r;
                has_capture_rect_ = true;
            }
        }
    }

    bool capture_single_frame(CaptureFrame& out) override {
        if (is_wayland_ && backend_ != Backend::X11) {
            // Let the compositor show the frame in which the overlay was cleared.
            SDL_Delay(50);
            if (capture_grim(out)) {
                return true;
            }
        } else if (is_wayland_) {
            // XWayland: grim sees native Wayland windows too, where it works
            // (wlroots compositors); X11 capture only sees X11 windows.
            if (capture_grim(out)) {
                return true;
            }
        }
#ifdef SCREEN_INK_HAS_X11
        if (has_x11_) {
            return capture_x11_frame(out);
        }
#endif
        return false;
    }

    bool start_live_capture() override {
        live_active_ = true;
        return true;
    }

    void stop_live_capture() override {
        live_active_ = false;
    }

    bool get_latest_frame(CaptureFrame& out) override {
        if (!live_active_) {
            return false;
        }
        return capture_single_frame(out);
    }

    float get_dpi_scale() const override {
        if (const char* scale_env = std::getenv("GDK_SCALE")) {
            float v = std::strtof(scale_env, nullptr);
            if (v > 0.5f) return v;
        }
        return 1.0f;
    }

    // ---- IPC ----------------------------------------------------------------------

    bool start_ipc_server() override {
        if (ipc_fd_ >= 0) {
            return true;
        }
        const std::string path = socket_path();
        ::unlink(path.c_str());
        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            return false;
        }
        int flags = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);

        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
            ::listen(fd, 8) < 0) {
            ::close(fd);
            return false;
        }
        ipc_fd_ = fd;
        return true;
    }

    bool send_cli_command(const std::string& command) override {
        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            return false;
        }
        const std::string path = socket_path();
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            ::close(fd);
            return false;
        }
        ssize_t n = ::write(fd, command.data(), command.size());
        ::close(fd);
        return n > 0;
    }

private:
    // Before SDL starts, the backend is a guess; afterwards SDL's actual driver
    // decides (e.g. SDL may have been unable to use Wayland).
    void resolve_backend() {
        if (backend_resolved_) {
            return;
        }
        const char* driver = SDL_GetCurrentVideoDriver();
        if (driver == nullptr) {
            return; // video not started yet
        }
        backend_resolved_ = true;
        const bool sdl_wayland = std::strcmp(driver, "wayland") == 0;
        if (!sdl_wayland) {
            backend_ = Backend::X11;
        } else if (backend_ != Backend::LAYER_SHELL) {
            backend_ = Backend::WAYLAND_PLAIN;
        }
    }

    static void std_cerr(const char* msg) { std::fprintf(stderr, "[screen-ink] %s\n", msg); }

    void close_ipc_socket() {
        if (ipc_fd_ >= 0) {
            ::close(ipc_fd_);
            ipc_fd_ = -1;
            ::unlink(socket_path().c_str());
        }
    }

    HotkeyAction poll_ipc_socket() {
        if (ipc_fd_ < 0) {
            return HotkeyAction::NONE;
        }
        int client = ::accept(ipc_fd_, nullptr, nullptr);
        if (client < 0) {
            return HotkeyAction::NONE;
        }
        char buf[128]{};
        ssize_t n = ::read(client, buf, sizeof(buf) - 1);
        ::close(client);
        if (n <= 0) {
            return HotkeyAction::NONE;
        }
        std::string cmd(buf, static_cast<std::size_t>(n));
        if (cmd.find("--show-hide") != std::string::npos) {
            return HotkeyAction::TOGGLE_DRAW;
        }
        if (cmd.find("--quit") != std::string::npos) {
            return HotkeyAction::QUIT;
        }
        if (cmd.find("--zoom") != std::string::npos) {
            return HotkeyAction::TOGGLE_ZOOM;
        }
        if (cmd.find("--toggle") != std::string::npos) {
            return HotkeyAction::TOGGLE_DRAW;
        }
        return HotkeyAction::NONE;
    }

    // Reads the selected monitor (or every monitor) with grim, as PPM.
    bool capture_grim(CaptureFrame& out) {
        std::string cmd = "grim -t ppm";
        if (has_capture_rect_) {
            char geometry[96];
            std::snprintf(geometry, sizeof(geometry), " -g '%d,%d %dx%d'", capture_rect_.x, capture_rect_.y,
                          capture_rect_.w, capture_rect_.h);
            cmd += geometry;
        }
        cmd += " - 2>/dev/null";
        FILE* pipe = ::popen(cmd.c_str(), "r");
        if (!pipe) {
            return false;
        }
        char magic[8]{};
        int w = 0, h = 0, maxval = 0;
        if (std::fscanf(pipe, "%7s %d %d %d", magic, &w, &h, &maxval) != 4 ||
            std::strcmp(magic, "P6") != 0 || w <= 0 || h <= 0 || maxval != 255) {
            ::pclose(pipe);
            if (!warned_no_grim_) {
                warned_no_grim_ = true;
                std_cerr("Screen capture needs `grim` on Wayland (install it from your package manager)");
            }
            return false;
        }
        (void)std::fgetc(pipe);
        std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3u);
        std::size_t got = std::fread(rgb.data(), 1, rgb.size(), pipe);
        ::pclose(pipe);
        if (got != rgb.size()) {
            return false;
        }
        out.width = w;
        out.height = h;
        out.bgra_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
        for (std::size_t i = 0, p = 0; i < rgb.size(); i += 3, p += 4) {
            out.bgra_pixels[p + 0] = rgb[i + 2];
            out.bgra_pixels[p + 1] = rgb[i + 1];
            out.bgra_pixels[p + 2] = rgb[i + 0];
            out.bgra_pixels[p + 3] = 255;
        }
        return true;
    }

#ifdef SCREEN_INK_HAS_WAYLAND
    // Binds the globals we need on SDL's own connection, on a private event queue
    // (dispatched in poll_hotkey) so our listeners never run inside SDL's.
    void ensure_wayland_globals() {
        if (wl_display_ != nullptr) {
            return;
        }
        wl_display_ = static_cast<wl_display*>(SDL_GetPointerProperty(
            SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, nullptr));
        if (wl_display_ == nullptr) {
            return;
        }
        queue_ = wl_display_create_queue(wl_display_);
        auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(wl_display_));
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue_);
        registry_ = wl_display_get_registry(wrapper);
        wl_proxy_wrapper_destroy(wrapper);
        static const wl_registry_listener reg_listener = {
            [](void* data, wl_registry* r, uint32_t id, const char* iface, uint32_t ver) {
                static_cast<LinuxPlatform*>(data)->on_global(r, id, iface, ver);
            },
            [](void*, wl_registry*, uint32_t) {},
        };
        wl_registry_add_listener(registry_, &reg_listener, this);
        wl_display_roundtrip_queue(wl_display_, queue_); // globals
        wl_display_roundtrip_queue(wl_display_, queue_); // output names
    }

    void on_global(wl_registry* r, uint32_t id, const char* iface, uint32_t ver) {
        if (std::strcmp(iface, wl_compositor_interface.name) == 0 && wl_compositor_ == nullptr) {
            wl_compositor_ = static_cast<wl_compositor*>(
                wl_registry_bind(r, id, &wl_compositor_interface, ver < 4 ? ver : 4));
        }
#ifdef SCREEN_INK_HAS_LAYER_SHELL
        else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0 && layer_shell_ == nullptr) {
            layer_shell_ = static_cast<zwlr_layer_shell_v1*>(
                wl_registry_bind(r, id, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4));
        } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
            auto out = std::make_unique<Output>();
            out->output = static_cast<wl_output*>(wl_registry_bind(r, id, &wl_output_interface, ver < 4 ? ver : 4));
            static const wl_output_listener out_listener = {
                [](void* data, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*,
                   const char* model, int32_t) { static_cast<Output*>(data)->model = model ? model : ""; },
                [](void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {},
                [](void*, wl_output*) {},
                [](void*, wl_output*, int32_t) {},
                [](void* data, wl_output*, const char* name) { static_cast<Output*>(data)->name = name ? name : ""; },
                [](void* data, wl_output*, const char* desc) {
                    static_cast<Output*>(data)->description = desc ? desc : "";
                },
            };
            wl_output_add_listener(out->output, &out_listener, out.get());
            outputs_.push_back(std::move(out));
        }
#endif
    }
#endif

#ifdef SCREEN_INK_HAS_LAYER_SHELL
    struct Output {
        wl_output* output = nullptr;
        std::string name;        // connector, e.g. "DP-1"
        std::string description; // what SDL uses as the display name
        std::string model;
    };

    struct Layer {
        SDL_Window* window = nullptr;
        zwlr_layer_surface_v1* surface = nullptr;
        int width = 0;
        int height = 0;
        bool size_pending = false;
        bool closed = false;
    };

    // The wl_output showing an SDL display. SDL 3.4+ says so directly; before
    // that, match the name SDL gives the display (the output's description, or
    // its model), then fall back to the order outputs were announced in, which
    // is the order SDL lists displays in.
    wl_output* output_for_display(SDL_DisplayID id) {
        const SDL_PropertiesID props = SDL_GetDisplayProperties(id);
        if (auto* o = static_cast<wl_output*>(SDL_GetPointerProperty(props, "SDL.display.wayland.wl_output", nullptr))) {
            return o;
        }
        const char* sdl_name = SDL_GetDisplayName(id);
        const std::string name = sdl_name ? sdl_name : "";
        if (!name.empty()) {
            for (const auto& o : outputs_) {
                if (!o->description.empty() && o->description == name) return o->output;
            }
            for (const auto& o : outputs_) {
                if (!o->model.empty() && o->model == name) return o->output;
            }
            for (const auto& o : outputs_) {
                if (!o->name.empty() && name.find("(" + o->name + ")") != std::string::npos) return o->output;
            }
        }
        int count = 0;
        SDL_DisplayID* ids = SDL_GetDisplays(&count);
        wl_output* match = nullptr;
        if (ids != nullptr) {
            for (int i = 0; i < count; ++i) {
                if (ids[i] == id && static_cast<std::size_t>(i) < outputs_.size() && count ==
                                                                   static_cast<int>(outputs_.size())) {
                    match = outputs_[static_cast<std::size_t>(i)]->output;
                }
            }
            SDL_free(ids);
        }
        return match; // nullptr: the compositor picks (the focused monitor)
    }

    void ensure_layer_surface(SDL_Window* win) {
        ensure_wayland_globals();
        if (layer_shell_ == nullptr || layers_.count(win) != 0) {
            return;
        }
        auto* surf = static_cast<wl_surface*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
        if (surf == nullptr) {
            return;
        }
        wl_output* output = nullptr;
        auto disp = window_display_.find(win);
        if (disp != window_display_.end()) {
            output = output_for_display(static_cast<SDL_DisplayID>(disp->second));
        }

        auto layer = std::make_unique<Layer>();
        layer->window = win;
        layer->surface = zwlr_layer_shell_v1_get_layer_surface(layer_shell_, surf, output,
                                                               ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "screen-ink");
        static const zwlr_layer_surface_v1_listener listener = {
            [](void* data, zwlr_layer_surface_v1* s, uint32_t serial, uint32_t w, uint32_t h) {
                auto* l = static_cast<Layer*>(data);
                zwlr_layer_surface_v1_ack_configure(s, serial);
                if (w > 0 && h > 0 && (static_cast<int>(w) != l->width || static_cast<int>(h) != l->height)) {
                    l->width = static_cast<int>(w);
                    l->height = static_cast<int>(h);
                    l->size_pending = true;
                }
            },
            [](void* data, zwlr_layer_surface_v1*) { static_cast<Layer*>(data)->closed = true; },
        };
        zwlr_layer_surface_v1_add_listener(layer->surface, &listener, layer.get());
        // The whole monitor, over panels too (-1: ignore their exclusive zones).
        zwlr_layer_surface_v1_set_anchor(layer->surface, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_size(layer->surface, 0, 0);
        zwlr_layer_surface_v1_set_exclusive_zone(layer->surface, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(layer->surface,
                                                         ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
        layers_[win] = std::move(layer);
        // An initial commit without a buffer; the compositor answers with the size.
        wl_surface_commit(surf);
        wl_display_roundtrip_queue(wl_display_, queue_);
        apply_layer_sizes();
    }

    void apply_layer_sizes() {
        for (auto& [win, layer] : layers_) {
            if (layer->size_pending) {
                layer->size_pending = false;
                SDL_SetWindowSize(win, layer->width, layer->height);
            }
            if (layer->closed && layer->surface != nullptr) {
                // The compositor dropped it (its monitor went away); the app
                // removes the overlay when SDL reports the display gone.
                zwlr_layer_surface_v1_destroy(layer->surface);
                layer->surface = nullptr;
            }
        }
    }

    void dispatch_wayland() {
        if (wl_display_ == nullptr || queue_ == nullptr) {
            return;
        }
        // SDL's event pump reads the socket; this runs what landed in our queue.
        wl_display_dispatch_queue_pending(wl_display_, queue_);
        apply_layer_sizes();
    }

    void release_wayland() {
        for (auto& [win, layer] : layers_) {
            if (layer->surface != nullptr) zwlr_layer_surface_v1_destroy(layer->surface);
        }
        layers_.clear();
        for (auto& o : outputs_) {
            if (o->output != nullptr) {
                if (wl_output_get_version(o->output) >= WL_OUTPUT_RELEASE_SINCE_VERSION) {
                    wl_output_release(o->output);
                } else {
                    wl_output_destroy(o->output);
                }
            }
        }
        outputs_.clear();
        if (layer_shell_ != nullptr) {
            zwlr_layer_shell_v1_destroy(layer_shell_);
            layer_shell_ = nullptr;
        }
        if (wl_compositor_ != nullptr) {
            wl_compositor_destroy(wl_compositor_);
            wl_compositor_ = nullptr;
        }
        if (registry_ != nullptr) {
            wl_registry_destroy(registry_);
            registry_ = nullptr;
        }
        if (wl_display_ != nullptr) {
            wl_display_flush(wl_display_);
        }
        if (queue_ != nullptr) {
            wl_event_queue_destroy(queue_);
            queue_ = nullptr;
        }
        wl_display_ = nullptr;
    }

    zwlr_layer_shell_v1* layer_shell_ = nullptr;
    std::vector<std::unique_ptr<Output>> outputs_;
    std::unordered_map<SDL_Window*, std::unique_ptr<Layer>> layers_;
#endif

#ifdef SCREEN_INK_HAS_WAYLAND
    wl_display* wl_display_ = nullptr; // SDL's connection, not ours
    wl_event_queue* queue_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_compositor* wl_compositor_ = nullptr;
#endif

#ifdef SCREEN_INK_HAS_X11
    void ensure_x11_display(SDL_Window* sdl_win) {
        if (x11_display_ != nullptr) {
            return;
        }
        SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
        auto* d = static_cast<Display*>(
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr));
        if (d != nullptr) {
            x11_display_ = d;
            x11_owns_display_ = false;
        } else {
            x11_display_ = XOpenDisplay(nullptr);
            x11_owns_display_ = (x11_display_ != nullptr);
        }
    }

    // Copies an XImage (32 bits per pixel, BGRA in memory) into `out`.
    static bool copy_ximage(const XImage* img, int w, int h, CaptureFrame& out) {
        if (img == nullptr || img->bits_per_pixel != 32) {
            return false;
        }
        out.width = w;
        out.height = h;
        out.bgra_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
        for (int y = 0; y < h; ++y) {
            std::uint8_t* dst = out.bgra_pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4u;
            std::memcpy(dst, img->data + static_cast<std::size_t>(y) * static_cast<std::size_t>(img->bytes_per_line),
                        static_cast<std::size_t>(w) * 4u);
            for (int x = 0; x < w; ++x) dst[x * 4 + 3] = 255;
        }
        return true;
    }

    // Captures the selected monitor (SDL's X11 display bounds are in pixels of
    // the root window), or the whole root window.
    bool capture_x11_frame(CaptureFrame& out) {
        if (!x11_display_) {
            x11_display_ = XOpenDisplay(nullptr);
            x11_owns_display_ = (x11_display_ != nullptr);
        }
        if (!x11_display_) {
            return false;
        }
        int screen = DefaultScreen(x11_display_);
        Window root = RootWindow(x11_display_, screen);
        const int root_w = DisplayWidth(x11_display_, screen);
        const int root_h = DisplayHeight(x11_display_, screen);
        int x = 0, y = 0, w = root_w, h = root_h;
        if (has_capture_rect_) {
            x = std::max(0, capture_rect_.x);
            y = std::max(0, capture_rect_.y);
            w = std::min(capture_rect_.w, root_w - x);
            h = std::min(capture_rect_.h, root_h - y);
        }
        if (w <= 0 || h <= 0) {
            return false;
        }

#ifdef SCREEN_INK_HAS_XSHM
        if (XShmQueryExtension(x11_display_)) {
            XShmSegmentInfo shminfo{};
            XImage* img = XShmCreateImage(
                x11_display_, DefaultVisual(x11_display_, screen),
                static_cast<unsigned int>(DefaultDepth(x11_display_, screen)),
                ZPixmap, nullptr, &shminfo,
                static_cast<unsigned int>(w), static_cast<unsigned int>(h));
            if (img) {
                bool ok = false;
                shminfo.shmid = shmget(IPC_PRIVATE,
                    static_cast<std::size_t>(img->bytes_per_line) * static_cast<std::size_t>(img->height),
                    IPC_CREAT | 0600);
                if (shminfo.shmid >= 0) {
                    shminfo.shmaddr = img->data = static_cast<char*>(shmat(shminfo.shmid, nullptr, 0));
                    shminfo.readOnly = False;
                    if (shminfo.shmaddr != reinterpret_cast<char*>(-1)) {
                        if (XShmAttach(x11_display_, &shminfo)) {
                            ok = XShmGetImage(x11_display_, root, img, x, y, AllPlanes) &&
                                 copy_ximage(img, w, h, out);
                            XShmDetach(x11_display_, &shminfo);
                            XSync(x11_display_, False);
                        }
                        shmdt(shminfo.shmaddr);
                    }
                    shmctl(shminfo.shmid, IPC_RMID, nullptr);
                }
                img->data = nullptr; // the segment is gone; don't let XDestroyImage free it
                XDestroyImage(img);
                if (ok) {
                    return true;
                }
            }
        }
#endif
        XImage* img = XGetImage(x11_display_, root, x, y,
                                static_cast<unsigned int>(w), static_cast<unsigned int>(h),
                                AllPlanes, ZPixmap);
        const bool ok = copy_ximage(img, w, h, out);
        if (img) {
            XDestroyImage(img);
        }
        return ok;
    }

    Display* x11_display_ = nullptr;
    bool x11_owns_display_ = false;
    Display* esc_display_ = nullptr;
    bool esc_grabbed_ = false;
#endif

    std::unordered_map<SDL_Window*, std::uint32_t> window_display_;
    SDL_Rect capture_rect_{};
    bool has_capture_rect_ = false;
    Backend backend_ = Backend::UNKNOWN;
    bool backend_resolved_ = false;
    bool is_wayland_ = false;
    bool has_x11_ = false;
    bool live_active_ = false;
    bool warned_no_grim_ = false;
    int ipc_fd_ = -1;
};

} // namespace

std::unique_ptr<IPlatform> create_platform() {
    return std::make_unique<LinuxPlatform>();
}

} // namespace screen_ink
