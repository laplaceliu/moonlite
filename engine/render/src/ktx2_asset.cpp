#include "moonlite/render/ktx2_asset.hpp"

#include <algorithm>
#include <cstring>

#if MOONLITE_HAS_ZSTD
#include <zstd.h>
#endif

namespace moonlite::render {

namespace {

struct Ktx2Header {
    uint8_t identifier[12];
    uint32_t vkFormat;
    uint32_t typeSize;
    uint32_t pixelWidth;
    uint32_t pixelHeight;
    uint32_t pixelDepth;
    uint32_t layerCount;
    uint32_t faceCount;
    uint32_t levelCount;
    uint32_t supercompressionScheme;
    uint32_t dfdByteOffset;
    uint32_t dfdByteLength;
    uint32_t kvdByteOffset;
    uint32_t kvdByteLength;
    uint64_t sgdByteOffset;
    uint64_t sgdByteLength;
};
static_assert(sizeof(Ktx2Header) == 80);

struct Ktx2LevelIndex {
    uint64_t byteOffset;
    uint64_t byteLength;
    uint64_t uncompressedByteLength;
};
static_assert(sizeof(Ktx2LevelIndex) == 24);

constexpr uint8_t kBc7Weights4[16] = {
    0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64
};

uint32_t read_block_bits(const uint8_t* block, int offset, int count) noexcept {
    uint32_t value = 0;
    for (int i = 0; i < count; ++i) {
        const int bit = offset + i;
        if ((block[bit >> 3] >> (bit & 7)) & 1u) value |= (1u << i);
    }
    return value;
}

bool bc7_decode_block(const uint8_t* block, uint8_t out[16][4]) noexcept {
    int mode = 0;
    while (mode < 8 && ((block[0] >> mode) & 1u) == 0u) ++mode;
    if (mode != 6) return false;
    int bit = 7;
    int lo7[4]{}, hi7[4]{};
    for (int c = 0; c < 4; ++c) {
        lo7[c] = static_cast<int>(read_block_bits(block, bit, 7));
        bit += 7;
        hi7[c] = static_cast<int>(read_block_bits(block, bit, 7));
        bit += 7;
    }
    const int p_lo = static_cast<int>(read_block_bits(block, bit, 1));
    ++bit;
    const int p_hi = static_cast<int>(read_block_bits(block, bit, 1));
    ++bit; // 65
    uint8_t indices[16]{};
    indices[0] = static_cast<uint8_t>(read_block_bits(block, bit, 3));
    bit += 3;
    for (int i = 1; i < 16; ++i) {
        indices[i] = static_cast<uint8_t>(read_block_bits(block, bit, 4));
        bit += 4;
    }
    int lo[4]{}, hi[4]{};
    for (int c = 0; c < 4; ++c) {
        lo[c] = (lo7[c] << 1) | p_lo;
        hi[c] = (hi7[c] << 1) | p_hi;
    }
    for (int i = 0; i < 16; ++i) {
        const int w = kBc7Weights4[indices[i] & 15u];
        for (int c = 0; c < 4; ++c) {
            out[i][c] = static_cast<uint8_t>(std::clamp((lo[c] * (64 - w) + hi[c] * w + 32) >> 6, 0, 255));
        }
    }
    return true;
}

bool astc_decode_block_void_extent(const uint8_t* block, uint8_t out[16][4]) noexcept {
    const uint16_t block_mode = static_cast<uint16_t>(block[0]) | (static_cast<uint16_t>(block[1] & 0x7u) << 8);
    if ((block_mode & 0x1FFu) != 0x1FCu) return false;
    uint8_t color[4]{};
    for (int c = 0; c < 4; ++c) {
        const uint32_t v = static_cast<uint32_t>(block[8 + c * 2]) |
                           (static_cast<uint32_t>(block[8 + c * 2 + 1]) << 8);
        color[c] = static_cast<uint8_t>((v * 255u + 32767u) / 65535u);
    }
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 4; ++c) out[i][c] = color[c];
    }
    return true;
}

Result<std::vector<uint8_t>> decode_compressed_mip(std::span<const uint8_t> blocks, uint32_t w, uint32_t h,
                                                   Ktx2Compression comp) noexcept {
    const uint32_t bx = (w + 3u) / 4u;
    const uint32_t by = (h + 3u) / 4u;
    if (blocks.size() < static_cast<size_t>(bx) * by * 16u) {
        return make_error(ErrorCode::OutOfBounds, "compressed ktx2 mip truncated");
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
    size_t src_off = 0;
    for (uint32_t b_y = 0; b_y < by; ++b_y) {
        for (uint32_t b_x = 0; b_x < bx; ++b_x) {
            uint8_t pixels[16][4]{};
            const bool ok = (comp == Ktx2Compression::BC7)
                                ? bc7_decode_block(blocks.data() + src_off, pixels)
                                : astc_decode_block_void_extent(blocks.data() + src_off, pixels);
            if (!ok) return make_error(ErrorCode::UnsupportedVersion, "unsupported ktx2 compressed block mode");
            src_off += 16;
            for (uint32_t py = 0; py < 4; ++py) {
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t dx = b_x * 4u + px;
                    const uint32_t dy = b_y * 4u + py;
                    if (dx >= w || dy >= h) continue;
                    const size_t dst = (static_cast<size_t>(dy) * w + dx) * 4u;
                    for (int c = 0; c < 4; ++c) rgba[dst + c] = pixels[py * 4 + px][c];
                }
            }
        }
    }
    return rgba;
}

} // namespace

Ktx2Compression Ktx2Texture::compression_of_format(uint32_t vk_format) noexcept {
    if (vk_format == kVkFormatBC7UnormBlock) return Ktx2Compression::BC7;
    if (vk_format == kVkFormatAstc4x4UnormBlock) return Ktx2Compression::ASTC4x4;
    return Ktx2Compression::None;
}

uint64_t Ktx2Texture::stored_bytes() const noexcept {
    uint64_t total = 0;
    for (const auto& lv : levels) total += lv.bytes.size();
    return total;
}

Result<Ktx2Texture> Ktx2Texture::parse(std::span<const std::byte> data) noexcept {
    if (data.size() < sizeof(Ktx2Header)) {
        return make_error(ErrorCode::InvalidFormat, "ktx2 header truncated");
    }
    Ktx2Header hdr{};
    std::memcpy(&hdr, data.data(), sizeof(Ktx2Header));
    if (std::memcmp(hdr.identifier, kIdentifier, sizeof(kIdentifier)) != 0) {
        return make_error(ErrorCode::InvalidFormat, "invalid ktx2 identifier");
    }
    const uint32_t levels = std::max(1u, hdr.levelCount);
    const size_t idx_bytes = size_t(levels) * sizeof(Ktx2LevelIndex);
    if (data.size() - sizeof(Ktx2Header) < idx_bytes) {
        return make_error(ErrorCode::InvalidFormat, "ktx2 level index truncated");
    }

    Ktx2Texture tex;
    tex.vk_format = hdr.vkFormat;
    tex.pixel_width = hdr.pixelWidth;
    tex.pixel_height = hdr.pixelHeight;
    tex.supercompression_scheme = hdr.supercompressionScheme;
    tex.levels.resize(levels);

    uint32_t lw = hdr.pixelWidth, lh = hdr.pixelHeight;
    for (uint32_t i = 0; i < levels; ++i) {
        Ktx2LevelIndex li{};
        std::memcpy(&li, data.data() + sizeof(Ktx2Header) + size_t(i) * sizeof(Ktx2LevelIndex), sizeof(li));
        if (li.byteOffset > data.size() || li.byteLength > data.size() - li.byteOffset) {
            return make_error(ErrorCode::OutOfBounds, "ktx2 level out of bounds");
        }
        tex.levels[i].width = lw;
        tex.levels[i].height = lh;
        tex.levels[i].uncompressed_bytes = li.uncompressedByteLength;
        tex.levels[i].bytes.assign(data.begin() + static_cast<ptrdiff_t>(li.byteOffset),
                                   data.begin() + static_cast<ptrdiff_t>(li.byteOffset + li.byteLength));
        lw = std::max(1u, lw / 2u);
        lh = std::max(1u, lh / 2u);
    }
    return tex;
}

Result<std::vector<uint8_t>> Ktx2Texture::decode_level_storage(uint32_t level_index) const noexcept {
    if (level_index >= levels.size()) {
        return make_error(ErrorCode::OutOfBounds, "ktx2 mip level out of bounds");
    }
    const auto& lv = levels[level_index];
    if (supercompression_scheme == kSupercompressionNone) {
        std::vector<uint8_t> payload(lv.bytes.size());
        if (!lv.bytes.empty()) std::memcpy(payload.data(), lv.bytes.data(), lv.bytes.size());
        return payload;
    }
    if (supercompression_scheme == kSupercompressionZstd) {
#if MOONLITE_HAS_ZSTD
        std::vector<uint8_t> payload(static_cast<size_t>(lv.uncompressed_bytes));
        const size_t rc = ZSTD_decompress(payload.data(), payload.size(), lv.bytes.data(), lv.bytes.size());
        if (ZSTD_isError(rc)) {
            return make_error(ErrorCode::InvalidFormat, "ktx2 zstd decompression failed");
        }
        payload.resize(rc);
        return payload;
#else
        return make_error(ErrorCode::UnsupportedVersion, "ktx2 zstd support not compiled in");
#endif
    }
    return make_error(ErrorCode::UnsupportedVersion, "unsupported ktx2 supercompression");
}

Result<std::vector<uint8_t>> Ktx2Texture::decode_level_rgba8(uint32_t level_index) const noexcept {
    if (level_index >= levels.size()) {
        return make_error(ErrorCode::OutOfBounds, "ktx2 mip level out of bounds");
    }
    const auto& lv = levels[level_index];
    auto payload_res = decode_level_storage(level_index);
    if (!payload_res) return payload_res;
    std::vector<uint8_t>& payload = *payload_res;

    const Ktx2Compression comp = compression();
    if (comp == Ktx2Compression::None) return payload;
    return decode_compressed_mip(payload, lv.width, lv.height, comp);
}

} // namespace moonlite::render
