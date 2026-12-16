#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::render {

struct GlyphMetrics {
    uint32_t codepoint{0};
    float u0{0.0f};
    float v0{0.0f};
    float u1{0.0f};
    float v1{0.0f};
    float width{0.0f};
    float height{0.0f};
    float x_offset{0.0f};
    float y_offset{0.0f};
    float advance{0.0f};
};

// TrueType (stb_truetype) & Built-in Bitmap Font Atlas for 2D/UI Text Rendering.
class FontAtlas {
public:
    static constexpr uint32_t kFirstAscii = 32;
    static constexpr uint32_t kAsciiCount = 95; // 32..126

    // Rasterize a TrueType (.ttf/.otf) font buffer into an RGBA8 atlas using stb_truetype
    static Result<FontAtlas> load_ttf(std::span<const std::byte> ttf_bytes,
                                      float pixel_height = 24.0f,
                                      uint32_t atlas_w = 512,
                                      uint32_t atlas_h = 512) noexcept;

    // Fallback built-in procedural glyph atlas (zero external font dependency)
    static FontAtlas make_builtin_bitmap(float pixel_height = 16.0f) noexcept;

    const GlyphMetrics* glyph(uint32_t codepoint) const noexcept;
    // Dynamically rasterizes a Unicode codepoint (e.g. CJK) from the loaded TTF into the
    // atlas shelf on first use. Returns nullptr when the font has no such glyph or is a
    // built-in bitmap fallback.
    const GlyphMetrics* ensure_glyph(uint32_t codepoint) noexcept;
    bool ensure_glyphs(std::string_view utf8_text) noexcept;
    Vec2 measure_text(std::string_view text, float scale = 1.0f) const noexcept;

    uint32_t width() const noexcept { return width_; }
    uint32_t height() const noexcept { return height_; }
    float pixel_height() const noexcept { return pixel_height_; }
    float line_height() const noexcept { return line_height_; }
    float ascent() const noexcept { return ascent_; }
    bool is_truetype() const noexcept { return is_truetype_; }
    const std::vector<uint8_t>& rgba8() const noexcept { return rgba8_; }
    size_t glyph_count() const noexcept { return kAsciiCount + dynamic_glyphs_.size(); }
    size_t dynamic_glyph_count() const noexcept { return dynamic_glyphs_.size(); }

private:
    bool rasterize_glyph(uint32_t codepoint, GlyphMetrics& out) noexcept;

    uint32_t width_{0};
    uint32_t height_{0};
    float pixel_height_{16.0f};
    float line_height_{18.0f};
    float ascent_{14.0f};
    bool is_truetype_{false};
    std::vector<uint8_t> rgba8_;
    std::vector<std::byte> ttf_data_;
    std::array<GlyphMetrics, kAsciiCount> glyphs_{};
    std::unordered_map<uint32_t, GlyphMetrics> dynamic_glyphs_;
    uint32_t shelf_x_{1};
    uint32_t shelf_y_{1};
    uint32_t shelf_h_{0};
};

} // namespace moonlite::render
