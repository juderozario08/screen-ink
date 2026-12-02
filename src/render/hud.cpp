#include "render/hud.hpp"

#include <stb_easy_font.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>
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

// Shortcuts panel. stb_easy_font draws ~6px-wide, 12px-high cells; scaled up 2x.
constexpr float kTextScale = 2.0f;
constexpr float kTitleScale = 2.5f;
constexpr float kLineHeight = 12.0f * kTextScale;
constexpr float kHelpPad = 22.0f;
constexpr float kHelpColumnGap = 28.0f;
constexpr float kHelpGapAboveBar = 12.0f;
constexpr const char* kHelpTitle = "Keyboard shortcuts";
constexpr const char* kHelpFooter = "Press I, ? or Esc to close";

float text_width(const std::string& text, float scale) {
    std::string copy = text;
    return static_cast<float>(stb_easy_font_width(copy.data())) * scale;
}

// Text as filled quads, joined into one triangle strip (one draw call).
void append_text(std::vector<HudDrawCmd>& cmds,
                 const std::string& text,
                 const glm::vec2& pos,
                 float scale,
                 const glm::vec4& color) {
    struct EasyFontVertex {
        float x, y, z;
        unsigned char rgba[4];
    };
    std::string copy = text;
    std::vector<EasyFontVertex> buf(copy.size() * 70 + 16); // ~270 bytes per char
    const int quads = stb_easy_font_print(0.0f, 0.0f, copy.data(), nullptr, buf.data(),
                                          static_cast<int>(buf.size() * sizeof(EasyFontVertex)));
    HudDrawCmd cmd;
    cmd.color = color;
    cmd.half_width_px = 0.0f;
    cmd.aa_enabled = false;
    auto vtx = [&](const EasyFontVertex& v) -> StrokeVertex {
        return {pos + glm::vec2(v.x, v.y) * scale, {0.0f, 0.0f}, 0.0f};
    };
    for (int q = 0; q < quads; ++q) {
        const EasyFontVertex* v = &buf[static_cast<std::size_t>(q) * 4];
        const StrokeVertex p0 = vtx(v[0]), p1 = vtx(v[1]), p2 = vtx(v[2]), p3 = vtx(v[3]);
        if (!cmd.vertices.empty()) {
            // Degenerate triangles bridge to the next quad.
            cmd.vertices.push_back(cmd.vertices.back());
            cmd.vertices.push_back(p0);
        }
        cmd.vertices.insert(cmd.vertices.end(), {p0, p1, p3, p2});
    }
    if (!cmd.vertices.empty()) {
        cmds.push_back(std::move(cmd));
    }
}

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

// Tooltip text for a toolbar button: what it does and its key.
std::string button_label(const HudButton& b) {
    static constexpr const char* kColorNames[] = {"Black", "White", "Red",   "Orange", "Yellow",
                                                  "Green", "Cyan",  "Blue",  "Violet", "Pink"};
    switch (b.action) {
        case HudAction::TOOL:
            switch (static_cast<ToolType>(b.index)) {
                case ToolType::PEN:         return "Pen  (1)";
                case ToolType::HIGHLIGHTER: return "Highlighter  (2 / H)";
                case ToolType::LINE:        return "Line  (3 / L)";
                case ToolType::ARROW:       return "Arrow  (4 / A)";
                case ToolType::RECTANGLE:   return "Rectangle  (5 / R)";
                case ToolType::ELLIPSE:     return "Ellipse  (6 / O)";
            }
            return "";
        case HudAction::COLOR:
            if (b.index >= 0 && b.index < static_cast<int>(std::size(kColorNames))) {
                return std::string(kColorNames[b.index]) + "  ([ / ] to cycle)";
            }
            return "Colour";
        case HudAction::WIDTH_CYCLE:     return "Stroke width  (W)";
        case HudAction::PIN_PASSTHROUGH: return "Hide toolbar, keep drawings  (Esc)";
        case HudAction::CLEAR_CANVAS:    return "Clear this monitor  (Delete)";
        case HudAction::INFO:            return "Keyboard shortcuts  (I)";
        case HudAction::NONE:            break;
    }
    return "";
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
    add(HudAction::CLEAR_CANVAS, 0, kGroupGap);
    add(HudAction::INFO, 0, 0.0f);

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

int HudBar::button_at(const glm::vec2& mouse_px, const glm::vec2& viewport_size) const {
    if (!hit_test_bar(mouse_px, viewport_size)) {
        return -1;
    }
    const auto buttons = compute_buttons(viewport_size);
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        if (point_in_rect(mouse_px, buttons[i].pos, buttons[i].size)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void HudBar::append_tooltip(std::vector<HudDrawCmd>& cmds, const HudButton& button,
                            const glm::vec2& viewport_size) const {
    const std::string label = button_label(button);
    if (label.empty()) {
        return;
    }
    constexpr float kTipScale = 2.0f;
    constexpr float kTipPadX = 10.0f;
    constexpr float kTipPadY = 7.0f;
    const glm::vec2 size{text_width(label, kTipScale) + kTipPadX * 2.0f, 12.0f * kTipScale + kTipPadY * 2.0f - 6.0f};
    const glm::vec4 bar = bar_rect(viewport_size);
    glm::vec2 pos{std::floor(button.pos.x + button.size.x * 0.5f - size.x * 0.5f), bar.y - 10.0f - size.y};
    pos.x = std::clamp(pos.x, 4.0f, std::max(4.0f, viewport_size.x - size.x - 4.0f));
    append_rect_fill(cmds, pos, size, {0.05f, 0.06f, 0.08f, 0.97f});
    append_rect_outline(cmds, pos, size, 0.8f, {0.40f, 0.44f, 0.52f, 0.95f});
    append_text(cmds, label, pos + glm::vec2(kTipPadX, kTipPadY), kTipScale, {0.95f, 0.97f, 1.0f, 1.0f});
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
            case HudAction::INFO:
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

    const auto buttons = compute_buttons(viewport_size);
    const int hovered = state.is_drawing ? -1 : state.hovered_button;
    for (std::size_t bi = 0; bi < buttons.size(); ++bi) {
        const HudButton& btn = buttons[bi];
        const glm::vec2 c = btn.pos + btn.size * 0.5f;
        const bool is_hovered = static_cast<int>(bi) == hovered;

        if (btn.action == HudAction::COLOR) {
            const bool is_active = (state.active_color == btn.index);
            if (is_active || is_hovered) {
                append_rect_outline(cmds, btn.pos + glm::vec2(1.0f), btn.size - glm::vec2(2.0f), 1.2f,
                                    is_active ? glm::vec4(0.95f, 0.97f, 1.0f, 1.0f)
                                              : glm::vec4(0.55f, 0.60f, 0.68f, 0.9f));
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
        } else if (btn.action == HudAction::INFO) {
            is_active = state.show_help;
        }

        glm::vec4 bg = is_active    ? glm::vec4(0.24f, 0.31f, 0.44f, 0.95f)
                       : is_hovered ? glm::vec4(0.22f, 0.25f, 0.31f, 0.95f)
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
            case HudAction::INFO: {
                // An "i" in a circle.
                append_ellipse(cmds, c, {9.0f, 9.0f}, 1.2f, fg);
                append_rect_fill(cmds, {c.x - 1.2f, c.y - 5.5f}, {2.4f, 2.4f}, fg);
                append_screen_line(cmds, {c.x, c.y - 1.5f}, {c.x, c.y + 5.5f}, 1.2f, fg);
                break;
            }
            case HudAction::COLOR:
            case HudAction::NONE:
                break;
        }
    }

    if (state.show_help) {
        append_help_panel(cmds, viewport_size);
    } else if (hovered >= 0 && hovered < static_cast<int>(buttons.size())) {
        append_tooltip(cmds, buttons[static_cast<std::size_t>(hovered)], viewport_size);
    }
    return cmds;
}

glm::vec4 HudBar::help_rect(const glm::vec2& viewport_size) const {
    float key_w = 0.0f;
    float desc_w = 0.0f;
    for (const auto& [keys, desc] : help_lines_) {
        key_w = std::max(key_w, text_width(keys, kTextScale));
        desc_w = std::max(desc_w, text_width(desc, kTextScale));
    }
    const float content_w = std::max({key_w + kHelpColumnGap + desc_w,
                                      text_width(kHelpTitle, kTitleScale),
                                      text_width(kHelpFooter, kTextScale)});
    const float w = content_w + kHelpPad * 2.0f;
    const float h = kHelpPad * 2.0f + 12.0f * kTitleScale + 10.0f +
                    kLineHeight * static_cast<float>(help_lines_.size()) + 10.0f + kLineHeight;
    const glm::vec4 bar = bar_rect(viewport_size);
    const float x = std::floor((viewport_size.x - w) * 0.5f);
    const float y = std::max(8.0f, bar.y - kHelpGapAboveBar - h);
    return {x, y, w, h};
}

bool HudBar::hit_test_help(const glm::vec2& mouse_px, const glm::vec2& viewport_size) const {
    const glm::vec4 r = help_rect(viewport_size);
    return point_in_rect(mouse_px, {r.x, r.y}, {r.z, r.w});
}

void HudBar::append_help_panel(std::vector<HudDrawCmd>& cmds, const glm::vec2& viewport_size) const {
    const glm::vec4 r = help_rect(viewport_size);
    append_rect_fill(cmds, {r.x, r.y}, {r.z, r.w}, {0.09f, 0.10f, 0.13f, 0.99f});
    append_rect_outline(cmds, {r.x, r.y}, {r.z, r.w}, 0.8f, {0.32f, 0.35f, 0.42f, 0.90f});

    const glm::vec4 title_color{0.95f, 0.97f, 1.0f, 1.0f};
    const glm::vec4 key_color{0.55f, 0.78f, 1.0f, 1.0f};
    const glm::vec4 text_color{0.88f, 0.90f, 0.94f, 1.0f};
    const glm::vec4 dim_color{0.60f, 0.63f, 0.70f, 1.0f};

    float key_w = 0.0f;
    for (const auto& line : help_lines_) key_w = std::max(key_w, text_width(line.first, kTextScale));

    float y = r.y + kHelpPad;
    append_text(cmds, kHelpTitle, {r.x + kHelpPad, y}, kTitleScale, title_color);
    y += 12.0f * kTitleScale + 10.0f;
    for (const auto& [keys, desc] : help_lines_) {
        append_text(cmds, keys, {r.x + kHelpPad, y}, kTextScale, key_color);
        append_text(cmds, desc, {r.x + kHelpPad + key_w + kHelpColumnGap, y}, kTextScale, text_color);
        y += kLineHeight;
    }
    y += 10.0f;
    append_text(cmds, kHelpFooter, {r.x + kHelpPad, y}, kTextScale, dim_color);
}

} // namespace screen_ink
