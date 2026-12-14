#include "moonlite/render/font_atlas.hpp"

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace moonlite::render {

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

    const uint32_t w = std::max<uint32_t>(128, atlas_w);
    const uint32_t h = std::max<uint32_t>(128, atlas_h);
    const float px_h = std::max(8.0f, pixel_height);

    std::vector<unsigned char> alpha_bitmap(static_cast<size_t>(w) * h, 0);
    stbtt_bakedchar baked[kAsciiCount]{};
    const int rc = stbtt_BakeFontBitmap(
        raw, 0, px_h, alpha_bitmap.data(), static_cast<int>(w), static_cast<int>(h),
        static_cast<int>(kFirstAscii), static_cast<int>(kAsciiCount), baked);
    if (rc <= 0 && rc > -static_cast<int>(kAsciiCount)) {
        // Partial bake still succeeds if most glyphs fit; only fail if zero rows baked
        if (rc == 0) {
            return make_error(ErrorCode::InvalidFormat, "stb_truetype bake failed (atlas too small)");
        }
    }

    FontAtlas atlas{};
    atlas.width_ = w;
    atlas.height_ = h;
    atlas.pixel_height_ = px_h;
    atlas.is_truetype_ = true;

    int ascent = 0, descent = 0, line_gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &line_gap);
    const float scale = stbtt_ScaleForPixelHeight(&info, px_h);
    atlas.line_height_ = std::max(px_h, static_cast<float>(ascent - descent + line_gap) * scale);

    atlas.rgba8_.resize(static_cast<size_t>(w) * h * 4u);
    for (size_t i = 0; i < alpha_bitmap.size(); ++i) {
        atlas.rgba8_[i * 4 + 0] = 255u;
        atlas.rgba8_[i * 4 + 1] = 255u;
        atlas.rgba8_[i * 4 + 2] = 255u;
        atlas.rgba8_[i * 4 + 3] = alpha_bitmap[i];
    }

    const float inv_w = 1.0f / static_cast<float>(w);
    const float inv_h = 1.0f / static_cast<float>(h);
    for (uint32_t i = 0; i < kAsciiCount; ++i) {
        const stbtt_bakedchar& b = baked[i];
        GlyphMetrics gm{};
        gm.codepoint = kFirstAscii + i;
        gm.u0 = static_cast<float>(b.x0) * inv_w;
        gm.v0 = static_cast<float>(b.y0) * inv_h;
        gm.u1 = static_cast<float>(b.x1) * inv_w;
        gm.v1 = static_cast<float>(b.y1) * inv_h;
        gm.width = static_cast<float>(b.x1 - b.x0);
        gm.height = static_cast<float>(b.y1 - b.y0);
        gm.x_offset = b.xoff;
        gm.y_offset = b.yoff;
        gm.advance = b.xadvance > 0.0f ? b.xadvance : px_h * 0.5f;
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
    if (codepoint < kFirstAscii || codepoint >= kFirstAscii + kAsciiCount) {
        return &glyphs_[0];
    }
    return &glyphs_[codepoint - kFirstAscii];
}

Vec2 FontAtlas::measure_text(std::string_view text, float scale) const noexcept {
    float cur_x = 0.0f;
    float max_x = 0.0f;
    float total_y = line_height_ * scale;
    for (char c : text) {
        if (c == '\n') {
            max_x = std::max(max_x, cur_x);
            cur_x = 0.0f;
            total_y += line_height_ * scale;
            continue;
        }
        const GlyphMetrics* gm = glyph(static_cast<uint8_t>(c));
        cur_x += (gm ? gm->advance : pixel_height_ * 0.5f) * scale;
    }
    max_x = std::max(max_x, cur_x);
    return Vec2{max_x, total_y};
}

} // namespace moonlite::render
