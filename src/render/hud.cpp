#include "render/hud.hpp"

#include <cmath>
#include <glm/geometric.hpp>

namespace screen_ink {

namespace {

constexpr float kButtonSize = 32.0f;
constexpr float kButtonGap = 8.0f;
constexpr float kGroupGap = 16.0f;
constexpr float kSwatchGap = 4.0f;
constexpr float kPadX = 14.0f;
constexpr float kPadY = 10.0f;
constexpr float kBottomMargin = 20.0f;

void append_rect_fill(std::vector<HudDrawCmd>& cmds,
                      const glm::vec2& pos,
                      const glm::vec2& size,
                      const glm::vec4& color) {
    HudDrawCmd cmd;
    cmd.color = color;
    cmd.half_width_px = 0.0f;
    cmd.aa_enabled = false;
    cmd.vertices = {
        {{pos.x, pos.y}, {0.0f, 0.0f}, 0.0f},
        {{pos.x, pos.y + size.y}, {0.0f, 0.0f}, 0.0f},
        {{pos.x + size.x, pos.y}, {0.0f, 0.0f}, 0.0f},
        {{pos.x + size.x, pos.y + size.y}, {0.0f, 0.0f}, 0.0f},
    };
    cmds.push_back(std::move(cmd));
}

void append_screen_line(std::vector<HudDrawCmd>& cmds,
                        const glm::vec2& a,
                        const glm::vec2& b,
                        float half_width_px,
                        const glm::vec4& color) {
    glm::vec2 d = b - a;
    float len = glm::length(d);
    if (len < 1e-4f) {
        return;
    }
    glm::vec2 dir = d / len;
    glm::vec2 normal{-dir.y, dir.x};

    HudDrawCmd cmd;
    cmd.color = color;
    cmd.half_width_px = half_width_px;
    cmd.aa_enabled = true;
    cmd.vertices = {
        {a, normal, -1.0f},
        {a, normal,  1.0f},
        {b, normal, -1.0f},
        {b, normal,  1.0f},
    };
    cmds.push_back(std::move(cmd));
}

void append_rect_outline(std::vector<HudDrawCmd>& cmds,
                         const glm::vec2& pos,
                         const glm::vec2& size,
                         float half_width_px,
                         const glm::vec4& color) {
    glm::vec2 tl = pos;
    glm::vec2 tr{pos.x + size.x, pos.y};
    glm::vec2 br{pos.x + size.x, pos.y + size.y};
    glm::vec2 bl{pos.x, pos.y + size.y};
    append_screen_line(cmds, tl, tr, half_width_px, color);
    append_screen_line(cmds, tr, br, half_width_px, color);
    append_screen_line(cmds, br, bl, half_width_px, color);
    append_screen_line(cmds, bl, tl, half_width_px, color);
}

bool point_in_rect(const glm::vec2& pt, const glm::vec2& pos, const glm::vec2& size) {
    return pt.x >= pos.x && pt.x <= (pos.x + size.x) &&
           pt.y >= pos.y && pt.y <= (pos.y + size.y);
}

void append_polyline(std::vector<HudDrawCmd>& cmds,
                     const std::vector<glm::vec2>& pts,
                     float half_width_px,
                     const glm::vec4& color) {
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        append_screen_line(cmds, pts[i], pts[i + 1], half_width_px, color);
    }
}

void append_ellipse(std::vector<HudDrawCmd>& cmds,
                    const glm::vec2& c,
                    const glm::vec2& r,
                    float half_width_px,
                    const glm::vec4& color) {
    constexpr int kSeg = 20;
    std::vector<glm::vec2> pts;
    for (int i = 0; i <= kSeg; ++i) {
        const float a = 6.28318530718f * static_cast<float>(i) / static_cast<float>(kSeg);
        pts.push_back(c + glm::vec2(std::cos(a) * r.x, std::sin(a) * r.y));
    }
    append_polyline(cmds, pts, half_width_px, color);
}

// Lays the bar out with its top-left at the origin; returns the total size.
glm::vec2 layout_buttons(std::vector<HudButton>& out) {
    out.clear();
    float x = kPadX;
    const float y = kPadY;
    auto add = [&](HudAction action, int index, float gap_after) {
        out.push_back({action, index, {x, y}, {kButtonSize, kButtonSize}});
        x += kButtonSize + gap_after;
    };

    for (std::size_t i = 0; i < kAllTools.size(); ++i) {
        const bool last = (i + 1 == kAllTools.size());
        add(HudAction::TOOL, static_cast<int>(kAllTools[i]), last ? kGroupGap : kButtonGap);
    }
    for (std::size_t i = 0; i < kPalette.size(); ++i) {
        const bool last = (i + 1 == kPalette.size());
        add(HudAction::COLOR, static_cast<int>(i), last ? kGroupGap : kSwatchGap);
    }
    add(HudAction::WIDTH_CYCLE, 0, kGroupGap);
    add(HudAction::PIN_PASSTHROUGH, 0, kButtonGap);
    add(HudAction::CLEAR_CANVAS, 0, 0.0f);

    return {x + kPadX, kPadY * 2.0f + kButtonSize};
}

} // namespace

glm::vec4 HudBar::bar_rect(const glm::vec2& viewport_size) const {
    std::vector<HudButton> tmp;
    const glm::vec2 size = layout_buttons(tmp);
    const float x = std::floor((viewport_size.x - size.x) * 0.5f);
    const float y = viewport_size.y - size.y - kBottomMargin;
    return {x, y, size.x, size.y};
}

std::vector<HudButton> HudBar::compute_buttons(const glm::vec2& viewport_size) const {
    std::vector<HudButton> buttons;
    layout_buttons(buttons);
    const glm::vec4 bar = bar_rect(viewport_size);
    for (auto& b : buttons) {
        b.pos += glm::vec2(bar.x, bar.y);
    }
    return buttons;
}

bool HudBar::hit_test_bar(const glm::vec2& mouse_px, const glm::vec2& viewport_size) const {
    glm::vec4 r = bar_rect(viewport_size);
    return point_in_rect(mouse_px, {r.x, r.y}, {r.z, r.w});
}

HudClick HudBar::handle_click(const glm::vec2& mouse_px,
                              const glm::vec2& viewport_size,
                              AppState& state) const {
    for (const auto& btn : compute_buttons(viewport_size)) {
        if (!point_in_rect(mouse_px, btn.pos, btn.size)) {
            continue;
        }
        switch (btn.action) {
            case HudAction::TOOL:        state.active_tool = static_cast<ToolType>(btn.index); break;
            case HudAction::COLOR:       state.active_color = btn.index; break;
            case HudAction::WIDTH_CYCLE: state.width_preset = (state.width_preset + 1) % kWidthPresetCount; break;
            case HudAction::PIN_PASSTHROUGH:
            case HudAction::CLEAR_CANVAS:
            case HudAction::NONE:
                break;
        }
        return {btn.action, btn.index};
    }
    return {};
}

std::vector<HudDrawCmd> HudBar::build_draw_list(const AppState& state,
                                                const glm::vec2& viewport_size) const {
    std::vector<HudDrawCmd> cmds;
    glm::vec4 bar = bar_rect(viewport_size);

    // Translucent dark background panel
    append_rect_fill(cmds, {bar.x, bar.y}, {bar.z, bar.w}, {0.09f, 0.10f, 0.13f, 0.92f});
    append_rect_outline(cmds, {bar.x, bar.y}, {bar.z, bar.w}, 0.8f, {0.32f, 0.35f, 0.42f, 0.90f});

    const glm::vec4 fg{0.92f, 0.94f, 0.98f, 1.0f};
    const glm::vec4 current = palette_color(state.active_color);

    for (const auto& btn : compute_buttons(viewport_size)) {
        const glm::vec2 c = btn.pos + btn.size * 0.5f;

        if (btn.action == HudAction::COLOR) {
            const bool is_active = (state.active_color == btn.index);
            if (is_active) {
                append_rect_outline(cmds, btn.pos + glm::vec2(1.0f), btn.size - glm::vec2(2.0f),
                                    1.2f, {0.95f, 0.97f, 1.0f, 1.0f});
            }
            const glm::vec2 inset{7.0f};
            append_rect_fill(cmds, btn.pos + inset, btn.size - inset * 2.0f, palette_color(btn.index));
            // Light border so the black swatch stays visible on the dark bar.
            append_rect_outline(cmds, btn.pos + inset, btn.size - inset * 2.0f, 1.0f,
                                {0.78f, 0.80f, 0.85f, 0.9f});
            continue;
        }

        bool is_active = false;
        if (btn.action == HudAction::TOOL) {
            is_active = (static_cast<int>(state.active_tool) == btn.index);
        } else if (btn.action == HudAction::PIN_PASSTHROUGH) {
            is_active = (state.mode == AppMode::PASSTHROUGH);
        }

        glm::vec4 bg = is_active
            ? glm::vec4(0.24f, 0.31f, 0.44f, 0.95f)
            : glm::vec4(0.16f, 0.18f, 0.22f, 0.90f);
        append_rect_fill(cmds, btn.pos, btn.size, bg);
        if (is_active) {
            append_rect_outline(cmds, btn.pos, btn.size, 1.0f, {0.95f, 0.97f, 1.0f, 0.95f});
        }

        switch (btn.action) {
            case HudAction::TOOL: {
                switch (static_cast<ToolType>(btn.index)) {
                    case ToolType::PEN: {
                        std::vector<glm::vec2> wave;
                        for (int i = 0; i <= 12; ++i) {
                            const float t = static_cast<float>(i) / 12.0f;
                            wave.push_back({c.x - 9.0f + 18.0f * t, c.y + 5.0f * std::sin(t * 6.2832f)});
                        }
                        append_polyline(cmds, wave, 1.4f, fg);
                        break;
                    }
                    case ToolType::HIGHLIGHTER: {
                        glm::vec4 hl = current;
                        hl.a = 0.65f;
                        append_screen_line(cmds, {c.x - 8.0f, c.y + 6.0f}, {c.x + 8.0f, c.y - 6.0f}, 4.0f, hl);
                        break;
                    }
                    case ToolType::LINE:
                        append_screen_line(cmds, {c.x - 9.0f, c.y + 9.0f}, {c.x + 9.0f, c.y - 9.0f}, 1.3f, fg);
                        break;
                    case ToolType::ARROW: {
                        glm::vec2 tip{c.x + 8.0f, c.y - 8.0f};
                        append_screen_line(cmds, {c.x - 8.0f, c.y + 8.0f}, tip, 1.3f, fg);
                        append_screen_line(cmds, tip, {tip.x - 7.0f, tip.y + 1.0f}, 1.3f, fg);
                        append_screen_line(cmds, tip, {tip.x - 1.0f, tip.y + 7.0f}, 1.3f, fg);
                        break;
                    }
                    case ToolType::RECTANGLE:
                        append_rect_outline(cmds, {c.x - 8.0f, c.y - 6.0f}, {16.0f, 12.0f}, 1.3f, fg);
                        break;
                    case ToolType::ELLIPSE:
                        append_ellipse(cmds, c, {9.0f, 7.0f}, 1.3f, fg);
                        break;
                }
                break;
            }
            case HudAction::WIDTH_CYCLE: {
                float hw = 1.2f + static_cast<float>(state.width_preset) * 1.4f;
                append_screen_line(cmds, {c.x - 9.0f, c.y}, {c.x + 9.0f, c.y}, hw, current);
                break;
            }
            case HudAction::PIN_PASSTHROUGH: {
                append_rect_outline(cmds, {c.x - 5.0f, c.y - 7.0f}, {10.0f, 8.0f}, 1.2f, fg);
                append_screen_line(cmds, {c.x, c.y + 1.0f}, {c.x, c.y + 9.0f}, 1.3f, fg);
                break;
            }
            case HudAction::CLEAR_CANVAS: {
                glm::vec4 red{0.96f, 0.35f, 0.35f, 1.0f};
                append_screen_line(cmds, {c.x - 7.0f, c.y - 7.0f}, {c.x + 7.0f, c.y + 7.0f}, 1.5f, red);
                append_screen_line(cmds, {c.x - 7.0f, c.y + 7.0f}, {c.x + 7.0f, c.y - 7.0f}, 1.5f, red);
                break;
            }
            case HudAction::COLOR:
            case HudAction::NONE:
                break;
        }
    }

    return cmds;
}

} // namespace screen_ink
