#include "platform/platform.hpp"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef SCREEN_INK_HAS_WAYLAND
#include <wayland-client.h>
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

namespace screen_ink {

namespace {

constexpr const char* kSocketPath = "/tmp/screen-ink.sock";

class LinuxPlatform final : public IPlatform {
public:
    LinuxPlatform() {
        const char* wl = std::getenv("WAYLAND_DISPLAY");
        const char* x11 = std::getenv("DISPLAY");
        is_wayland_ = (wl != nullptr && wl[0] != '\0');
        has_x11_ = (x11 != nullptr && x11[0] != '\0');
    }

    ~LinuxPlatform() override {
        stop_live_capture();
        close_ipc_socket();
#ifdef SCREEN_INK_HAS_X11
        if (x11_display_ != nullptr && x11_owns_display_) {
            XCloseDisplay(x11_display_);
            x11_display_ = nullptr;
        }
#endif
    }

    void configure_overlay_window(void* native_handle) override {
        auto* sdl_win = static_cast<SDL_Window*>(native_handle);
        if (!sdl_win) {
            return;
        }
#ifdef SCREEN_INK_HAS_WAYLAND
        if (is_wayland_) {
            SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
            auto* wl_disp = static_cast<wl_display*>(
                SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
            auto* wl_surf = static_cast<wl_surface*>(
                SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
            if (wl_disp && wl_surf && !wl_compositor_) {
                wl_registry* reg = wl_display_get_registry(wl_disp);
                static const wl_registry_listener reg_listener = {
                    [](void* data, wl_registry* r, uint32_t id, const char* iface, uint32_t ver) {
                        auto* self = static_cast<LinuxPlatform*>(data);
                        if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
                            self->wl_compositor_ = static_cast<wl_compositor*>(
                                wl_registry_bind(r, id, &wl_compositor_interface, ver < 4 ? ver : 4));
                        }
                    },
                    [](void*, wl_registry*, uint32_t) {}
                };
                wl_registry_add_listener(reg, &reg_listener, this);
                wl_display_roundtrip(wl_disp);
                wl_registry_destroy(reg);
            }
            return;
        }
#endif
#ifdef SCREEN_INK_HAS_X11
        if (has_x11_) {
            ensure_x11_display(sdl_win);
        }
#endif
    }

    void set_click_through(void* native_handle, bool enabled) override {
        auto* sdl_win = static_cast<SDL_Window*>(native_handle);
        if (!sdl_win) {
            return;
        }
        SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
#ifdef SCREEN_INK_HAS_WAYLAND
        if (is_wayland_) {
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
                wl_surface_commit(wl_surf);
            }
            return;
        }
#endif
#ifdef SCREEN_INK_HAS_X11
        if (has_x11_) {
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

    // Focus follows the pointer to the window under the (now click-through) overlay.
    void yield_focus() override {
#ifdef SCREEN_INK_HAS_X11
        if (!is_wayland_ && x11_display_) {
            XSetInputFocus(x11_display_, PointerRoot, RevertToPointerRoot, CurrentTime);
            XFlush(x11_display_);
        }
#endif
    }

    bool register_hotkeys() override {
        start_ipc_server();
#ifdef SCREEN_INK_HAS_X11
        if (!is_wayland_ && has_x11_) {
            if (!x11_display_) {
                x11_display_ = XOpenDisplay(nullptr);
                x11_owns_display_ = (x11_display_ != nullptr);
            }
            if (x11_display_) {
                Window root = DefaultRootWindow(x11_display_);
                const unsigned int mods[] = {
                    ControlMask | Mod1Mask,
                    ControlMask | Mod1Mask | LockMask,
                    ControlMask | Mod1Mask | Mod2Mask,
                    ControlMask | Mod1Mask | LockMask | Mod2Mask
                };
                KeyCode key_d = XKeysymToKeycode(x11_display_, XK_d);
                KeyCode key_z = XKeysymToKeycode(x11_display_, XK_z);
                for (unsigned int m : mods) {
                    if (key_d != 0) XGrabKey(x11_display_, key_d, m, root, False, GrabModeAsync, GrabModeAsync);
                    if (key_z != 0) XGrabKey(x11_display_, key_z, m, root, False, GrabModeAsync, GrabModeAsync);
                }
                XSelectInput(x11_display_, root, KeyPressMask);
                XFlush(x11_display_);
                return true;
            }
        }
#endif
        return ipc_fd_ >= 0;
    }

    HotkeyAction poll_hotkey() override {
        HotkeyAction ipc_act = poll_ipc_socket();
        if (ipc_act != HotkeyAction::NONE) {
            return ipc_act;
        }
#ifdef SCREEN_INK_HAS_X11
        if (!is_wayland_ && x11_display_) {
            KeyCode key_d = XKeysymToKeycode(x11_display_, XK_d);
            KeyCode key_z = XKeysymToKeycode(x11_display_, XK_z);
            while (XPending(x11_display_) > 0) {
                XEvent ev{};
                XNextEvent(x11_display_, &ev);
                if (ev.type == KeyPress) {
                    if (ev.xkey.keycode == key_d) return HotkeyAction::TOGGLE_DRAW;
                    if (ev.xkey.keycode == key_z) return HotkeyAction::TOGGLE_ZOOM;
                }
            }
        }
#endif
        return HotkeyAction::NONE;
    }

    bool capture_single_frame(CaptureFrame& out) override {
#ifdef SCREEN_INK_HAS_X11
        if (!is_wayland_ && has_x11_) {
            return capture_x11_frame(out);
        }
#endif
        if (is_wayland_) {
            return capture_wayland_ppm_pipe(out);
        }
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

    bool start_ipc_server() override {
        if (ipc_fd_ >= 0) {
            return true;
        }
        ::unlink(kSocketPath);
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            return false;
        }
        int flags = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, kSocketPath, sizeof(addr.sun_path) - 1);

        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
            ::listen(fd, 8) < 0) {
            ::close(fd);
            return false;
        }
        ipc_fd_ = fd;
        return true;
    }

    bool send_cli_command(const std::string& command) override {
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            return false;
        }
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, kSocketPath, sizeof(addr.sun_path) - 1);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            ::close(fd);
            return false;
        }
        ssize_t n = ::write(fd, command.data(), command.size());
        ::close(fd);
        return n > 0;
    }

private:
    void close_ipc_socket() {
        if (ipc_fd_ >= 0) {
            ::close(ipc_fd_);
            ipc_fd_ = -1;
            ::unlink(kSocketPath);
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

    bool capture_wayland_ppm_pipe(CaptureFrame& out) {
        FILE* pipe = ::popen("grim -t ppm - 2>/dev/null", "r");
        if (!pipe) {
            return false;
        }
        char magic[8]{};
        int w = 0, h = 0, maxval = 0;
        if (std::fscanf(pipe, "%7s %d %d %d", magic, &w, &h, &maxval) != 4 ||
            std::strcmp(magic, "P6") != 0 || w <= 0 || h <= 0 || maxval != 255) {
            ::pclose(pipe);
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
        const int w = DisplayWidth(x11_display_, screen);
        const int h = DisplayHeight(x11_display_, screen);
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
                shminfo.shmid = shmget(IPC_PRIVATE,
                    static_cast<std::size_t>(img->bytes_per_line) * static_cast<std::size_t>(img->height),
                    IPC_CREAT | 0600);
                if (shminfo.shmid >= 0) {
                    shminfo.shmaddr = img->data = static_cast<char*>(shmat(shminfo.shmid, nullptr, 0));
                    shminfo.readOnly = False;
                    if (shminfo.shmaddr != reinterpret_cast<char*>(-1) &&
                        XShmAttach(x11_display_, &shminfo)) {
                        XShmGetImage(x11_display_, root, img, 0, 0, AllPlanes);
                        out.width = w;
                        out.height = h;
                        out.bgra_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
                        for (int y = 0; y < h; ++y) {
                            std::memcpy(
                                out.bgra_pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4u,
                                img->data + static_cast<std::size_t>(y) * static_cast<std::size_t>(img->bytes_per_line),
                                static_cast<std::size_t>(w) * 4u);
                        }
                        XShmDetach(x11_display_, &shminfo);
                        shmdt(shminfo.shmaddr);
                        shmctl(shminfo.shmid, IPC_RMID, nullptr);
                        XDestroyImage(img);
                        return true;
                    }
                    if (shminfo.shmaddr != reinterpret_cast<char*>(-1)) {
                        shmdt(shminfo.shmaddr);
                    }
                    shmctl(shminfo.shmid, IPC_RMID, nullptr);
                }
                XDestroyImage(img);
            }
        }
#endif
        XImage* img = XGetImage(x11_display_, root, 0, 0,
                                static_cast<unsigned int>(w), static_cast<unsigned int>(h),
                                AllPlanes, ZPixmap);
        if (!img) {
            return false;
        }
        out.width = w;
        out.height = h;
        out.bgra_pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
        for (int y = 0; y < h; ++y) {
            std::memcpy(
                out.bgra_pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4u,
                img->data + static_cast<std::size_t>(y) * static_cast<std::size_t>(img->bytes_per_line),
                static_cast<std::size_t>(w) * 4u);
        }
        XDestroyImage(img);
        return true;
    }

    Display* x11_display_ = nullptr;
    bool x11_owns_display_ = false;
#endif

#ifdef SCREEN_INK_HAS_WAYLAND
    wl_compositor* wl_compositor_ = nullptr;
#endif

    bool is_wayland_ = false;
    bool has_x11_ = false;
    bool live_active_ = false;
    int ipc_fd_ = -1;
};

} // namespace

std::unique_ptr<IPlatform> create_platform() {
    return std::make_unique<LinuxPlatform>();
}

} // namespace screen_ink
