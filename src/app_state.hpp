#pragma once

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include <array>
#include <cstddef>

namespace screen_ink {

enum class AppMode {
    HIDDEN,
    OVERLAY_DRAW,
    PASSTHROUGH,
    ZOOM_INSPECT
};

enum class ToolType {
    PEN,
    HIGHLIGHTER,
    LINE,
    ARROW,
    RECTANGLE,
    ELLIPSE
};

inline constexpr std::array<ToolType, 6> kAllTools{
    ToolType::PEN, ToolType::HIGHLIGHTER, ToolType::LINE,
    ToolType::ARROW, ToolType::RECTANGLE, ToolType::ELLIPSE,
};

// Tools defined by a drag from a start point to an end point (not freehand).
inline bool is_shape_tool(ToolType tool) {
    return tool == ToolType::LINE || tool == ToolType::ARROW ||
           tool == ToolType::RECTANGLE || tool == ToolType::ELLIPSE;
}

// Excalidraw-style stroke palette (open-color shades), as linear 0-1 RGB.
constexpr glm::vec4 rgb_hex(unsigned hex) {
    return {static_cast<float>((hex >> 16) & 0xFF) / 255.0f,
            static_cast<float>((hex >> 8) & 0xFF) / 255.0f,
            static_cast<float>(hex & 0xFF) / 255.0f,
            1.0f};
}

inline constexpr std::array<glm::vec4, 10> kPalette{
    rgb_hex(0x1E1E1E), // black
    rgb_hex(0xF8F9FA), // white
    rgb_hex(0xE03131), // red
    rgb_hex(0xE8590C), // orange
    rgb_hex(0xFAB005), // yellow
    rgb_hex(0x2F9E44), // green
    rgb_hex(0x0C8599), // cyan
    rgb_hex(0x1971C2), // blue
    rgb_hex(0x6741D9), // violet
    rgb_hex(0xC2255C), // pink
};
inline constexpr int kDefaultColor = 2; // red

inline glm::vec4 palette_color(int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= kPalette.size()) {
        index = kDefaultColor;
    }
    return kPalette[static_cast<std::size_t>(index)];
}

inline glm::vec4 tool_color_rgba(int color_index, ToolType tool) {
    glm::vec4 c = palette_color(color_index);
    c.a = (tool == ToolType::HIGHLIGHTER) ? 0.35f : 1.0f;
    return c;
}

inline constexpr int kWidthPresetCount = 3;

inline float width_preset_norm(int preset_index, ToolType tool) {
    float base = 0.0026f;
    switch (preset_index) {
        case 0: base = 0.0014f; break;
        case 1: base = 0.0026f; break;
        case 2: base = 0.0046f; break;
        default: break;
    }
    if (tool == ToolType::HIGHLIGHTER) {
        base *= 2.8f;
    }
    return base;
}

struct AppState {
    AppMode mode = AppMode::HIDDEN;
    ToolType active_tool = ToolType::PEN;
    int active_color = kDefaultColor;
    int width_preset = 1;

    bool running = true;
    bool show_help = false; // keyboard shortcuts panel (info button / I / ?)
    bool is_drawing = false;
    bool is_panning = false;
    int hovered_button = -1; // toolbar button under the mouse (its tooltip shows), or -1

    glm::vec2 mouse_px{0.0f, 0.0f};
    glm::vec2 last_pan_px{0.0f, 0.0f};
};

} // namespace screen_ink
