#include "core/camera.hpp"

#include <algorithm>
#include <glm/common.hpp>

namespace screen_ink {

glm::vec2 Camera2D::screen_to_world(const glm::vec2& px) const {
    glm::vec2 safe_vp = glm::max(viewport_size, glm::vec2(1.0f));
    return (px / (safe_vp * zoom)) + pan;
}

glm::vec2 Camera2D::world_to_screen(const glm::vec2& w) const {
    glm::vec2 safe_vp = glm::max(viewport_size, glm::vec2(1.0f));
    return (w - pan) * zoom * safe_vp;
}

void Camera2D::zoom_at(const glm::vec2& mouse_px, float zoom_factor) {
    glm::vec2 world_before = screen_to_world(mouse_px);
    zoom = std::clamp(zoom * zoom_factor, 1.0f, 16.0f);
    glm::vec2 world_after = screen_to_world(mouse_px);
    pan += (world_before - world_after);
    float max_pan = 1.0f - (1.0f / zoom);
    pan = glm::clamp(pan, glm::vec2(0.0f), glm::vec2(max_pan));
}

void Camera2D::pan_by_pixels(const glm::vec2& delta_px) {
    glm::vec2 safe_vp = glm::max(viewport_size, glm::vec2(1.0f));
    pan -= delta_px / (safe_vp * zoom);
    float max_pan = 1.0f - (1.0f / zoom);
    pan = glm::clamp(pan, glm::vec2(0.0f), glm::vec2(max_pan));
}

void Camera2D::reset() {
    pan = glm::vec2(0.0f, 0.0f);
    zoom = 1.0f;
}

float Camera2D::aspect_ratio() const {
    return (viewport_size.y > 0.0f) ? (viewport_size.x / viewport_size.y) : 1.0f;
}

} // namespace screen_ink
