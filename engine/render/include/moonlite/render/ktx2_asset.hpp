#pragma once

#include "moonlite/core/error.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::render {

// KTX2 v2.0 container support (engine_design.md §6)
enum class Ktx2Compression : uint8_t {
    None = 0,
    BC7 = 1,     // VK_FORMAT_BC7_UNORM_BLOCK (145), 16 bytes / 4x4 block -> 4x smaller than RGBA8
    ASTC4x4 = 2, // VK_FORMAT_ASTC_4x4_UNORM_BLOCK (157), 16 bytes / 4x4 block
};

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
    static constexpr uint32_t kVkFormatBC7UnormBlock = 145;
    static constexpr uint32_t kVkFormatETC2R8G8B8A8UnormBlock = 151;
    static constexpr uint32_t kVkFormatAstc4x4UnormBlock = 157;
    static constexpr uint32_t kSupercompressionNone = 0;
    static constexpr uint32_t kSupercompressionZstd = 2;

    uint32_t vk_format{kVkFormatR8G8B8A8Unorm};
    uint32_t pixel_width{1};
    uint32_t pixel_height{1};
    uint32_t supercompression_scheme{kSupercompressionNone};
    std::vector<Ktx2Level> levels; // mip 0..N-1

    // Build mipmapped KTX2 from RGBA8 pixels (optionally BC7/ASTC hardware-block compressed
    // and/or Zstd-supercompressed).
    static Result<std::vector<std::byte>> pack_rgba8(uint32_t width, uint32_t height,
                                                     std::span<const uint8_t> rgba,
                                                     bool generate_mips = true,
                                                     bool use_zstd = true,
                                                     Ktx2Compression compression = Ktx2Compression::None) noexcept;

    static Result<Ktx2Texture> parse(std::span<const std::byte> data) noexcept;
    Result<std::vector<uint8_t>> decode_level_rgba8(uint32_t level_index) const noexcept;
    // Returns the level payload after Zstd supercompression expansion: RGBA8 pixels for
    // uncompressed textures, or hardware block bytes (BC7/ASTC) for compressed textures.
    Result<std::vector<uint8_t>> decode_level_storage(uint32_t level_index) const noexcept;

    static Ktx2Compression compression_of_format(uint32_t vk_format) noexcept;
    Ktx2Compression compression() const noexcept { return compression_of_format(vk_format); }
    // CPU/GPU memory footprint of all stored levels (compressed block bytes for BC7/ASTC).
    uint64_t stored_bytes() const noexcept;
};

} // namespace moonlite::render
