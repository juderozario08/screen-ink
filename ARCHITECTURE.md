# Architecture

`screen-ink` separates application state, coordinate/geometry math, OpenGL 3.3 rendering, and OS-specific window/capture/hotkey integration into four layers.

## Design Rules

- **C++20 Standard:** Compiled with `-std=c++20`.
- **Strict RAII:** Resource lifetimes (GL handles, SDL handles, OS window/capture handles) are managed by RAII wrappers and smart pointers. Zero raw `new` or `delete`.
- **Platform Isolation:** Zero `#ifdef` OS directives outside `src/platform/`. All OS-specific code lives behind `IPlatform` (`src/platform/platform.hpp`) and is selected at build time by CMake.

## Application State Machine

```text
  hotkey, not running --> process starts in [OVERLAY_DRAW]
  hotkey in [OVERLAY_DRAW] / [ZOOM_INSPECT] --> process exits

  [OVERLAY_DRAW] ---(Escape)---> [PASSTHROUGH]  (toolbar hidden, drawings stay, input goes to other apps)
       ^  <---(show/hide hotkey)---'   (start/quit hotkey + Shift)
       |
       +--(Mouse Wheel Up / Ctrl+=)--> [ZOOM_INSPECT] --(Escape / Ctrl+0)--> [OVERLAY_DRAW]
```

`HIDDEN` is only the state before the first overlay is shown.

## Processes

- **Hotkey daemon** (`screen-ink --daemon`, started at login after `make install`): no SDL, windows or GL. It registers the start/quit hotkey and the show/hide hotkey (the same plus Shift, or plus Alt if it already has Shift) with the OS and blocks in the OS wait (`GetMessage` / `[NSApp run]` / `XNextEvent`), so it costs no CPU while idle. On a start/quit press it sends `--quit` to a running overlay over IPC; if none answers it starts `screen-ink --show` detached. On a show/hide press it sends `--show-hide`, which toggles the toolbar (`PASSTHROUGH` <-> `OVERLAY_DRAW`). (On Windows it first calls `AllowSetForegroundWindow` so the overlay may take focus.) A lock file holding its pid (`daemon.pid` in the state directory) keeps it single-instance and lets `--install`/`--uninstall` stop it.
- **Overlay** (`screen-ink` / `--show`): the drawing app below. Quits on the IPC `--quit` command, the tray's Quit, or a window close request.
- `screen-ink --toggle` does what one hotkey press does, for binding in desktop shortcut settings (needed on Wayland).

| State | Window Visibility | Transparency | Mouse Input | Background Capture |
| --- | --- | --- | --- | --- |
| `HIDDEN` | Hidden (before first show) | N/A | None | Stopped |
| `OVERLAY_DRAW` | Borderless, always-on-top, one per monitor | Per-pixel transparent | Captured for drawing & HUD | Optional / stopped |
| `PASSTHROUGH` | Borderless, always-on-top, toolbar hidden | Per-pixel transparent | OS click-through enabled | Stopped |
| `ZOOM_INSPECT` | Borderless, always-on-top | Zoomed monitor opaque (captured desktop + strokes); others unchanged | Captured for zoom, pan, drawing, custom reticle | Single snapshot of the zoomed monitor |

## Module Breakdown

### Entry & State (`src/`)
- `main.cpp`: CLI flag handling (`--help`, `--toggle`, `--daemon`, `--hotkey`, `--install`, `--uninstall`, `--zoom`, `--show`, `--self-test`), screenshots (`P`), SDL3 lifecycle, tray icon (`SDL_CreateTray`), event loop, and mode transitions. Keeps one `Overlay` (window + GL context + renderer + camera + canvas) per monitor, created and removed as monitors are plugged in or out; the "active" overlay is the one under the mouse and shows the HUD.
- `launcher.hpp` / `launcher.cpp`: Hotkey text parsing, the daemon's press handler, `--toggle`, and `--install` / `--uninstall` (asks for the hotkey). Platform-neutral; OS work goes through `platform/system.hpp`.
- `io/png_writer.hpp` / `png_writer.cpp`: PNG encoding for screenshots (`stb_image_write`).
- `app_state.hpp`: Central application state enum, tool list, the Excalidraw-style colour palette, active tool/colour/width selection, and runtime flags.

### Core (`src/core/`)
- `camera.hpp` / `camera.cpp`: `Camera2D` managing normalized `[0.0, 1.0]` world space, `screen_to_world`, `world_to_screen`, and cursor-anchored zoom/pan clamping.
- `canvas.hpp` / `canvas.cpp`: Stroke storage in normalized desktop coordinates and undo/redo command history (`Ctrl+Z` / `Ctrl+R` / `C`).
- `geometry.hpp` / `geometry.cpp`: Point distance filtering, Catmull-Rom spline subdivision, and triangle-strip ribbon tessellation for pen, highlighter, arrow, and rectangle primitives.

### Rendering (`src/render/`)
- `gl_renderer.hpp` / `gl_renderer.cpp`: OpenGL 3.3 Core pipeline, shader loading/management, double-buffered PBO desktop texture uploads, zoom-dependent filtering, and vector stroke rendering.
- `hud.hpp` / `hud.cpp`: Compact bottom-center OpenGL HUD bar with hit-tested clickable swatches, and the keyboard shortcuts panel (text from `stb_easy_font`, drawn as quads through the stroke pipeline).

### Shaders (`shaders/`)
- `quad.vert` / `quad.frag`: Fullscreen/zoomed desktop capture quad rendering.
- `stroke.vert` / `stroke.frag`: Camera-transformed stroke ribbon rendering with signed edge distance anti-aliasing.

### Platform Abstraction (`src/platform/`)
`platform.hpp` defines `IPlatform` and a factory function selected by CMake per target OS.
`system.hpp` declares the OS services the daemon and launcher use (global hotkey loop, detached process start/stop, instance lock, login autostart), implemented in `system_win.cpp`, `system_mac.mm` and `system_linux.cpp`, with `system_posix.cpp` shared by macOS and Linux.

1. **Linux (`platform_linux.cpp`)**
   - Picks a backend before SDL starts (`IPlatform::before_video_init`). `SDL_VIDEO_DRIVER=x11` / `wayland` overrides it.
   - **Wayland with `wlr-layer-shell`** (Hyprland, Sway, river, KDE, ...): each overlay is an SDL window created with a custom surface role (`SDL_PROP_WINDOW_CREATE_WAYLAND_SURFACE_ROLE_CUSTOM_BOOLEAN`), whose `wl_surface` becomes a `zwlr_layer_surface_v1` on the overlay layer of its monitor's `wl_output`, anchored to every edge with exclusive zone -1. This keeps it above every window and panel and stops tiling compositors from tiling it. Our layer-shell objects live on a private event queue on SDL's `wl_display`, dispatched each frame. Click-through empties the input region (`wl_surface_set_input_region`) and sets keyboard interactivity to none, which also hands the keyboard back to the user's app. Otherwise the overlay holds the keyboard (exclusive) so its shortcuts and Esc always work. Layer surfaces can't be hidden and shown again, so "hiding" one (zoom snapshot, screenshot) presents a clear, click-through frame (`IPlatform::can_hide_windows`). Screen capture runs `grim -g <monitor>` (wlr-screencopy). The protocol XML is vendored in `protocols/`, and `wayland-scanner` generates its code at build time.
   - **X11, and Wayland without layer-shell (GNOME) through XWayland:** always-on-top utility windows (out of the taskbar), `XShapeCombineRectangles` for click-through, `XShmGetImage` / `XGetImage` of the monitor for capture (grim first under XWayland), and a passive Esc grab on the root window while the toolbar shows (`set_escape_hotkey`), like Windows' Esc hotkey.
   - UNIX domain socket `$XDG_RUNTIME_DIR/screen-ink.sock` for CLI commands (`--show-hide`, `--quit`, `--zoom`).
   - Hotkeys (`system_linux.cpp`): on X11 the daemon grabs them with `XGrabKey`. Wayland has no global-hotkey API for apps, so `--install` writes bindings that run `--toggle` / `--show-hide` into the compositor's config instead: Hyprland (`~/.config/hypr/screen_ink.lua` loaded from `hyprland.lua`, or `screen-ink.conf` sourced from `hyprland.conf`), Sway (`~/.config/sway/screen-ink.conf` included from `config`) or GNOME (gsettings custom shortcuts). `--uninstall` removes them.
2. **Windows (`platform_win.cpp`)**
   - Overlays are per-pixel-alpha layered windows (`WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW`). The renderer draws off-screen and the frame is presented with `UpdateLayeredWindow` (`IPlatform::begin_cpu_frame` / `end_cpu_frame`). A GL window made transparent with DWM blur-behind is not used, because on some multi-monitor AMD setups it is shown solid black, and a window exactly covering a monitor is promoted to "fullscreen" and loses transparency.
   - `WS_EX_TRANSPARENT` toggling for click-through. In draw mode the background alpha is 1/255 so the invisible overlay still receives clicks.
   - Named pipe for CLI commands (`--show-hide`, `--quit`, `--zoom`).
   - GDI `BitBlt` of the selected monitor for the zoom snapshot, with D3D11 `IDXGIOutputDuplication` (on the matching adapter/output) as a fallback.
3. **macOS (`platform_mac.mm`)**
   - Compiled with `-ObjC++ -fobjc-arc`.
   - `NSScreenSaverWindowLevel`; click-through via `SDL_SetWindowShape` with a fully transparent shape (SDL re-derives `ignoresMouseEvents` from the shape on every mouse move over a transparent window, so setting the flag alone does not stick), and keyboard focus handed back to the previously frontmost app.
   - UNIX domain socket in `$TMPDIR` for CLI commands (`--show-hide`, `--quit`, `--zoom`). No event tap, so no Accessibility permission is needed.
   - `ScreenCaptureKit`: `SCScreenshotManager` for the zoom/screenshot snapshot of the monitor under the window (excluding this app's own windows), `SCStream` for live capture.
   - Daemon: Carbon `RegisterEventHotKey` (no Accessibility permission needed) under an `NSApplication` with the Prohibited activation policy (no Dock icon); LaunchAgent for login.
