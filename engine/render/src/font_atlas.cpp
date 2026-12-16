#include "moonlite/render/font_atlas.hpp"

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace moonlite::render {

namespace {

size_t decode_utf8(std::string_view text, size_t pos, uint32_t& out_cp) noexcept {
    if (pos >= text.size()) {
        out_cp = 0;
        return 0;
    }
    const unsigned char c0 = static_cast<unsigned char>(text[pos]);
    if (c0 < 0x80u) {
        out_cp = c0;
        return 1;
    }
    if ((c0 & 0xE0u) == 0xC0u && pos + 1 < text.size()) {
        out_cp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(text[pos + 1]) & 0x3Fu);
        return 2;
    }
    if ((c0 & 0xF0u) == 0xE0u && pos + 2 < text.size()) {
        out_cp = ((c0 & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(text[pos + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[pos + 2]) & 0x3Fu);
        return 3;
    }
    if ((c0 & 0xF8u) == 0xF0u && pos + 3 < text.size()) {
        out_cp = ((c0 & 0x07u) << 18) |
                 ((static_cast<unsigned char>(text[pos + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(text[pos + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[pos + 3]) & 0x3Fu);
        return 4;
    }
    out_cp = c0; // invalid byte: treat as Latin-1 fallback
    return 1;
}

} // namespace

// Rasterizes one codepoint into the atlas shelf allocator. Kept as a private method so it can
// access the shelf cursor fields directly.
bool FontAtlas::rasterize_glyph(uint32_t codepoint, GlyphMetrics& out) noexcept {
    if (!is_truetype_ || ttf_data_.empty()) return false;
    const auto* raw = reinterpret_cast<const unsigned char*>(ttf_data_.data());
    stbtt_fontinfo info{};
    if (!stbtt_InitFont(&info, raw, stbtt_GetFontOffsetForIndex(raw, 0))) return false;
    if (stbtt_FindGlyphIndex(&info, static_cast<int>(codepoint)) == 0) return false;

    const float scale = stbtt_ScaleForPixelHeight(&info, pixel_height_);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&info, static_cast<int>(codepoint), &adv, &lsb);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetCodepointBitmapBox(&info, static_cast<int>(codepoint), scale, scale, &x0, &y0, &x1, &y1);
    const uint32_t gw = static_cast<uint32_t>(std::max(0, x1 - x0));
    const uint32_t gh = static_cast<uint32_t>(std::max(0, y1 - y0));

    out = GlyphMetrics{};
    out.codepoint = codepoint;
    out.width = static_cast<float>(gw);
    out.height = static_cast<float>(gh);
    out.x_offset = static_cast<float>(x0);
    out.y_offset = static_cast<float>(y0);
    out.advance = adv > 0 ? static_cast<float>(adv) * scale : pixel_height_ * 0.55f;
    (void)lsb;

    if (gw > 0 && gh > 0) {
        if (shelf_x_ + gw + 1u > width_) {
            shelf_x_ = 1u;
            shelf_y_ += shelf_h_ + 1u;
            shelf_h_ = 0u;
        }
        if (shelf_y_ + gh + 1u > height_) return false;
        const uint32_t sx = shelf_x_;
        const uint32_t sy = shelf_y_;
        shelf_x_ += gw + 1u;
        shelf_h_ = std::max(shelf_h_, gh);

        std::vector<unsigned char> alpha(static_cast<size_t>(gw) * gh, 0);
        stbtt_MakeCodepointBitmap(&info, alpha.data(), static_cast<int>(gw), static_cast<int>(gh),
                                  static_cast<int>(gw), scale, scale, static_cast<int>(codepoint));
        for (uint32_t y = 0; y < gh; ++y) {
            for (uint32_t x = 0; x < gw; ++x) {
                const size_t dst = (static_cast<size_t>(sy + y) * width_ + (sx + x)) * 4u;
                rgba8_[dst + 0] = 255u;
                rgba8_[dst + 1] = 255u;
                rgba8_[dst + 2] = 255u;
                rgba8_[dst + 3] = alpha[static_cast<size_t>(y) * gw + x];
            }
        }
        const float inv_w = 1.0f / static_cast<float>(width_);
        const float inv_h = 1.0f / static_cast<float>(height_);
        out.u0 = static_cast<float>(sx) * inv_w;
        out.v0 = static_cast<float>(sy) * inv_h;
        out.u1 = static_cast<float>(sx + gw) * inv_w;
        out.v1 = static_cast<float>(sy + gh) * inv_h;
    }
    return true;
}

Result<FontAtlas> FontAtlas::load_ttf(std::span<const std::byte> ttf_bytes,
                                      float pixel_height,
                                      uint32_t atlas_w,
                                      uint32_t atlas_h) noexcept {
    if (ttf_bytes.size() < 16) {
        return make_error(ErrorCode::InvalidFormat, "TTF buffer too small");
    }
    const auto* raw = reinterpret_cast<const unsigned char*>(ttf_bytes.data());
    stbtt_fontinfo info{};
    if (!stbtt_InitFont(&info, raw, stbtt_GetFontOffsetForIndex(raw, 0))) {
        return make_error(ErrorCode::InvalidFormat, "stb_truetype failed to parse font header");
    }

    FontAtlas atlas{};
    atlas.width_ = std::max<uint32_t>(128, atlas_w);
    atlas.height_ = std::max<uint32_t>(128, atlas_h);
    atlas.pixel_height_ = std::max(8.0f, pixel_height);
    atlas.is_truetype_ = true;
    atlas.ttf_data_.assign(ttf_bytes.begin(), ttf_bytes.end());
    atlas.rgba8_.assign(static_cast<size_t>(atlas.width_) * atlas.height_ * 4u, 0u);
    for (size_t i = 0; i < static_cast<size_t>(atlas.width_) * atlas.height_; ++i) {
        atlas.rgba8_[i * 4 + 0] = 255u;
        atlas.rgba8_[i * 4 + 1] = 255u;
        atlas.rgba8_[i * 4 + 2] = 255u;
        atlas.rgba8_[i * 4 + 3] = 0u;
    }

    int ascent = 0, descent = 0, line_gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &line_gap);
    const float scale = stbtt_ScaleForPixelHeight(&info, atlas.pixel_height_);
    atlas.line_height_ = std::max(atlas.pixel_height_, static_cast<float>(ascent - descent + line_gap) * scale);
    atlas.ascent_ = static_cast<float>(ascent) * scale;

    for (uint32_t i = 0; i < kAsciiCount; ++i) {
        const uint32_t cp = kFirstAscii + i;
        GlyphMetrics gm{};
        if (!atlas.rasterize_glyph(cp, gm)) {
            // Missing ASCII glyph: keep a blank advance so text layout still progresses.
            gm = GlyphMetrics{};
            gm.codepoint = cp;
            gm.advance = atlas.pixel_height_ * 0.5f;
        } else {
            gm.codepoint = cp;
        }
        atlas.glyphs_[i] = gm;
    }
    return atlas;
}

FontAtlas FontAtlas::make_builtin_bitmap(float pixel_height) noexcept {
    FontAtlas atlas{};
    const float px_h = std::max(8.0f, pixel_height);
    constexpr uint32_t kCols = 16;
    constexpr uint32_t kRows = 6;
    constexpr uint32_t kCell = 8;
    atlas.width_ = kCols * kCell;
    atlas.height_ = kRows * kCell;
    atlas.pixel_height_ = px_h;
    atlas.line_height_ = px_h * 1.2f;
    atlas.ascent_ = px_h * 0.85f;
    atlas.is_truetype_ = false;
    atlas.rgba8_.assign(static_cast<size_t>(atlas.width_) * atlas.height_ * 4u, 255u);

    const float inv_w = 1.0f / static_cast<float>(atlas.width_);
    const float inv_h = 1.0f / static_cast<float>(atlas.height_);
    for (uint32_t i = 0; i < kAsciiCount; ++i) {
        const uint32_t col = i % kCols;
        const uint32_t row = i / kCols;
        GlyphMetrics gm{};
        gm.codepoint = kFirstAscii + i;
        gm.u0 = static_cast<float>(col * kCell) * inv_w;
        gm.v0 = static_cast<float>(row * kCell) * inv_h;
        gm.u1 = static_cast<float>((col + 1) * kCell) * inv_w;
        gm.v1 = static_cast<float>((row + 1) * kCell) * inv_h;
        gm.width = px_h * 0.6f;
        gm.height = px_h;
        gm.advance = px_h * 0.65f;
        atlas.glyphs_[i] = gm;
    }
    return atlas;
}

const GlyphMetrics* FontAtlas::glyph(uint32_t codepoint) const noexcept {
    if (const auto it = dynamic_glyphs_.find(codepoint); it != dynamic_glyphs_.end()) {
        return &it->second;
    }
    if (codepoint < kFirstAscii || codepoint >= kFirstAscii + kAsciiCount) {
        return &glyphs_[0];
    }
    return &glyphs_[codepoint - kFirstAscii];
}

const GlyphMetrics* FontAtlas::ensure_glyph(uint32_t codepoint) noexcept {
    if (codepoint >= kFirstAscii && codepoint < kFirstAscii + kAsciiCount) {
        return &glyphs_[codepoint - kFirstAscii];
    }
    if (const auto it = dynamic_glyphs_.find(codepoint); it != dynamic_glyphs_.end()) {
        return &it->second;
    }
    GlyphMetrics gm{};
    if (!rasterize_glyph(codepoint, gm)) return nullptr;
    gm.codepoint = codepoint;
    const auto [it, inserted] = dynamic_glyphs_.emplace(codepoint, gm);
    (void)inserted;
    return &it->second;
}

bool FontAtlas::ensure_glyphs(std::string_view utf8_text) noexcept {
    if (!is_truetype_) return false;
    bool all_ok = true;
    size_t pos = 0;
    while (pos < utf8_text.size()) {
        uint32_t cp = 0;
        const size_t n = decode_utf8(utf8_text, pos, cp);
        if (n == 0) break;
        pos += n;
        if (cp == '\n' || cp == '\r' || cp == '\t') continue;
        if (cp >= kFirstAscii && cp < kFirstAscii + kAsciiCount) continue;
        if (ensure_glyph(cp) == nullptr) all_ok = false;
    }
    return all_ok;
}

Vec2 FontAtlas::measure_text(std::string_view text, float scale) const noexcept {
    float cur_x = 0.0f;
    float max_x = 0.0f;
    float total_y = line_height_ * scale;
    size_t pos = 0;
    while (pos < text.size()) {
        uint32_t cp = 0;
        const size_t n = decode_utf8(text, pos, cp);
        if (n == 0) break;
        pos += n;
        if (cp == '\n') {
            max_x = std::max(max_x, cur_x);
            cur_x = 0.0f;
            total_y += line_height_ * scale;
            continue;
        }
        float advance = pixel_height_ * 0.5f;
        if (cp >= kFirstAscii && cp < kFirstAscii + kAsciiCount) {
            advance = glyphs_[cp - kFirstAscii].advance;
        } else if (const auto it = dynamic_glyphs_.find(cp); it != dynamic_glyphs_.end()) {
            advance = it->second.advance;
        } else {
            advance = pixel_height_ * 0.55f;
        }
        cur_x += advance * scale;
    }
    max_x = std::max(max_x, cur_x);
    return Vec2{max_x, total_y};
}

} // namespace moonlite::render
