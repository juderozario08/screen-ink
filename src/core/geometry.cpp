#include "core/geometry.hpp"

#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace screen_ink {

namespace {

glm::vec2 safe_perp_aspect(const glm::vec2& tangent_world, float aspect_ratio) {
    glm::vec2 scaled(tangent_world.x * aspect_ratio, tangent_world.y);
    float len = glm::length(scaled);
    if (len < 1e-7f) {
        return {0.0f, 1.0f};
    }
    glm::vec2 dir = scaled / len;
    return {-dir.y, dir.x};
}

glm::vec2 catmull_rom_point(const glm::vec2& p0,
                            const glm::vec2& p1,
                            const glm::vec2& p2,
                            const glm::vec2& p3,
                            float t) {
    float t2 = t * t;
    float t3 = t2 * t;
    return 0.5f * ((2.0f * p1) +
                   (-p0 + p2) * t +
                   (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

} // namespace

std::vector<glm::vec2> filter_points(const std::vector<glm::vec2>& points,
                                     float min_dist) {
    std::vector<glm::vec2> out;
    if (points.empty()) {
        return out;
    }
    out.reserve(points.size());
    out.push_back(points.front());
    const float min_dist_sq = min_dist * min_dist;

    for (std::size_t i = 1; i < points.size(); ++i) {
        glm::vec2 d = points[i] - out.back();
        if (glm::dot(d, d) >= min_dist_sq) {
            out.push_back(points[i]);
        }
    }
    if (points.size() > 1) {
        glm::vec2 d = points.back() - out.back();
        if (glm::dot(d, d) > 1e-12f && out.size() == 1) {
            out.push_back(points.back());
        }
    }
    return out;
}

std::vector<glm::vec2> subdivide_catmull_rom(const std::vector<glm::vec2>& points,
                                             int subdivisions) {
    if (points.size() <= 1 || subdivisions <= 1) {
        return points;
    }
    if (points.size() == 2) {
        std::vector<glm::vec2> out;
        out.reserve(static_cast<std::size_t>(subdivisions) + 1);
        for (int i = 0; i <= subdivisions; ++i) {
            float t = static_cast<float>(i) / static_cast<float>(subdivisions);
            out.push_back(glm::mix(points[0], points[1], t));
        }
        return out;
    }

    std::vector<glm::vec2> out;
    out.reserve((points.size() - 1) * static_cast<std::size_t>(subdivisions) + 1);

    const std::size_t n = points.size();
    for (std::size_t i = 0; i + 1 < n; ++i) {
        glm::vec2 p0 = (i == 0) ? (2.0f * points[0] - points[1]) : points[i - 1];
        glm::vec2 p1 = points[i];
        glm::vec2 p2 = points[i + 1];
        glm::vec2 p3 = (i + 2 < n) ? points[i + 2] : (2.0f * points[n - 1] - points[n - 2]);

        for (int s = 0; s < subdivisions; ++s) {
            float t = static_cast<float>(s) / static_cast<float>(subdivisions);
            out.push_back(catmull_rom_point(p0, p1, p2, p3, t));
        }
    }
    out.push_back(points.back());
    return out;
}

RibbonMesh tessellate_polyline(const std::vector<glm::vec2>& world_points,
                               float aspect_ratio,
                               bool closed) {
    RibbonMesh mesh;
    if (world_points.empty()) {
        return mesh;
    }

    if (world_points.size() == 1) {
        return make_disc(world_points[0]);
    }

    const std::size_t n = world_points.size();
    mesh.vertices.reserve(n * 2);

    for (std::size_t i = 0; i < n; ++i) {
        glm::vec2 tangent{1.0f, 0.0f};
        if (closed && n >= 3) {
            std::size_t prev = (i == 0) ? (n - 1) : (i - 1);
            std::size_t next = (i + 1) % n;
            glm::vec2 t1 = world_points[i] - world_points[prev];
            glm::vec2 t2 = world_points[next] - world_points[i];
            float l1 = glm::length(t1);
            float l2 = glm::length(t2);
            if (l1 > 1e-7f) t1 /= l1;
            if (l2 > 1e-7f) t2 /= l2;
            tangent = t1 + t2;
            if (glm::length(tangent) < 1e-6f) {
                tangent = t2;
            }
        } else if (i == 0) {
            tangent = world_points[1] - world_points[0];
        } else if (i + 1 == n) {
            tangent = world_points[n - 1] - world_points[n - 2];
        } else {
            glm::vec2 t1 = world_points[i] - world_points[i - 1];
            glm::vec2 t2 = world_points[i + 1] - world_points[i];
            float l1 = glm::length(t1);
            float l2 = glm::length(t2);
            if (l1 > 1e-7f) t1 /= l1;
            if (l2 > 1e-7f) t2 /= l2;
            tangent = t1 + t2;
            if (glm::length(tangent) < 1e-6f) {
                tangent = t2;
            }
        }

        glm::vec2 normal = safe_perp_aspect(tangent, aspect_ratio);
        mesh.vertices.push_back({world_points[i], normal, -1.0f});
        mesh.vertices.push_back({world_points[i], normal, +1.0f});
    }

    if (closed && n >= 3) {
        // Close the loop: repeat the first pair so the strip joins seamlessly.
        const StrokeVertex first_a = mesh.vertices[0];
        const StrokeVertex first_b = mesh.vertices[1];
        mesh.vertices.push_back(first_a);
        mesh.vertices.push_back(first_b);
    }

    return mesh;
}

RibbonMesh make_disc(const glm::vec2& center, int segments) {
    // Triangle strip alternating centre (edge 0) and rim (edge 1). The normal is a
    // pixel-space unit direction, so the disc stays round at any aspect ratio, and
    // the edge distance gives the same anti-aliased rim as ribbons.
    RibbonMesh mesh;
    segments = std::max(segments, 6);
    mesh.vertices.reserve(static_cast<std::size_t>(segments + 1) * 2);
    constexpr float kTwoPi = 6.28318530718f;
    for (int i = 0; i <= segments; ++i) {
        const float a = kTwoPi * static_cast<float>(i) / static_cast<float>(segments);
        mesh.vertices.push_back({center, {0.0f, 0.0f}, 0.0f});
        mesh.vertices.push_back({center, {std::cos(a), std::sin(a)}, 1.0f});
    }
    return mesh;
}

std::vector<RibbonMesh> build_stroke_meshes(ToolType tool,
                                            const std::vector<glm::vec2>& control_points,
                                            float aspect_ratio,
                                            float half_width_norm) {
    std::vector<RibbonMesh> meshes;
    if (control_points.empty()) {
        return meshes;
    }

    // Opaque tools get round caps/joins. The translucent highlighter does not,
    // because overlapping caps would show up as darker blobs.
    const bool round_caps = (tool != ToolType::HIGHLIGHTER);
    auto add_segment = [&](const std::vector<glm::vec2>& pts, bool closed = false) {
        RibbonMesh ribbon = tessellate_polyline(pts, aspect_ratio, closed);
        if (!ribbon.vertices.empty()) {
            meshes.push_back(std::move(ribbon));
        }
    };
    auto add_cap = [&](const glm::vec2& p) {
        if (round_caps) {
            meshes.push_back(make_disc(p));
        }
    };

    if (tool == ToolType::PEN || tool == ToolType::HIGHLIGHTER) {
        auto filtered = filter_points(control_points, 0.0005f);
        if (filtered.size() == 1) {
            meshes.push_back(make_disc(filtered.front()));
            return meshes;
        }
        auto smooth = subdivide_catmull_rom(filtered, 8);
        add_segment(smooth);
        add_cap(smooth.front());
        add_cap(smooth.back());
        return meshes;
    }

    const glm::vec2 start = control_points.front();
    const glm::vec2 end = control_points.back();
    const glm::vec2 delta_scaled{(end.x - start.x) * aspect_ratio, end.y - start.y};
    if (control_points.size() < 2 || glm::length(delta_scaled) < 1e-6f) {
        meshes.push_back(make_disc(start));
        return meshes;
    }

    if (tool == ToolType::LINE) {
        add_segment({start, end});
        add_cap(start);
        add_cap(end);
        return meshes;
    }

    if (tool == ToolType::RECTANGLE) {
        glm::vec2 tl{std::min(start.x, end.x), std::min(start.y, end.y)};
        glm::vec2 br{std::max(start.x, end.x), std::max(start.y, end.y)};
        glm::vec2 tr{br.x, tl.y};
        glm::vec2 bl{tl.x, br.y};

        // Four straight sides plus round corner joins (no miter pinching).
        add_segment({tl, tr});
        add_segment({tr, br});
        add_segment({br, bl});
        add_segment({bl, tl});
        add_cap(tl);
        add_cap(tr);
        add_cap(br);
        add_cap(bl);
        return meshes;
    }

    if (tool == ToolType::ELLIPSE) {
        const glm::vec2 centre = (start + end) * 0.5f;
        const glm::vec2 radius = glm::abs(end - start) * 0.5f;
        constexpr int kSegments = 96;
        constexpr float kTwoPi = 6.28318530718f;
        std::vector<glm::vec2> ring;
        ring.reserve(kSegments);
        for (int i = 0; i < kSegments; ++i) {
            const float a = kTwoPi * static_cast<float>(i) / static_cast<float>(kSegments);
            ring.push_back(centre + glm::vec2(std::cos(a) * radius.x, std::sin(a) * radius.y));
        }
        add_segment(ring, true);
        return meshes;
    }

    if (tool == ToolType::ARROW) {
        add_segment({start, end});
        add_cap(start);
        add_cap(end);

        // Work in aspect-corrected space so the arrowhead angle is uniform.
        const float len = glm::length(delta_scaled);
        const glm::vec2 dir = delta_scaled / len;
        const glm::vec2 perp{-dir.y, dir.x};
        const float max_head = std::min(0.06f, len * 0.65f);
        const float min_head = std::min(0.012f, max_head);
        const float head_len = std::clamp(std::max(half_width_norm * 5.0f, len * 0.18f),
                                          min_head, max_head);
        const float wing_spread = head_len * 0.58f;

        auto to_world = [aspect_ratio](const glm::vec2& v) {
            return glm::vec2(v.x / aspect_ratio, v.y);
        };

        const glm::vec2 end_scaled{end.x * aspect_ratio, end.y};
        const glm::vec2 wing1 = to_world(end_scaled - dir * head_len + perp * wing_spread);
        const glm::vec2 wing2 = to_world(end_scaled - dir * head_len - perp * wing_spread);

        add_segment({wing1, end});
        add_segment({wing2, end});
        add_cap(wing1);
        add_cap(wing2);
        return meshes;
    }

    return meshes;
}

} // namespace screen_ink
