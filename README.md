# screen-ink

A cross-platform C++20 desktop screen annotation and live zoom utility using OpenGL 3.3 Core and SDL3.

> **Build & Usage:** `make` builds (in parallel), `make run` builds and starts with the drawing overlay showing, `make install` sets up the start/quit hotkey, `make test` runs the tests. See [BUILD.md](./BUILD.md).

## Core Capabilities

1. **Start / Quit Hotkey (background daemon)**
   - `Win+F4` (Windows), `Super+F4` (Linux) or `Cmd+F4` (macOS) starts screen-ink; pressing it again quits it and its drawings. Set up with `make install`, which asks for the shortcut (Enter keeps the default) and runs the daemon at login.
   - The daemon (`screen-ink --daemon`) is not the app: it loads no windows or GPU state and sleeps in the OS hotkey wait (`RegisterHotKey`, Carbon `RegisterEventHotKey`, X11 `XGrabKey`), so it uses no CPU and a few MB of memory until the hotkey is pressed. It then runs `screen-ink --toggle`.
   - Wayland does not let apps grab global keys: on GNOME, `make install` adds a custom shortcut that runs `screen-ink --toggle`; on other Wayland desktops, bind one yourself.
   - `make uninstall` removes it.
   - While the overlay runs: `Ctrl+Alt+D` shows the toolbar again after `Escape`, `Ctrl+Alt+Z` toggles zoom; a tray icon (`SDL_CreateTray`) offers the same plus Screenshot and Quit.

2. **`OVERLAY_DRAW` Mode**
   - One borderless, always-on-top, per-pixel transparent overlay per monitor, so you can draw on every screen. The toolbar follows the mouse to whichever monitor it is on, and each monitor keeps its own drawing.
   - Tools: Pen (`1`), Highlighter (`2`/`H`, `alpha = 0.35`), Line (`3`/`L`), Arrow (`4`/`A`), Rectangle (`5`/`R`), Ellipse (`6`/`O`). Opaque tools have round caps and corners; a single click draws a dot.
   - Colours: an Excalidraw-style palette of 10 (black, white, red, orange, yellow, green, cyan, blue, violet, pink). Click a swatch, or use `[` / `]`.
   - Stroke width: 3 presets, cycled with the toolbar button or `W`.
   - Editing: Undo (`Ctrl+Z`), Redo (`Ctrl+Y` or `Ctrl+Shift+Z`), Clear every monitor (`C`), Clear the monitor under the mouse (`Delete`).
   - Screenshot (`P`): saves the monitor under the mouse with its drawings (without the toolbar) as a PNG in your Pictures folder (`screen-ink_YYYY-MM-DD_HH-MM-SS.png`).
   - `Escape` hides the toolbar but leaves the drawings on screen: mouse clicks pass through to the windows below and keyboard focus goes back to the app you were using, so you can keep working (`PASSTHROUGH`).
   - Info button (ⓘ, the last toolbar button) or `I` / `?`: a panel listing every shortcut, including the start/quit hotkey you chose.

3. **`PASSTHROUGH` Mode (`Escape` or `Tab`)**
   - Keeps rendered annotations visible on screen, hides the toolbar, and enables OS-level mouse click-through so input passes directly to underlying windows. Press `Ctrl+Alt+D` (or use the tray) to go back to drawing.

4. **`ZOOM_INSPECT` Mode (`Mouse Wheel Up` or `Ctrl+Alt+Z`)**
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
