#pragma once

#include "app_state.hpp"
#include "core/geometry.hpp"

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <optional>
#include <vector>

namespace screen_ink {

struct Stroke {
    ToolType tool = ToolType::PEN;
    glm::vec4 color{0.96f, 0.24f, 0.24f, 1.0f};
    float half_width_norm = 0.0026f;
    std::vector<glm::vec2> control_points;
    std::vector<RibbonMesh> cached_meshes;
    bool dirty = true;
};

class Canvas {
public:
    void begin_stroke(ToolType tool,
                      const glm::vec4& color,
                      float half_width_norm,
                      const glm::vec2& start_world);

    void update_stroke(const glm::vec2& world_pt);
    void end_stroke();
    void cancel_stroke();

    bool undo();
    bool redo();
    void clear();

    bool empty() const;
    const std::vector<Stroke>& strokes() const { return strokes_; }
    const std::optional<Stroke>& active_stroke() const { return active_; }

    void rebuild_dirty_meshes(float aspect_ratio);

private:
    std::vector<Stroke> strokes_;
    std::vector<Stroke> redo_stack_;
    std::optional<Stroke> active_;
    float last_aspect_ratio_ = -1.0f;
};

} // namespace screen_ink
