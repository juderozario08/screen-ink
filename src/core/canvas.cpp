#include "core/canvas.hpp"

#include <cmath>
#include <glm/geometric.hpp>

namespace screen_ink {

void Canvas::begin_stroke(ToolType tool,
                          const glm::vec4& color,
                          float half_width_norm,
                          const glm::vec2& start_world) {
    Stroke s;
    s.tool = tool;
    s.color = color;
    s.half_width_norm = half_width_norm;
    s.control_points.push_back(start_world);
    if (is_shape_tool(tool)) {
        s.control_points.push_back(start_world);
    }
    s.dirty = true;
    active_ = std::move(s);
}

void Canvas::update_stroke(const glm::vec2& world_pt) {
    if (!active_.has_value()) {
        return;
    }

    if (is_shape_tool(active_->tool)) {
        if (active_->control_points.size() < 2) {
            active_->control_points.push_back(world_pt);
        } else {
            active_->control_points[1] = world_pt;
        }
        active_->dirty = true;
        return;
    }

    if (active_->control_points.empty()) {
        active_->control_points.push_back(world_pt);
        active_->dirty = true;
        return;
    }

    glm::vec2 d = world_pt - active_->control_points.back();
    if (glm::dot(d, d) >= (0.0005f * 0.0005f)) {
        active_->control_points.push_back(world_pt);
        active_->dirty = true;
    }
}

void Canvas::end_stroke() {
    if (!active_.has_value()) {
        return;
    }
    strokes_.push_back(std::move(*active_));
    active_.reset();
    redo_stack_.clear();
}

void Canvas::cancel_stroke() {
    active_.reset();
}

bool Canvas::undo() {
    if (strokes_.empty()) {
        return false;
    }
    redo_stack_.push_back(std::move(strokes_.back()));
    strokes_.pop_back();
    return true;
}

bool Canvas::redo() {
    if (redo_stack_.empty()) {
        return false;
    }
    strokes_.push_back(std::move(redo_stack_.back()));
    redo_stack_.pop_back();
    return true;
}

void Canvas::clear() {
    active_.reset();
    strokes_.clear();
    redo_stack_.clear();
}

bool Canvas::empty() const {
    return strokes_.empty() && !active_.has_value();
}

void Canvas::rebuild_dirty_meshes(float aspect_ratio) {
    const bool aspect_changed = std::abs(aspect_ratio - last_aspect_ratio_) > 1e-4f;
    last_aspect_ratio_ = aspect_ratio;

    for (auto& s : strokes_) {
        if (s.dirty || aspect_changed) {
            s.cached_meshes = build_stroke_meshes(s.tool, s.control_points, aspect_ratio, s.half_width_norm);
            s.dirty = false;
        }
    }

    if (active_.has_value() && (active_->dirty || aspect_changed)) {
        active_->cached_meshes = build_stroke_meshes(
            active_->tool, active_->control_points, aspect_ratio, active_->half_width_norm);
        active_->dirty = false;
    }
}

} // namespace screen_ink
