#pragma once

#include "app_state.hpp"
#include "core/camera.hpp"
#include "core/canvas.hpp"
#include "platform/platform.hpp"
#include "render/hud.hpp"

#include <glad/gl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace screen_ink {

class GlBuffer {
public:
    GlBuffer() = default;
    ~GlBuffer();
    GlBuffer(const GlBuffer&) = delete;
    GlBuffer& operator=(const GlBuffer&) = delete;
    GlBuffer(GlBuffer&& other) noexcept;
    GlBuffer& operator=(GlBuffer&& other) noexcept;

    void create();
    void reset();
    GLuint id() const { return id_; }

private:
    GLuint id_ = 0;
};

class GlVertexArray {
public:
    GlVertexArray() = default;
    ~GlVertexArray();
    GlVertexArray(const GlVertexArray&) = delete;
    GlVertexArray& operator=(const GlVertexArray&) = delete;
    GlVertexArray(GlVertexArray&& other) noexcept;
    GlVertexArray& operator=(GlVertexArray&& other) noexcept;

    void create();
    void reset();
    GLuint id() const { return id_; }

private:
    GLuint id_ = 0;
};

class GlTexture {
public:
    GlTexture() = default;
    ~GlTexture();
    GlTexture(const GlTexture&) = delete;
    GlTexture& operator=(const GlTexture&) = delete;
    GlTexture(GlTexture&& other) noexcept;
    GlTexture& operator=(GlTexture&& other) noexcept;

    void create();
    void reset();
    GLuint id() const { return id_; }

private:
    GLuint id_ = 0;
};

class GlFramebuffer {
public:
    GlFramebuffer() = default;
    ~GlFramebuffer();
    GlFramebuffer(const GlFramebuffer&) = delete;
    GlFramebuffer& operator=(const GlFramebuffer&) = delete;

    void create();
    void reset();
    GLuint id() const { return id_; }

private:
    GLuint id_ = 0;
};

class GlProgram {
public:
    GlProgram() = default;
    ~GlProgram();
    GlProgram(const GlProgram&) = delete;
    GlProgram& operator=(const GlProgram&) = delete;
    GlProgram(GlProgram&& other) noexcept;
    GlProgram& operator=(GlProgram&& other) noexcept;

    bool load_from_files(const std::string& vert_path, const std::string& frag_path);
    void reset();
    GLuint id() const { return id_; }

private:
    GLuint id_ = 0;
};

class GLRenderer {
public:
    bool init(const std::string& base_path);
    void shutdown();

    // Render into an off-screen framebuffer instead of the window, for platforms
    // that present frames from the CPU (see IPlatform::begin_cpu_frame).
    void set_offscreen(bool enabled) { offscreen_ = enabled; }

    // Reads the last rendered off-screen frame as bottom-up, premultiplied BGRA.
    bool read_frame_bgra(std::uint8_t* dst, int width, int height);

    void upload_capture_frame(const CaptureFrame& frame);
    void clear_capture_frame();
    bool has_capture_frame() const { return has_desktop_frame_; }

    // Screenshot: draws the uploaded capture frame at 1x with the canvas's strokes
    // on top (no HUD) into a frame-sized off-screen target and reads it back as
    // top-down, opaque RGBA. Needs a capture frame (upload_capture_frame).
    bool render_snapshot(Canvas& canvas, std::vector<std::uint8_t>& rgba, int& width, int& height);

    // Renders one overlay window. `state.mode` is that window's view mode
    // (only the zoomed monitor is in ZOOM_INSPECT); the HUD is drawn only on
    // the monitor the mouse is on.
    void render(const AppState& state,
                const Camera2D& camera,
                Canvas& canvas,
                const HudBar& hud,
                bool show_hud);

private:
    // Queues a ribbon; flush_ribbons() uploads every queued vertex in one go and
    // draws them in order. One upload per frame matters on macOS, whose OpenGL
    // stalls the CPU until the GPU is done whenever a buffer still in use by an
    // earlier draw is updated (it was once per stroke and toolbar piece).
    void draw_ribbon(const std::vector<StrokeVertex>& vertices,
                     const glm::vec4& color,
                     float half_width,
                     const glm::vec2& pan,
                     float zoom,
                     const glm::vec2& viewport_size,
                     bool screen_space,
                     bool aa_enabled);

    void flush_ribbons();

    void draw_reticle(const glm::vec2& mouse_px, const glm::vec2& viewport_size);

    GlProgram quad_prog_;
    GlProgram stroke_prog_;

    GlVertexArray quad_vao_;
    GlBuffer quad_vbo_;

    GlVertexArray stroke_vao_;
    GlBuffer stroke_vbo_;
    std::size_t stroke_vbo_capacity_ = 0;

    struct RibbonDraw {
        GLint first;
        GLsizei count;
        glm::vec4 color;
        float half_width;
        glm::vec2 pan;
        float zoom;
        glm::vec2 viewport_size;
        bool screen_space;
        bool aa_enabled;
    };
    std::vector<StrokeVertex> batch_vertices_;
    std::vector<RibbonDraw> batch_draws_;

    struct StrokeUniforms {
        GLint pan = -1, zoom = -1, viewport_size = -1, half_width = -1;
        GLint screen_space = -1, color = -1, aa_enabled = -1;
    } su_;

    void ensure_offscreen_target(int width, int height);

    bool offscreen_ = false;
    GlFramebuffer fbo_;
    GlTexture fbo_color_;
    int fbo_width_ = 0;
    int fbo_height_ = 0;

    GlTexture desktop_tex_;
    std::array<GlBuffer, 2> pbos_;
    int pbo_index_ = 0;
    std::size_t pbo_capacity_ = 0;
    int tex_width_ = 0;
    int tex_height_ = 0;
    bool has_desktop_frame_ = false;
    bool initialized_ = false;
};

} // namespace screen_ink
