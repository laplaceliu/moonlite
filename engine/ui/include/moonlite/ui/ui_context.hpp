#pragma once

#include "moonlite/render/font_atlas.hpp"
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
    bool intersects(const UiRect& o) const noexcept {
        return x < o.x + o.w && x + w > o.x && y < o.y + o.h && y + h > o.y;
    }
};

enum class UiFlexDirection : uint8_t {
    Row = 0,
    Column = 1,
};

enum class UiAlign : uint8_t {
    Start = 0,
    Center = 1,
    End = 2,
    Stretch = 3,
};

enum class UiJustify : uint8_t {
    Start = 0,
    Center = 1,
    End = 2,
    SpaceBetween = 3,
};

struct UiFlexStyle {
    UiFlexDirection direction{UiFlexDirection::Row};
    UiAlign align{UiAlign::Stretch};
    UiJustify justify{UiJustify::Start};
    float gap{6.0f};
};

// Per-frame keyboard / text / touch-free input forwarded into immediate-mode UI widgets.
struct UiFrameInput {
    std::string text;       // UTF-8 characters typed this frame
    bool backspace{false};
    bool submit{false};     // Enter
    float scroll_delta{0.0f}; // wheel / touch scroll delta in pixels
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
                     float mouse_x, float mouse_y, bool mouse_down,
                     UiFrameInput input = {}) noexcept;

    void begin_panel(std::string_view title, UiAnchor anchor,
                     float offset_x, float offset_y, float width, float height) noexcept;

    void label(std::string_view text,
               float r = 0.92f, float g = 0.96f, float b = 1.0f, float a = 1.0f) noexcept;

    bool button(std::string_view text) noexcept;
    bool checkbox(std::string_view text, bool& value) noexcept;
    bool slider(std::string_view text, float& value, float min_v, float max_v) noexcept;
    void progress_bar(std::string_view text, float fraction,
                      float r = 0.18f, float g = 0.82f, float b = 0.96f) noexcept;
    // Declarative UTF-8 text input box with editor-style caret and backspace handling.
    bool text_input(std::string_view label, std::string& value) noexcept;

    // Flexbox container (row/column, gap, alignment/justify, equal flexible children).
    void begin_flex(std::string_view id, const UiFlexStyle& flex, uint32_t child_count,
                    float height = 0.0f) noexcept;
    void end_flex() noexcept;

    // Scroll container inside the active panel; clips children and clamps scroll_y.
    void begin_scroll(std::string_view id, float height, float& scroll_y) noexcept;
    void end_scroll() noexcept;

    void end_panel() noexcept;

    void flush(render::ForwardPlusRenderer& renderer) noexcept;

    // Optional TTF atlas used for dynamic CJK glyph fallback while shaping UI text.
    void set_font_atlas(render::FontAtlas* atlas) noexcept { font_atlas_ = atlas; }
    const render::FontAtlas* font_atlas() const noexcept { return font_atlas_; }

    UiStyle& style() noexcept { return style_; }
    const UiStyle& style() const noexcept { return style_; }
    bool wants_mouse_capture() const noexcept { return hovered_any_ || active_id_ != 0; }
    size_t widget_count() const noexcept { return widget_count_; }
    bool text_input_active() const noexcept { return active_text_id_ != 0; }
    uint64_t last_frame_rect_count() const noexcept { return rects_.size(); }
    size_t last_frame_text_count() const noexcept { return texts_.size(); }
    const UiRect& last_item_rect() const noexcept { return last_item_rect_; }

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
    struct FlexState {
        UiRect container{};
        UiFlexDirection direction{UiFlexDirection::Row};
        UiAlign align{UiAlign::Stretch};
        UiJustify justify{UiJustify::Start};
        float gap{6.0f};
        uint32_t child_count{0};
        uint32_t child_index{0};
        float cursor_x{0.0f};
        float cursor_y{0.0f};
    };
    struct ScrollState {
        UiRect viewport{};
        float scroll_y{0.0f};
        float restore_cursor_y{0.0f};
        float* scroll_ref{nullptr};
    };

    uint64_t next_widget_id(std::string_view label) noexcept;
    UiRect next_item_rect(float height) noexcept;
    void push_rect(const UiRect& rect, const float rgba[4]) noexcept;
    void push_text(float x, float y, float scale, std::string_view text, const float rgba[4]) noexcept;
    bool current_clip_intersects(const UiRect& rect) const noexcept;

    UiStyle style_{};
    float viewport_w_{1280.0f};
    float viewport_h_{720.0f};
    float mouse_x_{0.0f};
    float mouse_y_{0.0f};
    bool mouse_down_{false};
    bool prev_mouse_down_{false};
    bool mouse_pressed_{false};
    bool mouse_released_{false};
    UiFrameInput frame_input_{};

    bool in_panel_{false};
    UiRect panel_rect_{};
    UiRect last_item_rect_{};
    float cursor_y_{0.0f};
    uint64_t active_id_{0};
    uint64_t active_text_id_{0};
    bool hovered_any_{false};
    size_t widget_count_{0};

    std::vector<FlexState> flex_stack_;
    std::vector<ScrollState> scroll_stack_;
    render::FontAtlas* font_atlas_{nullptr};

    std::vector<DrawRectCmd> rects_;
    std::vector<DrawTextCmd> texts_;
};

} // namespace moonlite::ui
