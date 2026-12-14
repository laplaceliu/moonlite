#pragma once

#include "moonlite/core/error.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::render {

// KTX2 v2.0 container support (engine_design.md §6)
struct Ktx2Level {
    uint32_t width{1};
    uint32_t height{1};
    std::vector<std::byte> bytes;
    uint64_t uncompressed_bytes{0};
};

struct Ktx2Texture {
    static constexpr uint8_t kIdentifier[12] = {
        0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
    };
    static constexpr uint32_t kVkFormatR8G8B8A8Unorm = 37;
    static constexpr uint32_t kSupercompressionNone = 0;
    static constexpr uint32_t kSupercompressionZstd = 2;

    uint32_t vk_format{kVkFormatR8G8B8A8Unorm};
    uint32_t pixel_width{1};
    uint32_t pixel_height{1};
    uint32_t supercompression_scheme{kSupercompressionNone};
    std::vector<Ktx2Level> levels; // mip 0..N-1

    // Build mipmapped KTX2 from RGBA8 pixels (optionally Zstd-supercompressed)
    static Result<std::vector<std::byte>> pack_rgba8(uint32_t width, uint32_t height,
                                                     std::span<const uint8_t> rgba,
                                                     bool generate_mips = true,
                                                     bool use_zstd = true) noexcept;

    static Result<Ktx2Texture> parse(std::span<const std::byte> data) noexcept;
    Result<std::vector<uint8_t>> decode_level_rgba8(uint32_t level_index) const noexcept;
};

} // namespace moonlite::render
