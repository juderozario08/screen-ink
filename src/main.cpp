#include "app_state.hpp"
#include "core/camera.hpp"
#include "core/canvas.hpp"
#include "io/png_writer.hpp"
#include "launcher.hpp"
#include "platform/platform.hpp"
#include "platform/system.hpp"
#include "render/gl_renderer.hpp"
#include "render/hud.hpp"

#include <glad/gl.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <optional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace screen_ink {
namespace {

void print_help(const char* argv0) {
    const std::string hk = sys::default_hotkey_text();
    std::string show_hide = hk;
    if (auto parsed = parse_hotkey(hk)) show_hide = format_hotkey(show_hide_hotkey(*parsed));
    std::cout
        << "screen-ink - Cross-platform desktop screen annotation & live zoom utility\n\n"
        << "Usage: " << (argv0 ? argv0 : "screen-ink") << " [OPTIONS]\n\n"
        << "Options:\n"
        << "  (none), --show   Start the drawing overlay\n"
        << "  --toggle         Quit the running overlay, or start one if none is running\n"
        << "  --daemon         Run the background hotkey daemon: the hotkey runs --toggle\n"
        << "  --hotkey KEYS    Hotkey for --daemon / --install (default " << hk << ")\n"
        << "  --install        Start the daemon at login and now (asks for the hotkey\n"
        << "                   unless --hotkey is given)\n"
        << "  --uninstall      Remove the login entry and stop the daemon\n"
        << "  --show-hide      Show / hide the toolbar of a running overlay\n"
        << "  --zoom           Toggle zoom inspection on a running overlay\n"
        << "  --self-test      Run headless sanity checks and exit\n"
        << "  --help, -h       Show this help message and exit\n\n"
        << "Global hotkeys (with the daemon running; set with --install --hotkey KEYS):\n"
        << "  " << hk << std::string(hk.size() < 17 ? 17 - hk.size() : 1, ' ')
        << "Start screen-ink, or quit it if it is running\n"
        << "  " << show_hide << std::string(show_hide.size() < 17 ? 17 - show_hide.size() : 1, ' ')
        << "Show the toolbar after Esc hid it (or hide it)\n\n"
        << "In the overlay (Cmd works as Ctrl on macOS):\n"
        << "  Escape           Close the shortcuts list / exit zoom / hide the toolbar\n"
        << "                   (drawings stay on screen, clicks and typing go to your apps)\n"
        << "  I or ?           Show / hide the keyboard shortcuts (or the info button)\n"
        << "  P                Screenshot of the monitor under the mouse, with drawings,\n"
        << "                   saved to your Pictures folder\n"
        << "  C                Clear the drawings of this desktop on every monitor\n"
        << "  Delete           Clear the monitor under the mouse\n"
        << "  Ctrl+Z           Undo\n"
        << "  Ctrl+R           Redo (Ctrl+Y and Ctrl+Shift+Z also redo)\n"
        << "  1                Pen          2 / H  Highlighter\n"
        << "  3 / L            Line         4 / A  Arrow\n"
        << "  5 / R            Rectangle    6 / O  Ellipse\n"
        << "  [ and ]          Previous / next colour (or click a swatch)\n"
        << "  W                Cycle stroke width\n"
        << "  Mouse Wheel      Zoom in/out on that monitor (1.0x - 16.0x)\n"
        << "  Ctrl+= / Ctrl+-  Zoom in/out;  Ctrl+0  back to normal size\n"
        << "  Middle Mouse     Pan while zoomed\n\n"
        << "The overlay covers every monitor; the toolbar follows the mouse.\n";
}

// Every tool must produce drawable meshes, including degenerate input
// (single click, zero-length or tiny drags), without asserting.
int run_geometry_self_test() {
    const std::vector<std::vector<glm::vec2>> inputs{
        {{0.5f, 0.5f}},
        {{0.5f, 0.5f}, {0.5f, 0.5f}},
        {{0.5f, 0.5f}, {0.5001f, 0.5f}},
        {{0.1f, 0.2f}, {0.6f, 0.7f}},
        {{0.1f, 0.2f}, {0.3f, 0.25f}, {0.4f, 0.6f}, {0.2f, 0.9f}},
    };
    for (ToolType tool : kAllTools) {
        for (const auto& pts : inputs) {
            const auto meshes = build_stroke_meshes(tool, pts, 16.0f / 9.0f, 0.0026f);
            if (meshes.empty()) {
                std::cerr << "[FAIL] Tool " << static_cast<int>(tool) << " produced no geometry for "
                          << pts.size() << " point(s)\n";
                return 1;
            }
            for (const auto& m : meshes) {
                if (m.vertices.size() < 3) {
                    std::cerr << "[FAIL] Tool " << static_cast<int>(tool) << " produced an undrawable mesh\n";
                    return 1;
                }
            }
        }
    }
    std::cout << "[PASS] Geometry for all " << kAllTools.size() << " tools, including clicks and tiny drags\n";
    return 0;
}

int run_self_test() {
    Camera2D cam;
    cam.viewport_size = {1920.0f, 1080.0f};

    const std::array<float, 3> zoom_levels{1.0f, 4.0f, 16.0f};
    const std::array<glm::vec2, 5> test_world_pts{
        glm::vec2{0.0f, 0.0f},
        glm::vec2{0.25f, 0.75f},
        glm::vec2{0.5f, 0.5f},
        glm::vec2{0.8125f, 0.1875f},
        glm::vec2{1.0f, 1.0f}
    };

    float max_error = 0.0f;
    for (float z : zoom_levels) {
        cam.reset();
        if (z > 1.0f) {
            cam.zoom_at({960.0f, 540.0f}, z);
        }
        for (const auto& p : test_world_pts) {
            glm::vec2 screen = cam.world_to_screen(p);
            glm::vec2 round_trip = cam.screen_to_world(screen);
            float err = std::max(std::abs(round_trip.x - p.x), std::abs(round_trip.y - p.y));
            max_error = std::max(max_error, err);
            if (err >= 1e-5f) {
                std::cerr << "[FAIL] Camera2D round-trip error " << err
                          << " at zoom=" << z << "x for (" << p.x << ", " << p.y << ")\n";
                return 1;
            }
        }
    }

    // Verify cursor-anchored zoom invariant
    cam.reset();
    const glm::vec2 anchor_px{640.0f, 360.0f};
    const glm::vec2 world_before = cam.screen_to_world(anchor_px);
    cam.zoom_at(anchor_px, 4.0f);
    const glm::vec2 world_after = cam.screen_to_world(anchor_px);
    const float anchor_err = std::max(std::abs(world_before.x - world_after.x),
                                      std::abs(world_before.y - world_after.y));
    if (anchor_err >= 1e-5f) {
        std::cerr << "[FAIL] Cursor-anchored zoom error " << anchor_err << "\n";
        return 1;
    }

    std::cout << "[PASS] Camera2D round-trip across 1x/4x/16x max_error=" << max_error
              << " (< 1e-5), anchor_error=" << anchor_err << "\n";
    if (!self_test_hotkeys()) {
        return 1;
    }
    return run_geometry_self_test();
}

struct SdlGuard {
    bool ok = false;
    explicit SdlGuard(SDL_InitFlags flags) : ok(SDL_Init(flags)) {}
    ~SdlGuard() {
        if (ok) {
            SDL_Quit();
        }
    }
    SdlGuard(const SdlGuard&) = delete;
    SdlGuard& operator=(const SdlGuard&) = delete;
};

struct WindowDeleter {
    void operator()(SDL_Window* w) const {
        if (w) SDL_DestroyWindow(w);
    }
};
using UniqueWindow = std::unique_ptr<SDL_Window, WindowDeleter>;

struct SurfaceDeleter {
    void operator()(SDL_Surface* s) const {
        if (s) SDL_DestroySurface(s);
    }
};
using UniqueSurface = std::unique_ptr<SDL_Surface, SurfaceDeleter>;

struct TrayDeleter {
    void operator()(SDL_Tray* t) const {
        if (t) SDL_DestroyTray(t);
    }
};
using UniqueTray = std::unique_ptr<SDL_Tray, TrayDeleter>;

UniqueSurface make_tray_icon_surface() {
    constexpr int kSize = 32;
    UniqueSurface surf(SDL_CreateSurface(kSize, kSize, SDL_PIXELFORMAT_RGBA32));
    if (!surf) {
        return nullptr;
    }
    auto* pixels = static_cast<std::uint8_t*>(surf->pixels);
    const int pitch = surf->pitch;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const float dx = static_cast<float>(x) - 15.5f;
            const float dy = static_cast<float>(y) - 15.5f;
            const float dist = std::sqrt(dx * dx + dy * dy);
            std::uint8_t* p = pixels + y * pitch + x * 4;
            if (dist <= 13.5f) {
                // Stylized nib/accent circle
                bool diag = std::abs(dx + dy) < 2.8f && dist < 8.5f;
                if (diag) {
                    p[0] = 250; p[1] = 250; p[2] = 252; p[3] = 255;
                } else {
                    p[0] = 235; p[1] = 68; p[2] = 74; p[3] = 255;
                }
            } else {
                p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 0;
            }
        }
    }
    return surf;
}

// One transparent overlay window per monitor. Each keeps its own drawing, in
// coordinates normalised to that monitor, so annotations stay where they were made.
//
// Each window also has its own GL context and renderer. Sharing one context across
// several windows (switching the drawable with MakeCurrent) made some overlays
// lose transparency and render solid black on AMD drivers.
struct Overlay {
    SDL_DisplayID display = 0;
    SDL_Rect bounds{};
    UniqueWindow window;
    SDL_GLContext gl = nullptr;
    GLRenderer renderer;
    Camera2D camera;
    Canvas canvas;              // the drawing of the desktop (Space) showing now
    std::uint64_t space = 0;    // which desktop that is (0: unknown / shared)
    std::unordered_map<std::uint64_t, Canvas> other_spaces; // drawings of the other desktops
    bool dirty = true;
    bool hidden = false;        // "hidden" by a clear frame (see set_overlay_visible)

    Overlay() = default;
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;
    ~Overlay() {
        if (gl != nullptr) {
            SDL_GL_MakeCurrent(window.get(), gl);
            renderer.shutdown();
            SDL_GL_MakeCurrent(window.get(), nullptr);
            SDL_GL_DestroyContext(gl);
        }
    }

    bool make_current() const { return SDL_GL_MakeCurrent(window.get(), gl); }
};

class Application {
public:
    // The start/quit hotkey, shown in the shortcuts panel.
    explicit Application(std::string quit_hotkey) : quit_hotkey_(std::move(quit_hotkey)) {
        show_hide_hotkey_ = quit_hotkey_;
        if (auto hk = parse_hotkey(quit_hotkey_)) show_hide_hotkey_ = format_hotkey(show_hide_hotkey(*hk));
    }

    int run() {
        platform_ = create_platform();
        if (!platform_) {
            std::cerr << "[screen-ink] Failed to create platform backend\n";
            return 1;
        }

        // Let the first click on an inactive overlay (another monitor) draw immediately.
        SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#ifdef __APPLE__
        // Don't let SDL make this a regular Dock app: macOS keeps regular apps'
        // windows off other apps' full-screen Spaces and switches to a desktop
        // Space when one starts. The overlay is an accessory app instead (see
        // MacPlatform::configure_overlay_window).
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#endif

        platform_->before_video_init();
        SdlGuard sdl(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        if (!sdl.ok) {
            std::cerr << "[screen-ink] SDL_Init failed: " << SDL_GetError() << "\n";
            return 1;
        }
        // Declared after `sdl`, so it runs first: GL objects, windows and the tray
        // must be released while SDL (and the GL context) still exist.
        struct Teardown {
            Application* app;
            ~Teardown() { app->teardown(); }
        } teardown_guard{this};

        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

        const char* base_cstr = SDL_GetBasePath();
        base_path_ = base_cstr ? base_cstr : "";

        sync_overlays();
        if (overlays_.empty()) {
            std::cerr << "[screen-ink] No displays found\n";
            return 1;
        }

        platform_->register_hotkeys();
        platform_->start_ipc_server();
        setup_tray();
        hud_.set_help_lines(help_lines());

        std::cout << "[screen-ink] Running on " << overlays_.size() << " monitor(s). "
                  << "Esc hides the toolbar, P takes a screenshot, C clears. "
                  << "Run with --help for all shortcuts.\n";

        enter_mode(AppMode::OVERLAY_DRAW);

        Uint64 last_space_check = SDL_GetTicks();
        while (state_.running) {
            process_events();
            poll_platform_hotkeys();
            // Each desktop keeps its own drawing: swap on a desktop switch (and
            // re-check now and then, in case a notification came early or not at all).
            const Uint64 now = SDL_GetTicks();
            if (platform_->take_space_changed() || now - last_space_check >= 250) {
                last_space_check = now;
                sync_spaces();
            }
            const bool rendered = render_dirty_overlays();
            if (!rendered) {
                // Nothing to draw while the toolbar is hidden: check in less often.
                const bool idle = state_.mode == AppMode::HIDDEN || state_.mode == AppMode::PASSTHROUGH;
                SDL_Delay(idle ? 25 : 4);
            }
        }

        return 0;
    }

private:
    void teardown() {
        if (platform_) platform_->stop_live_capture();
        active_ = zoom_ = drawing_on_ = nullptr;
        for (auto& o : overlays_) {
            if (platform_) platform_->forget_window(o->window.get());
        }
        overlays_.clear(); // releases each window's GL objects and context
        tray_.reset();
        tray_icon_.reset();
        platform_.reset(); // may hold objects of SDL's display connection
    }

    static constexpr SDL_WindowFlags kOverlayFlags =
        SDL_WINDOW_OPENGL |
        SDL_WINDOW_BORDERLESS |
        SDL_WINDOW_ALWAYS_ON_TOP |
        SDL_WINDOW_TRANSPARENT |
        SDL_WINDOW_HIDDEN;

    // ---- Monitors / overlay windows -------------------------------------------------

    // When the GPU presents the window, drivers promote a borderless window that
    // exactly covers a monitor to "fullscreen", which drops per-pixel transparency
    // and paints the whole screen black. Staying one pixel short of the monitor
    // height keeps it a normal composited window. CPU-presented (layered) windows
    // are never promoted, so they can cover the monitor exactly.
    SDL_Rect overlay_rect(const SDL_Rect& display_bounds) const {
        SDL_Rect r = display_bounds;
        if (!platform_->overlay_may_cover_monitor()) {
            r.h = std::max(1, r.h - 1);
        }
        return r;
    }

    std::unique_ptr<Overlay> create_overlay(SDL_DisplayID display, const SDL_Rect& bounds) {
        const SDL_Rect r = overlay_rect(bounds);
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "screen-ink");
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, r.x);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, r.y);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, r.w);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, r.h);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER,
                              static_cast<Sint64>(kOverlayFlags));
        platform_->prepare_overlay_properties(props);
        SDL_Window* win = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (win == nullptr) {
            std::cerr << "[screen-ink] Could not create overlay for display " << display
                      << ": " << SDL_GetError() << "\n";
            return nullptr;
        }

        auto o = std::make_unique<Overlay>();
        o->display = display;
        o->bounds = bounds;
        o->window.reset(win);
        platform_->assign_overlay_display(win, display);

        o->gl = SDL_GL_CreateContext(win); // also makes it current
        if (o->gl == nullptr) {
            std::cerr << "[screen-ink] SDL_GL_CreateContext failed: " << SDL_GetError() << "\n";
            return nullptr;
        }
        if (!glad_loaded_) {
            if (!gladLoadGL(reinterpret_cast<GLADloadfunc>(SDL_GL_GetProcAddress))) {
                std::cerr << "[screen-ink] gladLoadGL failed\n";
                return nullptr;
            }
            glad_loaded_ = true;
        }
#ifdef __APPLE__
        // No vsync wait on macOS: the window server already composites at the
        // display's refresh, so waiting for vsync in the app only queues frames and
        // makes strokes trail the cursor. Frames are drawn only when something
        // changed (driven by mouse input), so this doesn't spin.
        SDL_GL_SetSwapInterval(0);
#else
        SDL_GL_SetSwapInterval(1);
#endif
        if (!o->renderer.init(base_path_)) {
            std::cerr << "[screen-ink] GLRenderer::init failed\n";
            return nullptr;
        }
        o->renderer.set_offscreen(platform_->presents_from_cpu());

        place_overlay(*o);
        platform_->configure_overlay_window(win);
        o->space = platform_->current_space(win);
        return o;
    }

    void place_overlay(Overlay& o) {
        const SDL_Rect r = overlay_rect(o.bounds);
        SDL_SetWindowPosition(o.window.get(), r.x, r.y);
        SDL_SetWindowSize(o.window.get(), r.w, r.h);
        update_viewport(o);
        o.dirty = true;
    }

    void update_viewport(Overlay& o) {
        int w = 0;
        int h = 0;
        SDL_GetWindowSizeInPixels(o.window.get(), &w, &h);
        if (w > 0 && h > 0) {
            o.camera.viewport_size = {static_cast<float>(w), static_cast<float>(h)};
        }
    }

    // Creates/moves/removes overlay windows so there is exactly one per monitor.
    void sync_overlays() {
        int count = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&count);
        std::vector<SDL_DisplayID> ids;
        if (displays != nullptr) {
            ids.assign(displays, displays + count);
            SDL_free(displays);
        }

        // Drop overlays whose monitor disappeared.
        for (auto it = overlays_.begin(); it != overlays_.end();) {
            if (std::find(ids.begin(), ids.end(), (*it)->display) == ids.end()) {
                forget_overlay(it->get());
                platform_->forget_window((*it)->window.get());
                it = overlays_.erase(it);
            } else {
                ++it;
            }
        }

        for (SDL_DisplayID id : ids) {
            SDL_Rect bounds{};
            if (!SDL_GetDisplayBounds(id, &bounds)) {
                continue;
            }
            Overlay* existing = find_overlay_for_display(id);
            if (existing == nullptr) {
                if (auto o = create_overlay(id, bounds)) {
                    Overlay* added = o.get();
                    overlays_.push_back(std::move(o));
                    apply_mode_to(*added);
                }
            } else if (!SDL_RectsEqual(&existing->bounds, &bounds)) {
                existing->bounds = bounds;
                place_overlay(*existing);
            }
        }

        if (active_ == nullptr && !overlays_.empty()) {
            active_ = overlays_.front().get();
        }
    }

    void forget_overlay(const Overlay* o) {
        if (drawing_on_ == o) {
            drawing_on_ = nullptr;
            state_.is_drawing = false;
        }
        if (zoom_ == o) {
            zoom_ = nullptr;
            if (state_.mode == AppMode::ZOOM_INSPECT) {
                state_.mode = AppMode::OVERLAY_DRAW;
                SDL_ShowCursor();
            }
        }
        if (active_ == o) {
            active_ = nullptr;
        }
    }

    Overlay* find_overlay_for_display(SDL_DisplayID id) const {
        for (const auto& o : overlays_) {
            if (o->display == id) return o.get();
        }
        return nullptr;
    }

    Overlay* find_overlay_for_window(SDL_WindowID id) const {
        for (const auto& o : overlays_) {
            if (SDL_GetWindowID(o->window.get()) == id) return o.get();
        }
        return nullptr;
    }

    Overlay* overlay_under_mouse() const {
        float mx = 0.0f;
        float my = 0.0f;
        SDL_GetGlobalMouseState(&mx, &my);
        const SDL_Point pt{static_cast<int>(mx), static_cast<int>(my)};
        if (Overlay* o = find_overlay_for_display(SDL_GetDisplayForPoint(&pt))) {
            return o;
        }
        return active_;
    }

    // The overlay the mouse is on: it shows the toolbar and receives shortcuts.
    void set_active(Overlay* o) {
        if (o == nullptr || o == active_) {
            return;
        }
        if (active_ != nullptr) active_->dirty = true;
        active_ = o;
        active_->dirty = true;
        if (state_.mode == AppMode::ZOOM_INSPECT) {
            if (active_ == zoom_) SDL_HideCursor(); else SDL_ShowCursor();
        }
    }

    void mark_all_dirty() {
        for (auto& o : overlays_) o->dirty = true;
    }

    // ---- Modes -----------------------------------------------------------------------

    // Hides or shows an overlay window. Where the platform can't hide windows
    // (Wayland layer surfaces), hiding presents a fully clear frame instead and
    // lets clicks through; the next render shows the overlay again.
    void set_overlay_visible(Overlay& o, bool visible) {
        SDL_Window* w = o.window.get();
        if (platform_->can_hide_windows()) {
            if (visible) {
                SDL_ShowWindow(w);
            } else {
                SDL_HideWindow(w);
            }
            return;
        }
        o.dirty = true;
        if (visible || o.hidden) {
            o.hidden = !visible;
            return;
        }
        o.hidden = true;
        platform_->set_click_through(w, true);
        if (o.make_current()) {
            update_viewport(o);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDisable(GL_SCISSOR_TEST);
            glViewport(0, 0, static_cast<GLsizei>(o.camera.viewport_size.x),
                       static_cast<GLsizei>(o.camera.viewport_size.y));
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            SDL_GL_SwapWindow(w);
        }
    }

    void apply_mode_to(Overlay& o) {
        SDL_Window* w = o.window.get();
        switch (state_.mode) {
            case AppMode::HIDDEN:
                platform_->set_click_through(w, false);
                set_overlay_visible(o, false);
                break;
            case AppMode::OVERLAY_DRAW:
            case AppMode::ZOOM_INSPECT:
                set_overlay_visible(o, true);
                platform_->configure_overlay_window(w);
                platform_->set_click_through(w, false);
                break;
            case AppMode::PASSTHROUGH:
                set_overlay_visible(o, true);
                platform_->configure_overlay_window(w);
                platform_->set_click_through(w, true);
                break;
        }
        o.dirty = true;
    }

    void stop_drawing() {
        if (drawing_on_ != nullptr) {
            drawing_on_->canvas.cancel_stroke();
            drawing_on_ = nullptr;
        }
        state_.is_drawing = false;
        state_.is_panning = false;
    }

    void enter_mode(AppMode next_mode) {
        if (state_.mode == next_mode) {
            return;
        }
        stop_drawing();

        if (state_.mode == AppMode::ZOOM_INSPECT) {
            if (zoom_ != nullptr) {
                zoom_->camera.reset();
                zoom_->renderer.clear_capture_frame();
            }
            zoom_ = nullptr;
            platform_->stop_live_capture();
            SDL_ShowCursor();
        }
        if (state_.mode == AppMode::HIDDEN) {
            // Coming back: put the toolbar on the monitor the mouse is on.
            set_active(overlay_under_mouse());
        }

        state_.mode = next_mode;
        state_.hovered_button = -1;
        for (auto& o : overlays_) {
            if (next_mode == AppMode::ZOOM_INSPECT && o.get() == active_) {
                continue; // set up below
            }
            apply_mode_to(*o);
        }

        if (next_mode == AppMode::ZOOM_INSPECT && active_ != nullptr) {
            // Zoom works on the monitor under the mouse, using a frozen snapshot of it
            // (a live capture would include this overlay and zoom into itself).
            zoom_ = active_;
            SDL_Window* w = zoom_->window.get();
            set_overlay_visible(*zoom_, false);
            platform_->select_capture_monitor(w);
            CaptureFrame snapshot;
            if (!platform_->capture_single_frame(snapshot)) {
                std::cerr << "[screen-ink] Screen capture failed; zoom has no background\n";
            } else if (zoom_->make_current()) {
                zoom_->renderer.upload_capture_frame(snapshot);
            }
            apply_mode_to(*zoom_);
            SDL_HideCursor();
        }

        if (next_mode == AppMode::OVERLAY_DRAW || next_mode == AppMode::ZOOM_INSPECT) {
            if (active_ != nullptr) SDL_RaiseWindow(active_->window.get());
        } else {
            SDL_ShowCursor();
        }
        platform_->set_escape_hotkey(next_mode == AppMode::OVERLAY_DRAW || next_mode == AppMode::ZOOM_INSPECT);
        if (next_mode == AppMode::PASSTHROUGH) {
            state_.show_help = false;
            platform_->yield_focus(); // typing goes back to the user's app
        }
        mark_all_dirty();
    }

    // Shows each monitor the drawing of the desktop (Space) it is on now,
    // keeping the drawing of the desktop it left for when it comes back.
    void sync_spaces() {
        for (auto& o : overlays_) {
            const std::uint64_t space = platform_->current_space(o->window.get());
            if (space == 0 || space == o->space) {
                continue;
            }
            if (o.get() == zoom_) {
                enter_mode(AppMode::OVERLAY_DRAW); // the zoom snapshot is of the old desktop
            }
            if (drawing_on_ == o.get()) {
                stop_drawing();
            }
            if (o->space != 0 && !o->canvas.empty()) {
                o->other_spaces[o->space] = std::move(o->canvas);
            }
            auto it = o->other_spaces.find(space);
            if (it != o->other_spaces.end()) {
                o->canvas = std::move(it->second);
                o->other_spaces.erase(it);
            } else {
                o->canvas = Canvas{};
            }
            o->space = space;
            o->dirty = true;
        }
    }

    void clear_all() {
        stop_drawing();
        for (auto& o : overlays_) {
            o->canvas.clear();
            o->dirty = true;
        }
    }

    // Rows of the shortcuts panel (info button / I / ?).
    std::vector<std::pair<std::string, std::string>> help_lines() const {
        const std::string mod = std::string(sys::super_key_name()) == "Cmd" ? "Cmd" : "Ctrl";
        return {
            {"Esc", "Hide the toolbar - drawings stay, use your computer"},
            {show_hide_hotkey_, "Show the toolbar again (or hide it)"},
            {quit_hotkey_, "Quit screen-ink (drawings are gone)"},
            {"P", "Screenshot this monitor to Pictures"},
            {"C", "Clear this desktop's drawings"},
            {"Delete", "Clear this monitor"},
            {mod + "+Z", "Undo"},
            {mod + "+R", "Redo"},
            {"1  2  3  4  5  6", "Pen, highlighter, line, arrow, rectangle, ellipse"},
            {"H  L  A  R  O", "Highlighter, line, arrow, rectangle, ellipse"},
            {"[  ]", "Previous / next colour"},
            {"W", "Stroke width"},
            {"Mouse wheel", "Zoom in / out at the mouse"},
            {mod + "+=  /  " + mod + "+-", "Zoom in / out"},
            {mod + "+0", "Back to normal size"},
            {"Middle drag", "Pan while zoomed"},
            {"I  or  ?", "Show / hide this list"},
        };
    }

    void set_help(bool visible) {
        if (state_.show_help == visible) return;
        state_.show_help = visible;
        if (active_ != nullptr) active_->dirty = true;
    }

    // ---- Screenshot ------------------------------------------------------------------

    // Where screenshots go: the user's Pictures folder (home as a fallback), named
    // by date and time, never overwriting an earlier one.
    static std::string screenshot_path() {
        const char* dir = SDL_GetUserFolder(SDL_FOLDER_PICTURES);
        if (dir == nullptr) dir = SDL_GetUserFolder(SDL_FOLDER_HOME);
        std::string base = dir ? dir : "";
        const std::time_t now = std::time(nullptr);
        char stamp[32] = "screenshot";
        if (const std::tm* tm = std::localtime(&now)) {
            std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", tm);
        }
        std::string path = base + "screen-ink_" + stamp + ".png";
        for (int n = 2; std::filesystem::exists(std::filesystem::path(
                            std::u8string(path.begin(), path.end()))); ++n) {
            path = base + "screen-ink_" + stamp + "-" + std::to_string(n) + ".png";
        }
        return path;
    }

    // Saves the monitor under the mouse, with its drawings and without the toolbar,
    // as a PNG. While zoomed it uses the zoom snapshot already taken.
    void take_screenshot() {
        Overlay* o = active_ != nullptr ? active_ : overlay_under_mouse();
        if (o == nullptr) {
            return;
        }
        stop_drawing();
        const bool use_zoom_snapshot =
            state_.mode == AppMode::ZOOM_INSPECT && o == zoom_ && o->renderer.has_capture_frame();
        if (!use_zoom_snapshot) {
            // Capture the desktop without the overlay, then draw the strokes onto it.
            SDL_Window* w = o->window.get();
            platform_->select_capture_monitor(w);
            set_overlay_visible(*o, false);
            SDL_SyncWindow(w);
            SDL_Delay(60); // let the compositor drop the overlay from the screen
            CaptureFrame frame;
            const bool captured = platform_->capture_single_frame(frame);
            apply_mode_to(*o);
            if (state_.mode != AppMode::PASSTHROUGH) SDL_RaiseWindow(w);
            if (!captured || !o->make_current()) {
                std::cerr << "[screen-ink] Screenshot failed: could not capture the screen\n";
                return;
            }
            o->renderer.upload_capture_frame(frame);
        } else if (!o->make_current()) {
            return;
        }

        std::vector<std::uint8_t> rgba;
        int width = 0;
        int height = 0;
        const bool rendered = o->renderer.render_snapshot(o->canvas, rgba, width, height);
        if (!use_zoom_snapshot) {
            o->renderer.clear_capture_frame();
        }
        o->dirty = true;
        if (!rendered) {
            std::cerr << "[screen-ink] Screenshot failed: could not render it\n";
            return;
        }
        const std::string path = screenshot_path();
        if (write_png(path, rgba, width, height)) {
            std::cout << "[screen-ink] Screenshot saved to " << path << "\n";
        } else {
            std::cerr << "[screen-ink] Screenshot failed: could not write " << path << "\n";
        }
    }

    void handle_hotkey_action(HotkeyAction act) {
        switch (act) {
            case HotkeyAction::TOGGLE_DRAW:
                // The show/hide hotkey: hiding keeps the drawings up
                // (click-through); quitting is the start/quit hotkey's job.
                enter_mode(state_.mode == AppMode::OVERLAY_DRAW || state_.mode == AppMode::ZOOM_INSPECT
                               ? AppMode::PASSTHROUGH
                               : AppMode::OVERLAY_DRAW);
                break;
            case HotkeyAction::TOGGLE_ZOOM:
                if (state_.mode == AppMode::ZOOM_INSPECT) {
                    enter_mode(AppMode::OVERLAY_DRAW);
                } else {
                    if (state_.mode == AppMode::HIDDEN) set_active(overlay_under_mouse());
                    enter_mode(AppMode::ZOOM_INSPECT);
                }
                break;
            case HotkeyAction::ESCAPE:
                // Close the shortcuts panel, then exit zoom; otherwise hide the
                // toolbar but keep the drawings on screen, letting clicks through.
                if (state_.show_help) {
                    set_help(false);
                } else if (state_.mode == AppMode::ZOOM_INSPECT) {
                    enter_mode(AppMode::OVERLAY_DRAW);
                } else {
                    enter_mode(AppMode::PASSTHROUGH);
                }
                break;
            case HotkeyAction::QUIT:
                state_.running = false;
                break;
            case HotkeyAction::NONE:
                break;
        }
    }

    void poll_platform_hotkeys() {
        HotkeyAction act = HotkeyAction::NONE;
        while ((act = platform_->poll_hotkey()) != HotkeyAction::NONE) {
            handle_hotkey_action(act);
        }
    }

    // ---- Tray ------------------------------------------------------------------------

    void setup_tray() {
        tray_icon_ = make_tray_icon_surface();
        tray_.reset(SDL_CreateTray(tray_icon_.get(), "screen-ink"));
        if (!tray_) {
            return;
        }
        SDL_TrayMenu* menu = SDL_CreateTrayMenu(tray_.get());
        if (!menu) {
            return;
        }

        auto add_item = [&](const char* label, SDL_TrayCallback cb) {
            SDL_TrayEntry* entry = SDL_InsertTrayEntryAt(menu, -1, label, SDL_TRAYENTRY_BUTTON);
            if (entry) {
                SDL_SetTrayEntryCallback(entry, cb, this);
            }
        };

        add_item("Show / Hide Toolbar", [](void* userdata, SDL_TrayEntry*) {
            static_cast<Application*>(userdata)->handle_hotkey_action(HotkeyAction::TOGGLE_DRAW);
        });
        add_item("Toggle Zoom", [](void* userdata, SDL_TrayEntry*) {
            static_cast<Application*>(userdata)->handle_hotkey_action(HotkeyAction::TOGGLE_ZOOM);
        });
        add_item("Keyboard Shortcuts (I)", [](void* userdata, SDL_TrayEntry*) {
            auto* app = static_cast<Application*>(userdata);
            if (app->state_.mode == AppMode::PASSTHROUGH) app->enter_mode(AppMode::OVERLAY_DRAW);
            app->set_help(true);
        });
        add_item("Screenshot (P)", [](void* userdata, SDL_TrayEntry*) {
            static_cast<Application*>(userdata)->take_screenshot();
        });
        add_item("Clear All Annotations (C)", [](void* userdata, SDL_TrayEntry*) {
            static_cast<Application*>(userdata)->clear_all();
        });
        SDL_InsertTrayEntryAt(menu, -1, nullptr, SDL_TRAYENTRY_BUTTON);
        add_item("Quit", [](void* userdata, SDL_TrayEntry*) {
            static_cast<Application*>(userdata)->state_.running = false;
        });
    }

    // ---- Rendering -------------------------------------------------------------------

    bool render_dirty_overlays() {
        if (state_.mode == AppMode::HIDDEN) {
            return false;
        }
        bool rendered = false;
        for (auto& o : overlays_) {
            if (!o->dirty || o->hidden) {
                continue;
            }
            if (!o->make_current()) {
                std::cerr << "[screen-ink] MakeCurrent failed for display " << o->display << ": "
                          << SDL_GetError() << "\n";
                continue;
            }
            update_viewport(*o);

            AppState view = state_;
            if (state_.mode == AppMode::ZOOM_INSPECT && o.get() != zoom_) {
                view.mode = AppMode::OVERLAY_DRAW; // only the zoomed monitor is zoomed
            }
            if (o.get() != active_) {
                view.is_drawing = false;
            }
            o->renderer.render(view, o->camera, o->canvas, hud_, o.get() == active_);

            const int w = static_cast<int>(o->camera.viewport_size.x);
            const int h = static_cast<int>(o->camera.viewport_size.y);
            if (std::uint8_t* frame = platform_->begin_cpu_frame(o->window.get(), w, h)) {
                o->renderer.read_frame_bgra(frame, w, h);
                platform_->end_cpu_frame(o->window.get());
            } else {
                SDL_GL_SwapWindow(o->window.get());
#ifdef __APPLE__
                // Don't let the driver queue frames ahead of the GPU: each frame
                // then shows the newest mouse position instead of an old one.
                glFinish();
#endif
            }
            o->dirty = false;
            rendered = true;
        }
        return rendered;
    }

    // ---- Input -----------------------------------------------------------------------

    static glm::vec2 window_to_pixel_coords(const Overlay& o, float wx, float wy) {
        int win_w = 1;
        int win_h = 1;
        SDL_GetWindowSize(o.window.get(), &win_w, &win_h);
        float sx = (win_w > 0) ? (o.camera.viewport_size.x / static_cast<float>(win_w)) : 1.0f;
        float sy = (win_h > 0) ? (o.camera.viewport_size.y / static_cast<float>(win_h)) : 1.0f;
        return {wx * sx, wy * sy};
    }

    // Keyboard zoom (Ctrl/Cmd + = / -), anchored at the mouse like the wheel.
    void zoom_by(float factor) {
        if (active_ == nullptr || state_.is_drawing) {
            return;
        }
        if (factor > 1.0f && state_.mode == AppMode::OVERLAY_DRAW) {
            enter_mode(AppMode::ZOOM_INSPECT);
        }
        if (state_.mode == AppMode::ZOOM_INSPECT && active_ == zoom_) {
            zoom_->camera.zoom_at(state_.mouse_px, factor);
            zoom_->dirty = true;
        }
    }

    void select_tool(ToolType tool) {
        state_.active_tool = tool;
        if (active_ != nullptr) active_->dirty = true;
    }

    void handle_key(const SDL_KeyboardEvent& key_ev) {
        const SDL_Keycode key = key_ev.key;
        // Ctrl, or Cmd on macOS (GUI is the Windows/Super key elsewhere, whose
        // combinations the OS mostly keeps for itself).
        const bool ctrl = (key_ev.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        const bool shift = (key_ev.mod & SDL_KMOD_SHIFT) != 0;
        Overlay* o = active_;

        if (key == SDLK_ESCAPE) {
            handle_hotkey_action(HotkeyAction::ESCAPE);
        } else if (ctrl && (key == SDLK_R || key == SDLK_Y || (key == SDLK_Z && shift))) {
            if (o != nullptr && o->canvas.redo()) o->dirty = true;
        } else if (ctrl && key == SDLK_Z) {
            if (o != nullptr && o->canvas.undo()) o->dirty = true;
        } else if (ctrl && (key == SDLK_EQUALS || key == SDLK_PLUS || key == SDLK_KP_PLUS)) {
            zoom_by(1.25f);
        } else if (ctrl && (key == SDLK_MINUS || key == SDLK_KP_MINUS)) {
            zoom_by(1.0f / 1.25f);
        } else if (ctrl && (key == SDLK_0 || key == SDLK_KP_0)) {
            if (state_.mode == AppMode::ZOOM_INSPECT) enter_mode(AppMode::OVERLAY_DRAW);
        } else if (ctrl) {
            return;
        } else if (key == SDLK_I || key == SDLK_QUESTION || (key == SDLK_SLASH && shift)) {
            set_help(!state_.show_help);
        } else if (key == SDLK_P) {
            take_screenshot();
        } else if (key == SDLK_C) {
            clear_all();
        } else if (key == SDLK_DELETE) {
            if (o != nullptr) {
                if (drawing_on_ == o) stop_drawing();
                o->canvas.clear();
                o->dirty = true;
            }
        } else if (key == SDLK_1) {
            select_tool(ToolType::PEN);
        } else if (key == SDLK_2 || key == SDLK_H) {
            select_tool(ToolType::HIGHLIGHTER);
        } else if (key == SDLK_3 || key == SDLK_L) {
            select_tool(ToolType::LINE);
        } else if (key == SDLK_4 || key == SDLK_A) {
            select_tool(ToolType::ARROW);
        } else if (key == SDLK_5 || key == SDLK_R) {
            select_tool(ToolType::RECTANGLE);
        } else if (key == SDLK_6 || key == SDLK_O) {
            select_tool(ToolType::ELLIPSE);
        } else if (key == SDLK_W) {
            state_.width_preset = (state_.width_preset + 1) % kWidthPresetCount;
            if (o != nullptr) o->dirty = true;
        } else if (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) {
            const int n = static_cast<int>(kPalette.size());
            const int step = (key == SDLK_RIGHTBRACKET) ? 1 : n - 1;
            state_.active_color = (state_.active_color + step) % n;
            if (o != nullptr) o->dirty = true;
        }
    }

    void handle_mouse_down(Overlay& o, const SDL_MouseButtonEvent& b) {
        set_active(&o);
        state_.mouse_px = window_to_pixel_coords(o, b.x, b.y);

        if (b.button == SDL_BUTTON_LEFT) {
            if (hud_.hit_test_bar(state_.mouse_px, o.camera.viewport_size)) {
                const HudClick click = hud_.handle_click(state_.mouse_px, o.camera.viewport_size, state_);
                if (click.action == HudAction::PIN_PASSTHROUGH) {
                    enter_mode(AppMode::PASSTHROUGH);
                } else if (click.action == HudAction::CLEAR_CANVAS) {
                    o.canvas.clear();
                } else if (click.action == HudAction::INFO) {
                    set_help(!state_.show_help);
                }
                o.dirty = true;
                return;
            }
            if (state_.show_help) {
                // A click on the panel does nothing; a click elsewhere closes it
                // (without starting a stroke).
                if (!hud_.hit_test_help(state_.mouse_px, o.camera.viewport_size)) set_help(false);
                return;
            }
            if (state_.mode == AppMode::OVERLAY_DRAW || state_.mode == AppMode::ZOOM_INSPECT) {
                state_.is_drawing = true;
                drawing_on_ = &o;
                const glm::vec4 col = tool_color_rgba(state_.active_color, state_.active_tool);
                const float hw = width_preset_norm(state_.width_preset, state_.active_tool);
                o.canvas.begin_stroke(state_.active_tool, col, hw, o.camera.screen_to_world(state_.mouse_px));
                o.dirty = true;
            }
        } else if (b.button == SDL_BUTTON_MIDDLE && state_.mode == AppMode::ZOOM_INSPECT && &o == zoom_) {
            state_.is_panning = true;
            state_.last_pan_px = state_.mouse_px;
        }
    }

    // Which toolbar button the mouse is over (for its tooltip); redraws only
    // when that changes.
    void update_hover(Overlay& o) {
        int hovered = -1;
        if (&o == active_ && !state_.is_drawing && !state_.is_panning &&
            (state_.mode == AppMode::OVERLAY_DRAW || state_.mode == AppMode::ZOOM_INSPECT)) {
            hovered = hud_.button_at(state_.mouse_px, o.camera.viewport_size);
        }
        set_hovered(hovered);
    }

    void set_hovered(int hovered) {
        if (state_.hovered_button == hovered) return;
        state_.hovered_button = hovered;
        if (active_ != nullptr) active_->dirty = true;
    }

    void process_events() {
        SDL_Event ev{};
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
                case SDL_EVENT_QUIT:
                    state_.running = false;
                    break;

                case SDL_EVENT_DISPLAY_ADDED:
                case SDL_EVENT_DISPLAY_REMOVED:
                case SDL_EVENT_DISPLAY_MOVED:
                case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
                case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
                case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
                    sync_overlays();
                    break;

                case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                    set_hovered(-1);
                    break;

                case SDL_EVENT_WINDOW_RESIZED:
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                case SDL_EVENT_WINDOW_EXPOSED:
                    if (Overlay* o = find_overlay_for_window(ev.window.windowID)) {
                        update_viewport(*o);
                        o->dirty = true;
                    }
                    break;

                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    // Alt+F4 / Cmd+Q on an overlay quits, like the start/quit hotkey.
                    state_.running = false;
                    break;

                case SDL_EVENT_WINDOW_MOUSE_ENTER:
                    if (!state_.is_drawing && !state_.is_panning) {
                        set_active(find_overlay_for_window(ev.window.windowID));
                    }
                    break;

                case SDL_EVENT_KEY_DOWN:
                    handle_key(ev.key);
                    break;

                case SDL_EVENT_MOUSE_MOTION: {
                    Overlay* o = find_overlay_for_window(ev.motion.windowID);
                    if (o == nullptr) break;
                    if (!state_.is_drawing && !state_.is_panning) set_active(o);
                    state_.mouse_px = window_to_pixel_coords(*o, ev.motion.x, ev.motion.y);
                    update_hover(*o);
                    if (state_.is_panning && o == zoom_) {
                        glm::vec2 delta = state_.mouse_px - state_.last_pan_px;
                        state_.last_pan_px = state_.mouse_px;
                        o->camera.pan_by_pixels(delta);
                        o->dirty = true;
                    } else if (state_.is_drawing && o == drawing_on_) {
                        o->canvas.update_stroke(o->camera.screen_to_world(state_.mouse_px));
                        o->dirty = true;
                    } else if (state_.mode == AppMode::ZOOM_INSPECT && o == zoom_) {
                        o->dirty = true; // move the reticle
                    }
                    break;
                }

                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                    if (Overlay* o = find_overlay_for_window(ev.button.windowID)) {
                        handle_mouse_down(*o, ev.button);
                    }
                    break;

                case SDL_EVENT_MOUSE_BUTTON_UP:
                    if (ev.button.button == SDL_BUTTON_LEFT && state_.is_drawing) {
                        if (drawing_on_ != nullptr) {
                            drawing_on_->canvas.end_stroke();
                            drawing_on_->dirty = true;
                        }
                        drawing_on_ = nullptr;
                        state_.is_drawing = false;
                    } else if (ev.button.button == SDL_BUTTON_MIDDLE) {
                        state_.is_panning = false;
                    }
                    break;

                case SDL_EVENT_MOUSE_WHEEL: {
                    Overlay* o = find_overlay_for_window(ev.wheel.windowID);
                    if (o == nullptr || state_.is_drawing) break;
                    set_active(o);
                    if (ev.wheel.y > 0.0f && state_.mode == AppMode::OVERLAY_DRAW) {
                        enter_mode(AppMode::ZOOM_INSPECT);
                    }
                    if (state_.mode == AppMode::ZOOM_INSPECT && o == zoom_ && std::abs(ev.wheel.y) > 0.001f) {
                        const float factor = std::pow(1.15f, ev.wheel.y);
                        o->camera.zoom_at(state_.mouse_px, factor);
                        o->dirty = true;
                    }
                    break;
                }

                default:
                    break;
            }
        }
    }

    std::unique_ptr<IPlatform> platform_;
    std::string base_path_;
    bool glad_loaded_ = false;
    std::vector<std::unique_ptr<Overlay>> overlays_;
    Overlay* active_ = nullptr;     // monitor the mouse is on (toolbar + shortcuts)
    Overlay* zoom_ = nullptr;       // monitor being zoomed, in ZOOM_INSPECT
    Overlay* drawing_on_ = nullptr; // monitor with the stroke in progress
    std::string quit_hotkey_;
    std::string show_hide_hotkey_;
    UniqueSurface tray_icon_;
    UniqueTray tray_;
    HudBar hud_;
    AppState state_;
};

} // namespace
} // namespace screen_ink

int main(int argc, char** argv) {
    enum class Command { RUN, TOGGLE, DAEMON, INSTALL, UNINSTALL };
    Command command = Command::RUN;
    std::optional<std::string> hotkey;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            screen_ink::print_help(argv[0]);
            return 0;
        }
        if (arg == "--self-test") {
            return screen_ink::run_self_test();
        }
        if (arg == "--zoom" || arg == "--show-hide") {
            auto platform = screen_ink::create_platform();
            if (platform && platform->send_cli_command(arg)) {
                std::cout << "Sent " << arg << " to running screen-ink instance.\n";
            } else {
                std::cout << "No running screen-ink instance listening for " << arg << ".\n";
            }
            return 0;
        }
        if (arg == "--hotkey") {
            if (i + 1 >= argc) {
                std::cerr << "--hotkey needs a value, e.g. --hotkey " << screen_ink::sys::default_hotkey_text() << "\n";
                return 2;
            }
            hotkey = argv[++i];
        } else if (arg == "--toggle") {
            command = Command::TOGGLE;
        } else if (arg == "--daemon") {
            command = Command::DAEMON;
        } else if (arg == "--install") {
            command = Command::INSTALL;
        } else if (arg == "--uninstall") {
            command = Command::UNINSTALL;
        } else if (arg != "--show") {
            std::cerr << "Unknown option " << arg << " (see --help)\n";
            return 2;
        }
    }

    switch (command) {
        case Command::TOGGLE:
            return screen_ink::toggle_overlay();
        case Command::DAEMON:
            return screen_ink::run_daemon(hotkey.value_or(screen_ink::sys::default_hotkey_text()));
        case Command::INSTALL:
            return screen_ink::install_daemon(hotkey);
        case Command::UNINSTALL:
            return screen_ink::uninstall_daemon();
        case Command::RUN:
            break;
    }
    // Started by the daemon, --hotkey is the shortcut it listens for.
    std::string quit_hotkey = screen_ink::sys::default_hotkey_text();
    if (hotkey) {
        if (auto hk = screen_ink::parse_hotkey(*hotkey)) quit_hotkey = screen_ink::format_hotkey(*hk);
    }
    screen_ink::Application app(quit_hotkey);
    return app.run();
}
