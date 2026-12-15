#include "moonlite/ui/ui_context.hpp"

#include <algorithm>
#include <cstdio>

namespace moonlite::ui {

void UiContext::begin_frame(float viewport_w, float viewport_h,
                            float mouse_x, float mouse_y, bool mouse_down,
                            UiFrameInput input) noexcept {
    viewport_w_ = viewport_w > 1.0f ? viewport_w : 1280.0f;
    viewport_h_ = viewport_h > 1.0f ? viewport_h : 720.0f;
    mouse_x_ = mouse_x;
    mouse_y_ = mouse_y;
    mouse_pressed_ = mouse_down && !prev_mouse_down_;
    mouse_released_ = !mouse_down && prev_mouse_down_;
    mouse_down_ = mouse_down;
    prev_mouse_down_ = mouse_down;
    frame_input_ = std::move(input);

    if (!mouse_down_ && !mouse_released_) {
        active_id_ = 0;
    }

    in_panel_ = false;
    hovered_any_ = false;
    widget_count_ = 0;
    flex_stack_.clear();
    scroll_stack_.clear();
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

bool UiContext::current_clip_intersects(const UiRect& rect) const noexcept {
    if (scroll_stack_.empty()) return true;
    const UiRect& viewport = scroll_stack_.back().viewport;
    return rect.intersects(viewport);
}

void UiContext::push_rect(const UiRect& rect, const float rgba[4]) noexcept {
    UiRect clipped = rect;
    if (!scroll_stack_.empty()) {
        const UiRect& viewport = scroll_stack_.back().viewport;
        const float x0 = std::max(clipped.x, viewport.x);
        const float y0 = std::max(clipped.y, viewport.y);
        const float x1 = std::min(clipped.x + clipped.w, viewport.x + viewport.w);
        const float y1 = std::min(clipped.y + clipped.h, viewport.y + viewport.h);
        if (x1 <= x0 || y1 <= y0) return;
        clipped = UiRect{x0, y0, x1 - x0, y1 - y0};
    }
    rects_.push_back(DrawRectCmd{clipped.x, clipped.y, clipped.w, clipped.h, rgba[0], rgba[1], rgba[2], rgba[3]});
}

void UiContext::push_text(float x, float y, float scale, std::string_view text, const float rgba[4]) noexcept {
    if (font_atlas_) (void)font_atlas_->ensure_glyphs(text);
    const UiRect approx{x, y, std::max(4.0f, static_cast<float>(text.size()) * 8.0f * scale), 12.0f * scale};
    if (!current_clip_intersects(approx)) return;
    texts_.push_back(DrawTextCmd{x, y, scale, std::string(text), rgba[0], rgba[1], rgba[2], rgba[3]});
}

UiRect UiContext::next_item_rect(float height) noexcept {
    if (!flex_stack_.empty()) {
        FlexState& fl = flex_stack_.back();
        const uint32_t count = std::max(1u, fl.child_count);
        const uint32_t idx = std::min(fl.child_index, count - 1u);
        ++fl.child_index;
        UiRect r{};
        if (fl.direction == UiFlexDirection::Row) {
            const float total_gap = fl.gap * static_cast<float>(count > 1 ? count - 1 : 0);
            const float child_w = std::max(20.0f, (fl.container.w - total_gap) / static_cast<float>(count));
            float gap = fl.gap;
            float start_x = fl.container.x;
            const float used = child_w * count + total_gap;
            const float free_space = std::max(0.0f, fl.container.w - used);
            if (fl.justify == UiJustify::Center) start_x += free_space * 0.5f;
            else if (fl.justify == UiJustify::End) start_x += free_space;
            else if (fl.justify == UiJustify::SpaceBetween && count > 1) gap += free_space / static_cast<float>(count - 1);
            r.x = start_x + static_cast<float>(idx) * (child_w + gap);
            r.w = child_w;
            r.h = height;
            r.y = fl.container.y;
            if (fl.align == UiAlign::Center) r.y += (fl.container.h - height) * 0.5f;
            else if (fl.align == UiAlign::End) r.y += fl.container.h - height;
            else if (fl.align == UiAlign::Stretch) r.h = std::max(height, fl.container.h);
        } else {
            const float child_h = height > 0.0f ? height : style_.item_height;
            const float total_gap = fl.gap * static_cast<float>(count > 1 ? count - 1 : 0);
            const float used = child_h * count + total_gap;
            const float free_space = std::max(0.0f, fl.container.h - used);
            float gap = fl.gap;
            float start_y = fl.container.y;
            if (fl.justify == UiJustify::Center) start_y += free_space * 0.5f;
            else if (fl.justify == UiJustify::End) start_y += free_space;
            else if (fl.justify == UiJustify::SpaceBetween && count > 1) gap += free_space / static_cast<float>(count - 1);
            r.x = fl.container.x;
            r.w = fl.container.w;
            r.y = start_y + static_cast<float>(idx) * (child_h + gap);
            r.h = child_h;
            if (fl.align == UiAlign::Center) r.w = std::max(20.0f, fl.container.w * 0.75f), r.x += (fl.container.w - r.w) * 0.5f;
        }
        ++widget_count_;
        last_item_rect_ = r;
        return r;
    }

    UiRect r{};
    r.x = panel_rect_.x + style_.padding;
    r.y = cursor_y_;
    r.w = std::max(20.0f, panel_rect_.w - style_.padding * 2.0f);
    r.h = height;
    cursor_y_ += height + style_.item_spacing;
    ++widget_count_;
    last_item_rect_ = r;
    return r;
}

void UiContext::begin_flex(std::string_view /*id*/, const UiFlexStyle& flex, uint32_t child_count,
                           float height) noexcept {
    if (!in_panel_) return;
    const float flex_h = height > 0.0f ? height
                                       : (flex.direction == UiFlexDirection::Row
                                              ? style_.item_height + 6.0f
                                              : std::max(1u, child_count) * (style_.item_height + flex.gap));
    const UiRect container = next_item_rect(flex_h);
    FlexState st{};
    st.container = container;
    st.direction = flex.direction;
    st.align = flex.align;
    st.justify = flex.justify;
    st.gap = flex.gap;
    st.child_count = std::max(1u, child_count);
    flex_stack_.push_back(st);
}

void UiContext::end_flex() noexcept {
    if (!flex_stack_.empty()) flex_stack_.pop_back();
}

void UiContext::begin_scroll(std::string_view /*id*/, float height, float& scroll_y) noexcept {
    if (!in_panel_) return;
    const UiRect viewport = next_item_rect(height);
    scroll_y = std::max(0.0f, scroll_y);
    if (viewport.contains(mouse_x_, mouse_y_)) {
        hovered_any_ = true;
        scroll_y = std::max(0.0f, scroll_y + frame_input_.scroll_delta);
    }
    ScrollState st{};
    st.viewport = viewport;
    st.scroll_y = scroll_y;
    st.restore_cursor_y = cursor_y_;
    st.scroll_ref = &scroll_y;
    scroll_stack_.push_back(st);
    cursor_y_ = viewport.y - scroll_y;
}

void UiContext::end_scroll() noexcept {
    if (scroll_stack_.empty()) return;
    ScrollState st = scroll_stack_.back();
    scroll_stack_.pop_back();
    const float content_bottom = cursor_y_ - style_.item_spacing;
    const float content_top = st.viewport.y - st.scroll_y;
    const float content_height = std::max(0.0f, content_bottom - content_top);
    const float max_scroll = std::max(0.0f, content_height - st.viewport.h);
    if (st.scroll_ref) *st.scroll_ref = std::clamp(st.scroll_y, 0.0f, max_scroll);
    cursor_y_ = st.restore_cursor_y;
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

bool UiContext::text_input(std::string_view label, std::string& value) noexcept {
    if (!in_panel_) return false;
    const uint64_t id = next_widget_id(label);
    const UiRect rect = next_item_rect(style_.item_height + 6.0f);
    const bool hovered = rect.contains(mouse_x_, mouse_y_);
    if (hovered) hovered_any_ = true;

    bool changed = false;
    if (mouse_pressed_) {
        if (hovered) {
            active_text_id_ = id;
            active_id_ = id;
        } else if (active_text_id_ == id) {
            active_text_id_ = 0;
        }
    }
    if (active_text_id_ == id) {
        if (!frame_input_.text.empty()) {
            value += frame_input_.text;
            if (font_atlas_) (void)font_atlas_->ensure_glyphs(frame_input_.text);
            changed = true;
        }
        if (frame_input_.backspace && !value.empty()) {
            size_t cut = value.size() - 1;
            while (cut > 0 && (static_cast<unsigned char>(value[cut]) & 0xC0u) == 0x80u) --cut;
            value.resize(cut);
            changed = true;
        }
        if (frame_input_.submit) {
            active_text_id_ = 0;
            active_id_ = 0;
        }
    }

    const float bg_color[4]{0.03f, 0.05f, 0.09f, 0.96f};
    push_rect(rect, bg_color);
    push_rect(UiRect{rect.x, rect.y + rect.h - 2.0f, rect.w, 2.0f},
              active_text_id_ == id ? style_.accent : style_.button_normal);
    std::string display;
    display.reserve(label.size() + value.size() + 4);
    display.append(label);
    display.append(": ");
    display.append(value);
    if (active_text_id_ == id) display.push_back('|');
    push_text(rect.x + 6.0f, rect.y + 5.0f, style_.text_scale * 0.9f, display, style_.text_color);
    return changed;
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
