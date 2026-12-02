# Technical Specification

## 1. Coordinate System & Camera (`core/camera.hpp` & `.cpp`)

All stroke vertices are stored in normalized desktop coordinates `[0.0, 1.0] x [0.0, 1.0]`.

- `screen_to_world(px) = (px / (viewport_size * zoom)) + pan`
- `world_to_screen(w) = (w - pan) * zoom * viewport_size`

### Cursor-Anchored Zoom (`zoom_at`)

```cpp
glm::vec2 world_before = screen_to_world(mouse_px);
zoom = std::clamp(zoom * zoom_factor, 1.0f, 16.0f);
glm::vec2 world_after = screen_to_world(mouse_px);
pan += (world_before - world_after);
float max_pan = 1.0f - (1.0f / zoom);
pan = glm::clamp(pan, glm::vec2(0.0f), glm::vec2(max_pan));
```

- Zoom range: `[1.0f, 16.0f]`.
- Round-trip accuracy requirement: `Camera2D::screen_to_world(world_to_screen(p))` error `< 1e-5` across `1.0x`, `4.0x`, and `16.0x` zoom.

## 2. Stroke Geometry (`core/geometry.cpp`)

- **Point Filtering:** Discard consecutive input points closer than `0.0005f` in normalized world space.
- **Spline Subdivision:** Subdivide points using a 4-point Catmull-Rom spline with `8` subdivisions per segment.
- **Ribbon Tessellation:** Tessellate into a triangle-strip ribbon with perpendicular normals and signed edge distance `u in [-1.0, +1.0]`.
- **Fragment Anti-Aliasing (`shaders/stroke.frag`):**
  ```glsl
  float alpha_aa = smoothstep(1.0, 0.85, abs(v_edge_dist));
  ```

### Annotation Tools
- **Freehand Pen:** Opaque (`alpha = 1.0`) spline ribbon with round caps.
- **Highlighter:** Translucent (`alpha = 0.35`) spline ribbon (no caps, so overlaps don't darken).
- **Line:** Straight segment from drag start to cursor, round caps.
- **Arrow:** Line shaft with directional arrowhead in normalized world space.
- **Rectangle:** Axis-aligned bounding box stroke from drag start to current cursor position, round corners.
- **Ellipse:** Closed 96-segment ellipse inscribed in the drag rectangle.
- A single click (or zero-length drag) with any tool draws a round dot.

### Colour Palette
Excalidraw-style open-color stroke shades: black `#1E1E1E`, white `#F8F9FA`, red `#E03131`, orange `#E8590C`, yellow `#FAB005`, green `#2F9E44`, cyan `#0C8599`, blue `#1971C2`, violet `#6741D9`, pink `#C2255C`.

## 3. OpenGL 3.3 Renderer (`render/gl_renderer.cpp`)

- **Alpha Blending:**
  ```cpp
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  ```
  Ensures transparent overlay regions remain 100% clear over the desktop.
- **Frame Upload:** Upload captured `BGRA` desktop frames via double-buffered Pixel Buffer Objects (`GL_PIXEL_UNPACK_BUFFER`) into a `GL_RGBA8` texture.
- **Zoom Texture Filtering:** Dynamically switch texture magnification filter:
  - `GL_LINEAR` when `zoom < 2.5f`
  - `GL_NEAREST` when `zoom >= 2.5f`
- **Custom Reticle:** In `ZOOM_INSPECT` mode, hide the OS cursor and draw a custom crosshair reticle.

## 4. HUD Bar (`render/hud.cpp`)

Compact bottom-center OpenGL HUD bar, shown on the monitor under the mouse, containing clickable swatches for:
- **Tool:** Pen, Highlighter, Line, Arrow, Rect, Ellipse
- **Color:** the 10-colour palette above
- **Stroke Width:** Selectable width presets
- **Pin (`Tab`):** Toggle `PASSTHROUGH` click-through mode
- **Clear (`C`):** Clear all strokes from the canvas

## 5. Platform Interface (`src/platform/platform.hpp`)

`IPlatform` exposes:
- `configure_overlay_window(void* native_handle)`
- `set_click_through(void* native_handle, bool enabled)`
- `register_hotkeys()`
- `poll_hotkey()`
- `capture_single_frame(CaptureFrame& out)`
- `start_live_capture()`
- `stop_live_capture()`
- `get_latest_frame(CaptureFrame& out)`
- `get_dpi_scale() const`
- `select_capture_monitor(void* native_handle)` — capture the monitor a window is on (default: no-op)
- `begin_cpu_frame(...)` / `end_cpu_frame(...)` / `presents_from_cpu()` / `forget_window(...)` — optional CPU presentation of off-screen-rendered, premultiplied BGRA frames (used on Windows)

## 6. Verification Criteria

1. Clean `Release` build via CMake with exit code `0` and no compiler warnings or linker errors.
2. Headless/unit sanity check verifying `Camera2D::screen_to_world(world_to_screen(p))` round-trip error `< 1e-5` across `1.0x`, `4.0x`, and `16.0x` zoom.
3. Every tool produces drawable geometry, including single clicks and tiny drags (part of `--self-test`).
4. CLI flags `--help` and `--toggle` execute cleanly.
