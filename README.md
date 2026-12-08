# screen-ink

A cross-platform C++20 desktop screen annotation and live zoom utility using OpenGL 3.3 Core and SDL3.

> **Build & Usage:** `make` builds (in parallel), `make run` builds and starts with the drawing overlay showing, `make install` sets up the start/quit hotkey, `make test` runs the tests. See [BUILD.md](./BUILD.md).

## Core Capabilities

1. **Start / Quit Hotkey (background daemon)**
   - `Win+F4` (Windows), `Super+F4` (Linux) or `Cmd+F4` (macOS) starts screen-ink; pressed again, it quits screen-ink and its drawings.
   - The same shortcut plus `Shift` (`Win+Shift+F4`, `Super+Shift+F4`, `Cmd+Shift+F4`; plus `Alt` instead if your shortcut already has `Shift`) shows the toolbar again after `Escape` hid it, or hides it.
   - Set up with `make install`, which asks for the shortcut (Enter keeps the default) and runs the daemon at login.
   - The daemon (`screen-ink --daemon`) is not the app: it loads no windows or GPU state and sleeps in the OS hotkey wait (`RegisterHotKey`, Carbon `RegisterEventHotKey`, X11 `XGrabKey`), so it uses no CPU and a few MB of memory until a hotkey is pressed. It then does what `screen-ink --toggle` (start / quit) or `screen-ink --show-hide` does.
   - Wayland does not let apps grab global keys: on Hyprland, Sway and GNOME, `make install` binds the shortcuts in the compositor's config / settings to run `screen-ink --toggle` and `screen-ink --show-hide`; on other Wayland desktops, bind them yourself.
   - Linux overlays: on Wayland compositors with `wlr-layer-shell` (Hyprland, Sway, river, KDE, ...) each monitor gets an overlay-layer surface, above every window and panel and never tiled. On X11, and on GNOME Wayland through XWayland, they are always-on-top windows. Wayland screen capture (zoom, `P`) uses `grim`.
   - `make uninstall` removes it.
   - The overlay itself grabs no global keys. A tray icon (`SDL_CreateTray`) offers Show / Hide Toolbar, Zoom, Shortcuts, Screenshot, Clear and Quit.

2. **`OVERLAY_DRAW` Mode**
   - One borderless, always-on-top, per-pixel transparent overlay per monitor, so you can draw on every screen. The toolbar follows the mouse to whichever monitor it is on, and each monitor keeps its own drawing. On macOS each desktop (Space, including full-screen apps' Spaces) also keeps its own drawing: switching desktops shows that desktop's drawing, and switching back brings the earlier one back. (macOS has no public API for the current Space, so this uses the private `CGSManagedDisplayGetCurrentSpace`, looked up at runtime; if it's ever missing, desktops share one drawing.)
   - Tools: Pen (`1`), Highlighter (`2`/`H`, `alpha = 0.35`), Line (`3`/`L`), Arrow (`4`/`A`), Rectangle (`5`/`R`), Ellipse (`6`/`O`). Opaque tools have round caps and corners; a single click draws a dot.
   - Colours: an Excalidraw-style palette of 10 (black, white, red, orange, yellow, green, cyan, blue, violet, pink). Click a swatch, or use `[` / `]`.
   - Stroke width: 3 presets, cycled with the toolbar button or `W`.
   - Editing (Cmd works as Ctrl on macOS): Undo (`Ctrl+Z`), Redo (`Ctrl+R`; `Ctrl+Y` and `Ctrl+Shift+Z` also work), Clear this desktop on every monitor (`C`), Clear the monitor under the mouse (`Delete`).
   - Screenshot (`P`): saves the monitor under the mouse with its drawings (without the toolbar) as a PNG in your Pictures folder (`screen-ink_YYYY-MM-DD_HH-MM-SS.png`).
   - `Escape` hides the toolbar but leaves the drawings on screen: mouse clicks pass through to the windows below and keyboard focus goes back to the app you were using, so you can keep working (`PASSTHROUGH`).
   - Info button (ⓘ, the last toolbar button) or `I` / `?`: a panel listing every shortcut, including the start/quit hotkey you chose.

3. **`PASSTHROUGH` Mode (`Escape`)**
   - Keeps rendered annotations visible on screen, hides the toolbar, and enables OS-level mouse click-through so input passes directly to underlying windows. Press the show/hide hotkey (e.g. `Cmd+Shift+F4`), or use the tray, to bring the toolbar back.

4. **`ZOOM_INSPECT` Mode (`Mouse Wheel Up` or `Ctrl+=`; `Ctrl+-` zooms out, `Ctrl+0` or `Escape` returns to 1x)**
   - Captures a snapshot of the monitor under the mouse into an OpenGL texture, makes that monitor's overlay opaque, hides the OS cursor, and renders a custom crosshair reticle.
   - Supports smooth cursor-anchored zoom (`1.0x` to `16.0x`) and middle-mouse pan.
   - Vector strokes are stored in normalized `[0.0, 1.0]` desktop coordinates so annotations drawn while zoomed (e.g., `8.0x`) remain anchored to exact desktop features at `1.0x`.

## Tech Stack

- **Language:** C++20 (`-std=c++20`), strict RAII, zero raw `new`/`delete`, zero `#ifdef` OS directives outside `src/platform/`.
- **Build System:** CMake 3.22+ with `FetchContent` for:
  - `SDL3` (`release-3.2.x` or `main`)
  - `glm`
  - `glad` (OpenGL 3.3 Core)
  - `stb_image_write` (PNG screenshots)
- **Dependencies:** Zero paid or heavy UI dependencies.

## Repository Structure

```text
.
├── CMakeLists.txt
├── Makefile
├── README.md
├── ARCHITECTURE.md
├── SPEC.md
├── BUILD.md
├── protocols/
│   └── wlr-layer-shell-unstable-v1.xml
├── shaders/
│   ├── quad.vert
│   ├── quad.frag
│   ├── stroke.vert
│   └── stroke.frag
└── src/
    ├── main.cpp
    ├── launcher.hpp / launcher.cpp
    ├── app_state.hpp
    ├── io/
    │   └── png_writer.hpp / png_writer.cpp
    ├── core/
    │   ├── camera.hpp
    │   ├── camera.cpp
    │   ├── canvas.hpp
    │   ├── canvas.cpp
    │   ├── geometry.hpp
    │   └── geometry.cpp
    ├── render/
    │   ├── gl_renderer.hpp
    │   ├── gl_renderer.cpp
    │   ├── hud.hpp
    │   └── hud.cpp
    └── platform/
        ├── platform.hpp
        ├── platform_linux.cpp
        ├── platform_win.cpp
        ├── platform_mac.mm
        ├── system.hpp
        ├── system_posix.cpp
        ├── system_linux.cpp
        ├── system_win.cpp
        └── system_mac.mm
```

## Documentation

- [ARCHITECTURE.md](./ARCHITECTURE.md) — State machine, module responsibilities, and platform isolation boundaries.
- [SPEC.md](./SPEC.md) — Camera math, spline/ribbon geometry, OpenGL 3.3 rendering rules, HUD, and `IPlatform` contract.
- [BUILD.md](./BUILD.md) — Build prerequisites, CMake configure/build commands, and verification checks.
