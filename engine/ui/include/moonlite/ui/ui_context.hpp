#pragma once

#include "moonlite/render/forward_plus.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::ui {

enum class UiAnchor : uint8_t {
    TopLeft = 0,
    TopRight = 1,
    BottomLeft = 2,
    BottomRight = 3,
    Center = 4,
};

struct UiRect {
    float x{0.0f};
    float y{0.0f};
    float w{0.0f};
    float h{0.0f};

    bool contains(float px, float py) const noexcept {
        return px >= x && px <= (x + w) && py >= y && py <= (y + h);
    }
};

struct UiStyle {
    float padding{10.0f};
    float item_spacing{6.0f};
    float item_height{26.0f};
    float text_scale{1.5f};

    float panel_bg[4]{0.05f, 0.08f, 0.14f, 0.86f};
    float panel_header[4]{0.10f, 0.22f, 0.36f, 0.94f};
    float button_normal[4]{0.14f, 0.24f, 0.38f, 0.92f};
    float button_hover[4]{0.22f, 0.38f, 0.58f, 0.96f};
    float button_active[4]{0.10f, 0.60f, 0.85f, 1.00f};
    float accent[4]{0.18f, 0.82f, 0.96f, 1.00f};
    float text_color[4]{0.92f, 0.96f, 1.00f, 1.00f};
};

// Immediate-mode / Anchor-based Interactive UI Context with real mouse hit-testing
// (Panel, Label, Button, Checkbox, Slider, ProgressBar) that flushes directly
// into ForwardPlusRenderer's 2D UI overlay pass.
class UiContext {
public:
    UiContext() noexcept = default;

    void begin_frame(float viewport_w, float viewport_h,
                     float mouse_x, float mouse_y, bool mouse_down) noexcept;

    void begin_panel(std::string_view title, UiAnchor anchor,
                     float offset_x, float offset_y, float width, float height) noexcept;

    void label(std::string_view text,
               float r = 0.92f, float g = 0.96f, float b = 1.0f, float a = 1.0f) noexcept;

    bool button(std::string_view text) noexcept;
    bool checkbox(std::string_view text, bool& value) noexcept;
    bool slider(std::string_view text, float& value, float min_v, float max_v) noexcept;
    void progress_bar(std::string_view text, float fraction,
                      float r = 0.18f, float g = 0.82f, float b = 0.96f) noexcept;

    void end_panel() noexcept;

    void flush(render::ForwardPlusRenderer& renderer) noexcept;

    UiStyle& style() noexcept { return style_; }
    const UiStyle& style() const noexcept { return style_; }
    bool wants_mouse_capture() const noexcept { return hovered_any_ || active_id_ != 0; }
    size_t widget_count() const noexcept { return widget_count_; }

private:
    struct DrawRectCmd {
        float x, y, w, h;
        float r, g, b, a;
    };
    struct DrawTextCmd {
        float x, y, scale;
        std::string text;
        float r, g, b, a;
    };

    uint64_t next_widget_id(std::string_view label) noexcept;
    UiRect next_item_rect(float height) noexcept;
    void push_rect(const UiRect& rect, const float rgba[4]) noexcept;
    void push_text(float x, float y, float scale, std::string_view text, const float rgba[4]) noexcept;

    UiStyle style_{};
    float viewport_w_{1280.0f};
    float viewport_h_{720.0f};
    float mouse_x_{0.0f};
    float mouse_y_{0.0f};
    bool mouse_down_{false};
    bool prev_mouse_down_{false};
    bool mouse_pressed_{false};
    bool mouse_released_{false};

    bool in_panel_{false};
    UiRect panel_rect_{};
    float cursor_y_{0.0f};
    uint64_t active_id_{0};
    bool hovered_any_{false};
    size_t widget_count_{0};

    std::vector<DrawRectCmd> rects_;
    std::vector<DrawTextCmd> texts_;
};

} // namespace moonlite::ui
