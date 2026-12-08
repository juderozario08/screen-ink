# Build & Verification Guide

## Prerequisites

- **CMake:** 3.22 or newer, and **Ninja**
- **Make:** GNU Make, for the convenience targets below (optional; plain CMake works too)
- **Compiler:** any C++20 GCC or Clang on PATH. On Windows use MinGW-w64 GCC or Clang (for example `scoop install gcc`); no Visual Studio is needed. On macOS, Apple Clang (Objective-C++ with `-ObjC++ -fobjc-arc`).
- **Git & Network Access:** Required on initial configure for CMake `FetchContent` (`SDL3`, `glm`, `glad`, `stb`)
- **Python 3:** used by glad's generator. If its `jinja2` package is missing, CMake creates a private venv in `build/` and installs it there.
- **Platform Libraries:**
  - **Linux:** `wayland-client` and `wayland-scanner` (Wayland), and X11 (`Xlib`, `Xext`/`Xshape`, `XShm`) development libraries. At run time, Wayland screen capture (zoom, `P`) needs [`grim`](https://sr.ht/~emersion/grim/). Arch: `pacman -S wayland libx11 libxext grim`. Debian/Ubuntu: `apt install libwayland-dev libx11-dev libxext-dev grim`.
  - **Windows:** Win32, Direct3D 11 (`d3d11`), DXGI (`dxgi`), DWM and OpenGL (`opengl32`) import libraries, all included with MinGW-w64
  - **macOS:** Cocoa, CoreGraphics, ScreenCaptureKit, Metal/OpenGL frameworks

## Quick Make Targets

The `Makefile` at the repository root is a thin wrapper around CMake:

```bash
make            # Configure (first time only) and build, in parallel on all cores
make run        # Build if needed, then start with the drawing overlay showing (--show)
make install    # Build, then install the start/quit hotkey daemon (asks for the hotkey)
make install HOTKEY=Ctrl+Shift+F9   # ...same, without asking
make uninstall  # Remove the hotkey daemon and its login entry
make test       # Build if needed, then run the CTest suite in parallel
make rebuild    # Clean, then build
make clean      # Remove the build directory
make help       # List targets and the current settings
```

`make install` registers `build/screen-ink` itself (and the shaders are read from
the source tree), so run it again after `make clean` or moving the repository.
Where it starts at login: a `HKCU\...\Run` registry value (Windows), a LaunchAgent
`~/Library/LaunchAgents/dev.screen-ink.daemon.plist` (macOS), or
`~/.config/autostart/screen-ink-daemon.desktop` (Linux/X11). Wayland lets no
app grab global keys, so there `make install` binds the hotkeys in the desktop's
own settings instead: Hyprland (`~/.config/hypr/screen_ink.lua`, or
`screen-ink.conf`, loaded by one line it adds to your main config), Sway
(`~/.config/sway/screen-ink.conf`) or GNOME (custom keyboard shortcuts).
`make uninstall` removes them again. Overlays started by the daemon log to
`screen-ink.log` in the state directory (`%LOCALAPPDATA%\screen-ink`,
`~/Library/Application Support/screen-ink`, `~/.local/state/screen-ink`).

On macOS, F4 is a media key on Apple keyboards unless "Use F1, F2, etc. keys as
standard function keys" is on, so the default is pressed as `Cmd+fn+F4`. The
screenshot (`P`) and zoom need Screen Recording permission.

Overrides: `make BUILD_TYPE=Debug`, `make JOBS=8`, `make CC=clang CXX=clang++` (then `make rebuild`).

Everything builds in parallel: Ninja compiles every file of every target (SDL, glad,
the app) concurrently on `JOBS` cores (default: all of them).

The build also writes `build/compile_commands.json`, which clangd and other
editors pick up automatically for code completion and diagnostics.

On Windows with MinGW, the runtime libraries are linked statically, so
`build/screen-ink.exe` runs on its own with no extra DLLs.

## Configure & Build (Direct CMake)

The same commands work on Linux, macOS and Windows:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

## Verification Checks

Once built, run the following checks from the repository root (`make test` runs 1 and the `--help` smoke test through CTest):

1. **Self-Test (`--self-test`):**
   - Verify `Camera2D::screen_to_world(world_to_screen(p))` round-trip accuracy (`< 1e-5` error) across `1.0x`, `4.0x`, and `16.0x` zoom.
   - Verify every tool produces drawable geometry, including single clicks and tiny drags.
   - Verify hotkey text parsing (`Super+F4`, `cmd+f4`, `Ctrl+Alt+Shift+K`, invalid forms).
2. **CLI Flag Smoke Tests:**
   ```bash
   ./build/screen-ink --help
   ./build/screen-ink --toggle   # starts the overlay; run again to quit it
   ```
