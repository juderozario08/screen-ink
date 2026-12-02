#pragma once

#include "app_state.hpp"
#include "core/geometry.hpp"

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <string>
#include <utility>
#include <vector>

namespace screen_ink {

enum class HudAction {
    NONE,
    TOOL,            // HudButton::index is the ToolType
    COLOR,           // HudButton::index is the palette index
    WIDTH_CYCLE,
    PIN_PASSTHROUGH,
    CLEAR_CANVAS,
    INFO             // shows / hides the keyboard shortcuts panel
};

struct HudButton {
    HudAction action = HudAction::NONE;
    int index = 0;
    glm::vec2 pos{0.0f};
    glm::vec2 size{0.0f};
};

struct HudClick {
    HudAction action = HudAction::NONE;
    int index = 0;
};

struct HudDrawCmd {
    std::vector<StrokeVertex> vertices;
    glm::vec4 color{1.0f};
    float half_width_px = 1.0f;
    bool aa_enabled = false;
};

class HudBar {
public:
    // Rows of the shortcuts panel: {keys, what they do}.
    void set_help_lines(std::vector<std::pair<std::string, std::string>> lines) {
        help_lines_ = std::move(lines);
    }
    // The shortcuts panel's rect {x, y, w, h} (it sits above the bar).
    glm::vec4 help_rect(const glm::vec2& viewport_size) const;
    bool hit_test_help(const glm::vec2& mouse_px, const glm::vec2& viewport_size) const;

    std::vector<HudButton> compute_buttons(const glm::vec2& viewport_size) const;
    glm::vec4 bar_rect(const glm::vec2& viewport_size) const;

    bool hit_test_bar(const glm::vec2& mouse_px, const glm::vec2& viewport_size) const;
    // Index (into compute_buttons) of the button under the mouse, or -1.
    int button_at(const glm::vec2& mouse_px, const glm::vec2& viewport_size) const;

    // Applies tool/colour/width changes to `state`; returns what was clicked so the
    // caller can handle actions that affect the app or canvas (pin, clear).
    HudClick handle_click(const glm::vec2& mouse_px,
                          const glm::vec2& viewport_size,
                          AppState& state) const;

    std::vector<HudDrawCmd> build_draw_list(const AppState& state,
                                            const glm::vec2& viewport_size) const;

private:
    void append_tooltip(std::vector<HudDrawCmd>& cmds, const HudButton& button,
                        const glm::vec2& viewport_size) const;
    void append_help_panel(std::vector<HudDrawCmd>& cmds, const glm::vec2& viewport_size) const;

    std::vector<std::pair<std::string, std::string>> help_lines_;
};

} // namespace screen_ink
