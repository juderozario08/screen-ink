# Architecture

`screen-ink` separates application state, coordinate/geometry math, OpenGL 3.3 rendering, and OS-specific window/capture/hotkey integration into four layers.

## Design Rules

- **C++20 Standard:** Compiled with `-std=c++20`.
- **Strict RAII:** Resource lifetimes (GL handles, SDL handles, OS window/capture handles) are managed by RAII wrappers and smart pointers. Zero raw `new` or `delete`.
- **Platform Isolation:** Zero `#ifdef` OS directives outside `src/platform/`. All OS-specific code lives behind `IPlatform` (`src/platform/platform.hpp`) and is selected at build time by CMake.

## Application State Machine

```text
  start/quit hotkey (daemon) --> process starts in [OVERLAY_DRAW] ... hotkey again: process exits

  [OVERLAY_DRAW] ---(Escape / Tab / Ctrl+Alt+D)---> [PASSTHROUGH]  (toolbar hidden, drawings stay)
       ^  <------------(Tab / Ctrl+Alt+D)------------'
       |
       +--(Mouse Wheel Up / Ctrl+Alt+Z)--> [ZOOM_INSPECT] --(Escape / Ctrl+Alt+Z)--> [OVERLAY_DRAW]
```

`HIDDEN` is only the state before the first overlay is shown.

## Processes

- **Hotkey daemon** (`screen-ink --daemon`, started at login after `make install`): no SDL, windows or GL. It registers the start/quit hotkey with the OS and blocks in the OS wait (`GetMessage` / `[NSApp run]` / `XNextEvent`), so it costs no CPU while idle. On a press it asks a running overlay to quit over IPC (`--quit`); if none answers it starts `screen-ink --show` detached. A lock file holding its pid (`daemon.pid` in the state directory) keeps it single-instance and lets `--install`/`--uninstall` stop it.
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
- `canvas.hpp` / `canvas.cpp`: Stroke storage in normalized desktop coordinates and undo/redo command history (`Ctrl+Z` / `Ctrl+Y` / `C`).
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
   - Detects `WAYLAND_DISPLAY` vs `DISPLAY`.
   - **Wayland:** `wl_surface_set_input_region` for click-through, `wlr-screencopy` / PipeWire portal capture, and UNIX domain socket (`/tmp/screen-ink.sock`) CLI trigger (`--toggle`, `--zoom`).
   - **X11 fallback:** `XShapeCombineRectangles` for click-through, `XGrabKey` for hotkeys, and `XShmGetImage` for screen capture.
2. **Windows (`platform_win.cpp`)**
   - Overlays are per-pixel-alpha layered windows (`WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW`). The renderer draws off-screen and the frame is presented with `UpdateLayeredWindow` (`IPlatform::begin_cpu_frame` / `end_cpu_frame`). A GL window made transparent with DWM blur-behind is not used, because on some multi-monitor AMD setups it is shown solid black, and a window exactly covering a monitor is promoted to "fullscreen" and loses transparency.
   - `WS_EX_TRANSPARENT` toggling for click-through. In draw mode the background alpha is 1/255 so the invisible overlay still receives clicks.
   - `RegisterHotKey` for global hotkeys.
   - GDI `BitBlt` of the selected monitor for the zoom snapshot, with D3D11 `IDXGIOutputDuplication` (on the matching adapter/output) as a fallback.
3. **macOS (`platform_mac.mm`)**
   - Compiled with `-ObjC++ -fobjc-arc`.
   - `NSScreenSaverWindowLevel`; click-through via `SDL_SetWindowShape` with a fully transparent shape (SDL re-derives `ignoresMouseEvents` from the shape on every mouse move over a transparent window, so setting the flag alone does not stick), and keyboard focus handed back to the previously frontmost app.
   - Passive `CGEventTapCreate` for global hotkeys; UNIX domain socket in `$TMPDIR` for CLI commands (`--quit`, `--zoom`).
   - `ScreenCaptureKit`: `SCScreenshotManager` for the zoom/screenshot snapshot of the monitor under the window (excluding this app's own windows), `SCStream` for live capture.
   - Daemon: Carbon `RegisterEventHotKey` (no Accessibility permission needed) under an `NSApplication` with the Prohibited activation policy (no Dock icon); LaunchAgent for login.
