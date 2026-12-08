#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace screen_ink {

enum class HotkeyAction {
    NONE,
    TOGGLE_DRAW,
    TOGGLE_ZOOM,
    ESCAPE,
    QUIT          // `--quit` over IPC (the start/quit hotkey while running)
};

struct CaptureFrame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> bgra_pixels;

    bool valid() const {
        return width > 0 && height > 0 &&
               bgra_pixels.size() >= static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    }
};

class IPlatform {
public:
    virtual ~IPlatform() = default;

    // Called once before SDL's video subsystem starts, e.g. to pick SDL's video
    // driver (Linux: Wayland layer-shell, or X11 / XWayland).
    virtual void before_video_init() {}
    // Adds platform-specific window-creation properties (an SDL_PropertiesID)
    // before each overlay window is created.
    virtual void prepare_overlay_properties(std::uint32_t /*sdl_props*/) {}
    // Tells the platform which monitor (SDL_DisplayID) an overlay window covers,
    // right after the window is created.
    virtual void assign_overlay_display(void* /*native_handle*/, std::uint32_t /*display_id*/) {}
    // False where overlay windows can't be hidden and shown again (Wayland layer
    // surfaces): the app then "hides" one by presenting a clear, click-through frame.
    virtual bool can_hide_windows() const { return true; }
    // True if an overlay may be exactly the size of its monitor. Otherwise it
    // stays one pixel short, so GPU drivers / compositors don't treat it as a
    // full-screen window and drop its transparency.
    virtual bool overlay_may_cover_monitor() const { return presents_from_cpu(); }

    virtual void configure_overlay_window(void* native_handle) = 0;
    virtual void set_click_through(void* native_handle, bool enabled) = 0;
    // Gives keyboard focus back to the app/window the user was using, when the
    // overlay steps aside (toolbar hidden, click-through on).
    virtual void yield_focus() {}
    // While the toolbar shows, take Esc system-wide, so it hides the toolbar even
    // when another app has keyboard focus (delivered as HotkeyAction::ESCAPE).
    virtual void set_escape_hotkey(bool /*enabled*/) {}

    // Sets up whatever poll_hotkey() reads (IPC commands); the app has no global
    // hotkeys of its own: the start/quit hotkey belongs to the daemon.
    virtual bool register_hotkeys() = 0;
    virtual HotkeyAction poll_hotkey() = 0;

    // Chooses which monitor capture_single_frame()/live capture read from: the one
    // the given window is on. Backends that only capture one screen can ignore it.
    virtual void select_capture_monitor(void* /*native_handle*/) {}

    virtual bool capture_single_frame(CaptureFrame& out) = 0;
    virtual bool start_live_capture() = 0;
    virtual void stop_live_capture() = 0;
    virtual bool get_latest_frame(CaptureFrame& out) = 0;

    virtual float get_dpi_scale() const = 0;

    // CPU presentation for platforms where a transparent GL window can't be trusted
    // (on Windows, some GPU drivers show such a window as solid black on some
    // monitors). If begin_cpu_frame() returns a buffer, the caller renders off-screen,
    // reads the frame into it as bottom-up, premultiplied BGRA (width*height*4
    // bytes), then calls end_cpu_frame(), instead of swapping the window.
    virtual std::uint8_t* begin_cpu_frame(void* /*native_handle*/, int /*width*/, int /*height*/) {
        return nullptr;
    }
    virtual void end_cpu_frame(void* /*native_handle*/) {}
    virtual bool presents_from_cpu() const { return false; }
    // Releases per-window resources before the window is destroyed.
    virtual void forget_window(void* /*native_handle*/) {}

    // Identifies the virtual desktop (macOS Space) showing on the window's
    // monitor, so each desktop can keep its own drawing. 0 when unknown or not
    // supported: then every desktop shares one drawing.
    virtual std::uint64_t current_space(void* /*native_handle*/) { return 0; }
    // True (once) after the visible desktop changed on any monitor.
    virtual bool take_space_changed() { return false; }

    virtual bool start_ipc_server() { return false; }
    virtual bool send_cli_command(const std::string& /*command*/) { return false; }
};

std::unique_ptr<IPlatform> create_platform();

} // namespace screen_ink
