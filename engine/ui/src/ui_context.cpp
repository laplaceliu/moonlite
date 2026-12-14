#include "moonlite/ui/ui_context.hpp"

#include <algorithm>
#include <cstdio>

namespace moonlite::ui {

void UiContext::begin_frame(float viewport_w, float viewport_h,
                            float mouse_x, float mouse_y, bool mouse_down) noexcept {
    viewport_w_ = viewport_w > 1.0f ? viewport_w : 1280.0f;
    viewport_h_ = viewport_h > 1.0f ? viewport_h : 720.0f;
    mouse_x_ = mouse_x;
    mouse_y_ = mouse_y;
    mouse_pressed_ = mouse_down && !prev_mouse_down_;
    mouse_released_ = !mouse_down && prev_mouse_down_;
    mouse_down_ = mouse_down;
    prev_mouse_down_ = mouse_down;

    if (!mouse_down_ && !mouse_released_) {
        active_id_ = 0;
    }

    in_panel_ = false;
    hovered_any_ = false;
    widget_count_ = 0;
    rects_.clear();
    texts_.clear();
}

uint64_t UiContext::next_widget_id(std::string_view label) noexcept {
    // FNV-1a 64-bit hash mixed with widget counter for stable IDs
    uint64_t h = 14695981039346656037ULL ^ static_cast<uint64_t>(widget_count_ + 1);
    for (char c : label) {
        h ^= static_cast<uint8_t>(c);
        h *= 1099511628211ULL;
    }
    return h == 0 ? 1ULL : h;
}

void UiContext::push_rect(const UiRect& rect, const float rgba[4]) noexcept {
    rects_.push_back(DrawRectCmd{rect.x, rect.y, rect.w, rect.h, rgba[0], rgba[1], rgba[2], rgba[3]});
}

void UiContext::push_text(float x, float y, float scale, std::string_view text, const float rgba[4]) noexcept {
    texts_.push_back(DrawTextCmd{x, y, scale, std::string(text), rgba[0], rgba[1], rgba[2], rgba[3]});
}

UiRect UiContext::next_item_rect(float height) noexcept {
    UiRect r{};
    r.x = panel_rect_.x + style_.padding;
    r.y = cursor_y_;
    r.w = std::max(20.0f, panel_rect_.w - style_.padding * 2.0f);
    r.h = height;
    cursor_y_ += height + style_.item_spacing;
    ++widget_count_;
    return r;
}

void UiContext::begin_panel(std::string_view title, UiAnchor anchor,
                            float offset_x, float offset_y, float width, float height) noexcept {
    float x = offset_x;
    float y = offset_y;
    switch (anchor) {
    case UiAnchor::TopRight:
        x = viewport_w_ - width - offset_x;
        break;
    case UiAnchor::BottomLeft:
        y = viewport_h_ - height - offset_y;
        break;
    case UiAnchor::BottomRight:
        x = viewport_w_ - width - offset_x;
        y = viewport_h_ - height - offset_y;
        break;
    case UiAnchor::Center:
        x = (viewport_w_ - width) * 0.5f + offset_x;
        y = (viewport_h_ - height) * 0.5f + offset_y;
        break;
    case UiAnchor::TopLeft:
    default:
        break;
    }

    panel_rect_ = UiRect{x, y, width, height};
    in_panel_ = true;
    if (panel_rect_.contains(mouse_x_, mouse_y_)) {
        hovered_any_ = true;
    }

    push_rect(panel_rect_, style_.panel_bg);
    const float header_h = 26.0f;
    push_rect(UiRect{x, y, width, header_h}, style_.panel_header);
    push_text(x + style_.padding, y + 7.0f, style_.text_scale, title, style_.text_color);
    cursor_y_ = y + header_h + style_.padding;
}

void UiContext::label(std::string_view text, float r, float g, float b, float a) noexcept {
    if (!in_panel_) return;
    const UiRect rect = next_item_rect(18.0f);
    const float color[4]{r, g, b, a};
    push_text(rect.x, rect.y + 2.0f, style_.text_scale, text, color);
}

bool UiContext::button(std::string_view text) noexcept {
    if (!in_panel_) return false;
    const uint64_t id = next_widget_id(text);
    const UiRect rect = next_item_rect(style_.item_height);
    const bool hovered = rect.contains(mouse_x_, mouse_y_);
    if (hovered) hovered_any_ = true;

    bool clicked = false;
    if (hovered && mouse_pressed_) {
        active_id_ = id;
    }
    if (active_id_ == id && mouse_released_) {
        if (hovered) clicked = true;
        active_id_ = 0;
    }

    const float* bg = style_.button_normal;
    if (active_id_ == id) {
        bg = style_.button_active;
    } else if (hovered) {
        bg = style_.button_hover;
    }
    push_rect(rect, bg);
    push_text(rect.x + 8.0f, rect.y + 6.0f, style_.text_scale, text, style_.text_color);
    return clicked;
}

bool UiContext::checkbox(std::string_view text, bool& value) noexcept {
    if (!in_panel_) return false;
    const uint64_t id = next_widget_id(text);
    const UiRect rect = next_item_rect(style_.item_height);
    const bool hovered = rect.contains(mouse_x_, mouse_y_);
    if (hovered) hovered_any_ = true;

    bool changed = false;
    if (hovered && mouse_pressed_) {
        active_id_ = id;
    }
    if (active_id_ == id && mouse_released_) {
        if (hovered) {
            value = !value;
            changed = true;
        }
        active_id_ = 0;
    }

    const UiRect box{rect.x, rect.y + 4.0f, 18.0f, 18.0f};
    push_rect(box, hovered ? style_.button_hover : style_.button_normal);
    if (value) {
        push_rect(UiRect{box.x + 3.0f, box.y + 3.0f, box.w - 6.0f, box.h - 6.0f}, style_.accent);
    }
    push_text(rect.x + 26.0f, rect.y + 6.0f, style_.text_scale, text, style_.text_color);
    return changed;
}

bool UiContext::slider(std::string_view text, float& value, float min_v, float max_v) noexcept {
    if (!in_panel_) return false;
    const uint64_t id = next_widget_id(text);
    const UiRect rect = next_item_rect(style_.item_height + 6.0f);
    const UiRect track{rect.x, rect.y + 14.0f, rect.w, 12.0f};
    const bool hovered = rect.contains(mouse_x_, mouse_y_);
    if (hovered) hovered_any_ = true;

    bool changed = false;
    if (hovered && mouse_pressed_) {
        active_id_ = id;
    }
    if (active_id_ == id && mouse_down_) {
        const float denom = std::max(1.0f, track.w);
        const float t = std::clamp((mouse_x_ - track.x) / denom, 0.0f, 1.0f);
        const float next_val = min_v + t * (max_v - min_v);
        if (next_val != value) {
            value = next_val;
            changed = true;
        }
    } else if (active_id_ == id && mouse_released_) {
        active_id_ = 0;
    }

    const float span = max_v - min_v;
    const float frac = span > 1e-6f ? std::clamp((value - min_v) / span, 0.0f, 1.0f) : 0.0f;
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%.*s: %.2f", static_cast<int>(std::min<size_t>(60, text.size())), text.data(), value);
    push_text(rect.x, rect.y, style_.text_scale * 0.9f, buf, style_.text_color);
    push_rect(track, style_.button_normal);
    push_rect(UiRect{track.x, track.y, track.w * frac, track.h}, style_.accent);
    return changed;
}

void UiContext::progress_bar(std::string_view text, float fraction, float r, float g, float b) noexcept {
    if (!in_panel_) return;
    const UiRect rect = next_item_rect(22.0f);
    const float clamped = std::clamp(fraction, 0.0f, 1.0f);
    push_rect(rect, style_.button_normal);
    const float fill_color[4]{r, g, b, 0.95f};
    push_rect(UiRect{rect.x + 2.0f, rect.y + 2.0f, (rect.w - 4.0f) * clamped, rect.h - 4.0f}, fill_color);
    if (!text.empty()) {
        push_text(rect.x + 6.0f, rect.y + 4.0f, style_.text_scale * 0.9f, text, style_.text_color);
    }
}

void UiContext::end_panel() noexcept {
    in_panel_ = false;
}

void UiContext::flush(render::ForwardPlusRenderer& renderer) noexcept {
    for (const auto& r : rects_) {
        renderer.queue_ui_rect(r.x, r.y, r.w, r.h, r.r, r.g, r.b, r.a);
    }
    for (const auto& t : texts_) {
        renderer.queue_ui_text(t.x, t.y, t.scale, t.text, t.r, t.g, t.b, t.a);
    }
}

} // namespace moonlite::ui
