#include "render/gl_renderer.hpp"

#include <glm/geometric.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <utility>

namespace screen_ink {

namespace {

std::string read_text_file(const std::string& path) {
    std::ifstream ifs(path, std::ios::in | std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string text = ss.str();
    // GLSL compilers reject a UTF-8 byte-order mark; strip it if an editor added one.
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return text;
}

std::string resolve_shader_path(const std::string& base_path, const std::string& filename) {
    namespace fs = std::filesystem;
    if (!base_path.empty()) {
        fs::path p1 = fs::path(base_path) / "shaders" / filename;
        if (fs::exists(p1)) {
            return p1.string();
        }
    }
    fs::path p2 = fs::path("shaders") / filename;
    if (fs::exists(p2)) {
        return p2.string();
    }
    fs::path p3 = fs::path(SCREEN_INK_SHADER_DIR) / filename;
    if (fs::exists(p3)) {
        return p3.string();
    }
    return p2.string();
}

GLuint compile_shader(GLenum type, const std::string& source, const std::string& label) {
    GLuint shader = glCreateShader(type);
    const char* src_ptr = source.c_str();
    glShaderSource(shader, 1, &src_ptr, nullptr);
    glCompileShader(shader);

    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint log_len = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_len);
        std::string log(static_cast<std::size_t>(std::max(log_len, 1)), '\0');
        glGetShaderInfoLog(shader, log_len, nullptr, log.data());
        std::cerr << "[screen-ink] Shader compile error (" << label << "): " << log << "\n";
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

} // namespace

// --- RAII OpenGL wrappers ---

GlBuffer::~GlBuffer() { reset(); }
GlBuffer::GlBuffer(GlBuffer&& other) noexcept : id_(std::exchange(other.id_, 0)) {}
GlBuffer& GlBuffer::operator=(GlBuffer&& other) noexcept {
    if (this != &other) {
        reset();
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}
void GlBuffer::create() {
    reset();
    glGenBuffers(1, &id_);
}
void GlBuffer::reset() {
    if (id_ != 0) {
        glDeleteBuffers(1, &id_);
        id_ = 0;
    }
}

GlVertexArray::~GlVertexArray() { reset(); }
GlVertexArray::GlVertexArray(GlVertexArray&& other) noexcept : id_(std::exchange(other.id_, 0)) {}
GlVertexArray& GlVertexArray::operator=(GlVertexArray&& other) noexcept {
    if (this != &other) {
        reset();
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}
void GlVertexArray::create() {
    reset();
    glGenVertexArrays(1, &id_);
}
void GlVertexArray::reset() {
    if (id_ != 0) {
        glDeleteVertexArrays(1, &id_);
        id_ = 0;
    }
}

GlTexture::~GlTexture() { reset(); }
GlTexture::GlTexture(GlTexture&& other) noexcept : id_(std::exchange(other.id_, 0)) {}
GlTexture& GlTexture::operator=(GlTexture&& other) noexcept {
    if (this != &other) {
        reset();
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}
void GlTexture::create() {
    reset();
    glGenTextures(1, &id_);
}
void GlTexture::reset() {
    if (id_ != 0) {
        glDeleteTextures(1, &id_);
        id_ = 0;
    }
}

GlFramebuffer::~GlFramebuffer() { reset(); }
void GlFramebuffer::create() {
    reset();
    glGenFramebuffers(1, &id_);
}
void GlFramebuffer::reset() {
    if (id_ != 0) {
        glDeleteFramebuffers(1, &id_);
        id_ = 0;
    }
}

GlProgram::~GlProgram() { reset(); }
GlProgram::GlProgram(GlProgram&& other) noexcept : id_(std::exchange(other.id_, 0)) {}
GlProgram& GlProgram::operator=(GlProgram&& other) noexcept {
    if (this != &other) {
        reset();
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}
void GlProgram::reset() {
    if (id_ != 0) {
        glDeleteProgram(id_);
        id_ = 0;
    }
}

bool GlProgram::load_from_files(const std::string& vert_path, const std::string& frag_path) {
    reset();
    std::string vert_src = read_text_file(vert_path);
    std::string frag_src = read_text_file(frag_path);
    if (vert_src.empty() || frag_src.empty()) {
        std::cerr << "[screen-ink] Failed to read shaders: " << vert_path << ", " << frag_path << "\n";
        return false;
    }

    GLuint vs = compile_shader(GL_VERTEX_SHADER, vert_src, vert_path);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, frag_src, frag_path);
    if (vs == 0 || fs == 0) {
        if (vs != 0) glDeleteShader(vs);
        if (fs != 0) glDeleteShader(fs);
        return false;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint log_len = 0;
        glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &log_len);
        std::string log(static_cast<std::size_t>(std::max(log_len, 1)), '\0');
        glGetProgramInfoLog(prog, log_len, nullptr, log.data());
        std::cerr << "[screen-ink] Program link error: " << log << "\n";
        glDeleteProgram(prog);
        return false;
    }

    id_ = prog;
    return true;
}

// --- GLRenderer ---

bool GLRenderer::init(const std::string& base_path) {
    shutdown();

    const std::string qv = resolve_shader_path(base_path, "quad.vert");
    const std::string qf = resolve_shader_path(base_path, "quad.frag");
    const std::string sv = resolve_shader_path(base_path, "stroke.vert");
    const std::string sf = resolve_shader_path(base_path, "stroke.frag");

    if (!quad_prog_.load_from_files(qv, qf) || !stroke_prog_.load_from_files(sv, sf)) {
        return false;
    }
    const GLuint sp = stroke_prog_.id();
    su_.pan = glGetUniformLocation(sp, "u_pan");
    su_.zoom = glGetUniformLocation(sp, "u_zoom");
    su_.viewport_size = glGetUniformLocation(sp, "u_viewport_size");
    su_.half_width = glGetUniformLocation(sp, "u_half_width");
    su_.screen_space = glGetUniformLocation(sp, "u_screen_space");
    su_.color = glGetUniformLocation(sp, "u_color");
    su_.aa_enabled = glGetUniformLocation(sp, "u_aa_enabled");

    // Fullscreen quad: NDC pos (top-left to bottom-right) paired with top-down UVs [0,1]
    const float quad_vertices[] = {
        // a_pos        a_uv
        -1.0f,  1.0f,   0.0f, 0.0f,
        -1.0f, -1.0f,   0.0f, 1.0f,
         1.0f,  1.0f,   1.0f, 0.0f,
         1.0f, -1.0f,   1.0f, 1.0f,
    };

    quad_vao_.create();
    quad_vbo_.create();
    glBindVertexArray(quad_vao_.id());
    glBindBuffer(GL_ARRAY_BUFFER, quad_vbo_.id());
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad_vertices), quad_vertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                          reinterpret_cast<const void*>(2 * sizeof(float)));

    stroke_vao_.create();
    stroke_vbo_.create();
    glBindVertexArray(stroke_vao_.id());
    glBindBuffer(GL_ARRAY_BUFFER, stroke_vbo_.id());
    stroke_vbo_capacity_ = 4096 * sizeof(StrokeVertex);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(stroke_vbo_capacity_), nullptr, GL_DYNAMIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(StrokeVertex),
                          reinterpret_cast<const void*>(offsetof(StrokeVertex, pos)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(StrokeVertex),
                          reinterpret_cast<const void*>(offsetof(StrokeVertex, normal)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(StrokeVertex),
                          reinterpret_cast<const void*>(offsetof(StrokeVertex, edge_dist)));

    glBindVertexArray(0);

    desktop_tex_.create();
    glBindTexture(GL_TEXTURE_2D, desktop_tex_.id());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    pbos_[0].create();
    pbos_[1].create();
    pbo_index_ = 0;
    pbo_capacity_ = 0;
    initialized_ = true;
    return true;
}

void GLRenderer::shutdown() {
    fbo_.reset();
    fbo_color_.reset();
    fbo_width_ = 0;
    fbo_height_ = 0;
    pbos_[0].reset();
    pbos_[1].reset();
    desktop_tex_.reset();
    stroke_vbo_.reset();
    stroke_vao_.reset();
    quad_vbo_.reset();
    quad_vao_.reset();
    stroke_prog_.reset();
    quad_prog_.reset();
    pbo_capacity_ = 0;
    stroke_vbo_capacity_ = 0;
    tex_width_ = 0;
    tex_height_ = 0;
    has_desktop_frame_ = false;
    initialized_ = false;
}

void GLRenderer::upload_capture_frame(const CaptureFrame& frame) {
    if (!initialized_ || !frame.valid()) {
        return;
    }

    const std::size_t expected_bytes =
        static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height) * 4u;
    if (frame.bgra_pixels.size() < expected_bytes) {
        return;
    }

    glBindTexture(GL_TEXTURE_2D, desktop_tex_.id());
    if (tex_width_ != frame.width || tex_height_ != frame.height) {
        tex_width_ = frame.width;
        tex_height_ = frame.height;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex_width_, tex_height_, 0,
                     GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    }

    const GLuint pbo = pbos_[static_cast<std::size_t>(pbo_index_)].id();
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    if (pbo_capacity_ < expected_bytes) {
        pbo_capacity_ = expected_bytes;
        glBufferData(GL_PIXEL_UNPACK_BUFFER, static_cast<GLsizeiptr>(pbo_capacity_), nullptr, GL_STREAM_DRAW);
    }

    void* dst = glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, static_cast<GLsizeiptr>(expected_bytes),
                                 GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
    if (dst != nullptr) {
        std::memcpy(dst, frame.bgra_pixels.data(), expected_bytes);
        glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tex_width_, tex_height_,
                        GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
        has_desktop_frame_ = true;
    }

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    pbo_index_ = 1 - pbo_index_;
}

void GLRenderer::ensure_offscreen_target(int width, int height) {
    if (fbo_.id() != 0 && width == fbo_width_ && height == fbo_height_) {
        return;
    }
    fbo_color_.create();
    glBindTexture(GL_TEXTURE_2D, fbo_color_.id());
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);

    fbo_.create();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_.id());
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_color_.id(), 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "[screen-ink] Off-screen framebuffer incomplete\n";
    }
    fbo_width_ = width;
    fbo_height_ = height;
}

bool GLRenderer::read_frame_bgra(std::uint8_t* dst, int width, int height) {
    if (!initialized_ || dst == nullptr || fbo_.id() == 0 ||
        width != fbo_width_ || height != fbo_height_) {
        return false;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_.id());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, dst);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    return true;
}

void GLRenderer::clear_capture_frame() {
    has_desktop_frame_ = false;
}

void GLRenderer::draw_ribbon(const std::vector<StrokeVertex>& vertices,
                             const glm::vec4& color,
                             float half_width,
                             const glm::vec2& pan,
                             float zoom,
                             const glm::vec2& viewport_size,
                             bool screen_space,
                             bool aa_enabled) {
    if (vertices.size() < 3) {
        return;
    }
    batch_draws_.push_back({static_cast<GLint>(batch_vertices_.size()), static_cast<GLsizei>(vertices.size()),
                            color, half_width, pan, zoom, viewport_size, screen_space, aa_enabled});
    batch_vertices_.insert(batch_vertices_.end(), vertices.begin(), vertices.end());
}

void GLRenderer::flush_ribbons() {
    if (batch_draws_.empty()) {
        batch_vertices_.clear();
        return;
    }
    const std::size_t bytes = batch_vertices_.size() * sizeof(StrokeVertex);
    glBindVertexArray(stroke_vao_.id());
    glBindBuffer(GL_ARRAY_BUFFER, stroke_vbo_.id());
    if (bytes > stroke_vbo_capacity_) {
        stroke_vbo_capacity_ = bytes * 2;
    }
    // Orphan the old storage (the driver hands out fresh memory instead of
    // waiting for the GPU to finish with it), then upload the whole frame once.
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(stroke_vbo_capacity_), nullptr, GL_STREAM_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), batch_vertices_.data());

    glUseProgram(stroke_prog_.id());
    const RibbonDraw* prev = nullptr;
    for (const RibbonDraw& d : batch_draws_) {
        if (!prev || prev->pan != d.pan) glUniform2f(su_.pan, d.pan.x, d.pan.y);
        if (!prev || prev->zoom != d.zoom) glUniform1f(su_.zoom, d.zoom);
        if (!prev || prev->viewport_size != d.viewport_size) {
            glUniform2f(su_.viewport_size, d.viewport_size.x, d.viewport_size.y);
        }
        if (!prev || prev->half_width != d.half_width) glUniform1f(su_.half_width, d.half_width);
        if (!prev || prev->screen_space != d.screen_space) glUniform1i(su_.screen_space, d.screen_space ? 1 : 0);
        if (!prev || prev->color != d.color) glUniform4f(su_.color, d.color.r, d.color.g, d.color.b, d.color.a);
        if (!prev || prev->aa_enabled != d.aa_enabled) glUniform1i(su_.aa_enabled, d.aa_enabled ? 1 : 0);
        glDrawArrays(GL_TRIANGLE_STRIP, d.first, d.count);
        prev = &d;
    }
    glBindVertexArray(0);
    batch_draws_.clear();
    batch_vertices_.clear();
}

void GLRenderer::draw_reticle(const glm::vec2& mouse_px, const glm::vec2& viewport_size) {
    auto emit_line = [&](const glm::vec2& a, const glm::vec2& b, float hw, const glm::vec4& col) {
        glm::vec2 d = b - a;
        float len = glm::length(d);
        if (len < 1e-4f) return;
        glm::vec2 dir = d / len;
        glm::vec2 n{-dir.y, dir.x};
        std::vector<StrokeVertex> verts = {
            {a, n, -1.0f},
            {a, n,  1.0f},
            {b, n, -1.0f},
            {b, n,  1.0f},
        };
        draw_ribbon(verts, col, hw, {0.0f, 0.0f}, 1.0f, viewport_size, true, true);
    };

    const float gap = 5.0f;
    const float arm = 16.0f;
    const glm::vec4 dark{0.0f, 0.0f, 0.0f, 0.85f};
    const glm::vec4 light{0.98f, 0.98f, 0.98f, 0.98f};

    // Dark outer casing + bright inner crosshair
    emit_line({mouse_px.x - arm, mouse_px.y}, {mouse_px.x - gap, mouse_px.y}, 2.2f, dark);
    emit_line({mouse_px.x + gap, mouse_px.y}, {mouse_px.x + arm, mouse_px.y}, 2.2f, dark);
    emit_line({mouse_px.x, mouse_px.y - arm}, {mouse_px.x, mouse_px.y - gap}, 2.2f, dark);
    emit_line({mouse_px.x, mouse_px.y + gap}, {mouse_px.x, mouse_px.y + arm}, 2.2f, dark);

    emit_line({mouse_px.x - arm + 1.0f, mouse_px.y}, {mouse_px.x - gap, mouse_px.y}, 1.0f, light);
    emit_line({mouse_px.x + gap, mouse_px.y}, {mouse_px.x + arm - 1.0f, mouse_px.y}, 1.0f, light);
    emit_line({mouse_px.x, mouse_px.y - arm + 1.0f}, {mouse_px.x, mouse_px.y - gap}, 1.0f, light);
    emit_line({mouse_px.x, mouse_px.y + gap}, {mouse_px.x, mouse_px.y + arm - 1.0f}, 1.0f, light);
}

void GLRenderer::render(const AppState& state,
                        const Camera2D& camera,
                        Canvas& canvas,
                        const HudBar& hud,
                        bool show_hud) {
    if (!initialized_) {
        return;
    }

    const int vp_w = std::max(1, static_cast<int>(camera.viewport_size.x));
    const int vp_h = std::max(1, static_cast<int>(camera.viewport_size.y));
    if (offscreen_) {
        ensure_offscreen_target(vp_w, vp_h);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_.id());
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    glViewport(0, 0, vp_w, vp_h);

    if (state.mode == AppMode::ZOOM_INSPECT) {
        glClearColor(0.06f, 0.06f, 0.08f, 1.0f);
    } else if (state.mode == AppMode::OVERLAY_DRAW) {
        // Not quite transparent: per-pixel-alpha windows let clicks through pixels
        // with alpha 0, so this invisible 1/255 keeps the mouse on the overlay.
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f / 255.0f);
    } else {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    }
    glClear(GL_COLOR_BUFFER_BIT);

    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    if (state.mode == AppMode::ZOOM_INSPECT && has_desktop_frame_) {
        glUseProgram(quad_prog_.id());
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, desktop_tex_.id());

        const GLint mag_filter = (camera.zoom < 2.5f) ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);

        glUniform1i(glGetUniformLocation(quad_prog_.id(), "u_tex"), 0);
        glUniform2f(glGetUniformLocation(quad_prog_.id(), "u_pan"), camera.pan.x, camera.pan.y);
        glUniform1f(glGetUniformLocation(quad_prog_.id(), "u_zoom"), camera.zoom);
        glUniform1f(glGetUniformLocation(quad_prog_.id(), "u_opacity"), 1.0f);

        glBindVertexArray(quad_vao_.id());
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glBindVertexArray(0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    canvas.rebuild_dirty_meshes(camera.aspect_ratio());

    for (const auto& stroke : canvas.strokes()) {
        for (const auto& mesh : stroke.cached_meshes) {
            draw_ribbon(mesh.vertices, stroke.color, stroke.half_width_norm,
                        camera.pan, camera.zoom, camera.viewport_size, false, true);
        }
    }
    if (canvas.active_stroke().has_value()) {
        const auto& stroke = *canvas.active_stroke();
        for (const auto& mesh : stroke.cached_meshes) {
            draw_ribbon(mesh.vertices, stroke.color, stroke.half_width_norm,
                        camera.pan, camera.zoom, camera.viewport_size, false, true);
        }
    }

    if (show_hud && (state.mode == AppMode::OVERLAY_DRAW || state.mode == AppMode::ZOOM_INSPECT)) {
        auto draw_cmds = hud.build_draw_list(state, camera.viewport_size);
        for (const auto& cmd : draw_cmds) {
            draw_ribbon(cmd.vertices, cmd.color, cmd.half_width_px,
                        {0.0f, 0.0f}, 1.0f, camera.viewport_size, true, cmd.aa_enabled);
        }
    }

    if (state.mode == AppMode::ZOOM_INSPECT) {
        draw_reticle(state.mouse_px, camera.viewport_size);
    }
    flush_ribbons();
}

bool GLRenderer::render_snapshot(Canvas& canvas, std::vector<std::uint8_t>& rgba,
                                 int& width, int& height) {
    if (!initialized_ || !has_desktop_frame_ || tex_width_ <= 0 || tex_height_ <= 0) {
        return false;
    }
    width = tex_width_;
    height = tex_height_;

    GlTexture color;
    color.create();
    glBindTexture(GL_TEXTURE_2D, color.id());
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
    GlFramebuffer fbo;
    fbo.create();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo.id());
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color.id(), 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return false;
    }
    glViewport(0, 0, width, height);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    // The desktop at 1x, filling the frame.
    glUseProgram(quad_prog_.id());
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, desktop_tex_.id());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glUniform1i(glGetUniformLocation(quad_prog_.id(), "u_tex"), 0);
    glUniform2f(glGetUniformLocation(quad_prog_.id(), "u_pan"), 0.0f, 0.0f);
    glUniform1f(glGetUniformLocation(quad_prog_.id(), "u_zoom"), 1.0f);
    glUniform1f(glGetUniformLocation(quad_prog_.id(), "u_opacity"), 1.0f);
    glBindVertexArray(quad_vao_.id());
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);

    // Strokes are in normalized monitor coordinates, so they line up at any size.
    Camera2D camera;
    camera.viewport_size = {static_cast<float>(width), static_cast<float>(height)};
    canvas.rebuild_dirty_meshes(camera.aspect_ratio());
    for (const auto& stroke : canvas.strokes()) {
        for (const auto& mesh : stroke.cached_meshes) {
            draw_ribbon(mesh.vertices, stroke.color, stroke.half_width_norm,
                        camera.pan, camera.zoom, camera.viewport_size, false, true);
        }
    }
    flush_ribbons();

    // GL rows are bottom-up; image files are top-down.
    const std::size_t row = static_cast<std::size_t>(width) * 4u;
    std::vector<std::uint8_t> bottom_up(row * static_cast<std::size_t>(height));
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bottom_up.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    rgba.resize(bottom_up.size());
    for (int y = 0; y < height; ++y) {
        std::memcpy(rgba.data() + static_cast<std::size_t>(y) * row,
                    bottom_up.data() + static_cast<std::size_t>(height - 1 - y) * row, row);
    }
    for (std::size_t i = 3; i < rgba.size(); i += 4) {
        rgba[i] = 255;
    }
    return true;
}

} // namespace screen_ink
