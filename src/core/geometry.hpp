#pragma once

#include "app_state.hpp"

#include <glm/vec2.hpp>
#include <vector>

namespace screen_ink {

struct StrokeVertex {
    glm::vec2 pos;
    glm::vec2 normal;
    float edge_dist;
};

struct RibbonMesh {
    std::vector<StrokeVertex> vertices;
};

std::vector<glm::vec2> filter_points(const std::vector<glm::vec2>& points,
                                     float min_dist = 0.0005f);

std::vector<glm::vec2> subdivide_catmull_rom(const std::vector<glm::vec2>& points,
                                             int subdivisions = 8);

RibbonMesh tessellate_polyline(const std::vector<glm::vec2>& world_points,
                               float aspect_ratio,
                               bool closed = false);

// Filled round disc (used for round caps/joins and single-click dots).
RibbonMesh make_disc(const glm::vec2& center, int segments = 20);

std::vector<RibbonMesh> build_stroke_meshes(ToolType tool,
                                            const std::vector<glm::vec2>& control_points,
                                            float aspect_ratio,
                                            float half_width_norm);

} // namespace screen_ink
