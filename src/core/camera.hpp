#pragma once

#include <glm/vec2.hpp>

namespace screen_ink {

class Camera2D {
public:
    glm::vec2 viewport_size{1920.0f, 1080.0f};
    glm::vec2 pan{0.0f, 0.0f};
    float zoom = 1.0f;

    glm::vec2 screen_to_world(const glm::vec2& px) const;
    glm::vec2 world_to_screen(const glm::vec2& w) const;

    void zoom_at(const glm::vec2& mouse_px, float zoom_factor);
    void pan_by_pixels(const glm::vec2& delta_px);
    void reset();
    float aspect_ratio() const;
};

} // namespace screen_ink
