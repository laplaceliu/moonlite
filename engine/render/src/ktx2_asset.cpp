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

std::vector<uint8_t> downsample_rgba8(std::span<const uint8_t> src, uint32_t w, uint32_t h,
                                      uint32_t& out_w, uint32_t& out_h) noexcept {
    out_w = std::max(1u, w / 2u);
    out_h = std::max(1u, h / 2u);
    std::vector<uint8_t> dst(size_t(out_w) * out_h * 4);
    for (uint32_t y = 0; y < out_h; ++y) {
        for (uint32_t x = 0; x < out_w; ++x) {
            const uint32_t sx = std::min(x * 2, w - 1);
            const uint32_t sy = std::min(y * 2, h - 1);
            const uint32_t sx1 = std::min(sx + 1, w - 1);
            const uint32_t sy1 = std::min(sy + 1, h - 1);
            for (int c = 0; c < 4; ++c) {
                const uint32_t sum =
                    src[(sy * w + sx) * 4 + c] +
                    src[(sy * w + sx1) * 4 + c] +
                    src[(sy1 * w + sx) * 4 + c] +
                    src[(sy1 * w + sx1) * 4 + c];
                dst[(y * out_w + x) * 4 + c] = static_cast<uint8_t>(sum / 4u);
            }
        }
    }
    return dst;
}
} // namespace

Result<std::vector<std::byte>> Ktx2Texture::pack_rgba8(uint32_t width, uint32_t height,
                                                       std::span<const uint8_t> rgba,
                                                       bool generate_mips,
                                                       bool use_zstd) noexcept {
    if (width == 0 || height == 0 || rgba.size() < size_t(width) * height * 4) {
        return make_error(ErrorCode::InvalidArgument, "invalid RGBA8 texture input");
    }

    struct RawMip {
        uint32_t w, h;
        std::vector<uint8_t> raw;
        std::vector<std::byte> encoded;
    };
    std::vector<RawMip> mips;
    mips.push_back(RawMip{width, height,
                          std::vector<uint8_t>(rgba.begin(), rgba.begin() + size_t(width) * height * 4), {}});

    if (generate_mips) {
        uint32_t cw = width, ch = height;
        while (cw > 1 || ch > 1) {
            uint32_t nw = 1, nh = 1;
            auto next = downsample_rgba8(mips.back().raw, cw, ch, nw, nh);
            mips.push_back(RawMip{nw, nh, std::move(next), {}});
            cw = nw;
            ch = nh;
        }
    }

    bool using_zstd = false;
#if MOONLITE_HAS_ZSTD
    using_zstd = use_zstd;
#else
    (void)use_zstd;
#endif

    for (auto& m : mips) {
#if MOONLITE_HAS_ZSTD
        if (using_zstd) {
            const size_t bound = ZSTD_compressBound(m.raw.size());
            m.encoded.resize(bound);
            const size_t csz = ZSTD_compress(m.encoded.data(), bound, m.raw.data(), m.raw.size(), 3);
            if (!ZSTD_isError(csz)) {
                m.encoded.resize(csz);
                continue;
            }
            using_zstd = false;
        }
#endif
        const auto raw_bytes = std::as_bytes(std::span{m.raw});
        m.encoded.assign(raw_bytes.begin(), raw_bytes.end());
    }

    Ktx2Header hdr{};
    std::memcpy(hdr.identifier, kIdentifier, sizeof(kIdentifier));
    hdr.vkFormat = kVkFormatR8G8B8A8Unorm;
    hdr.typeSize = 1;
    hdr.pixelWidth = width;
    hdr.pixelHeight = height;
    hdr.pixelDepth = 0;
    hdr.layerCount = 0;
    hdr.faceCount = 1;
    hdr.levelCount = static_cast<uint32_t>(mips.size());
    hdr.supercompressionScheme = using_zstd ? kSupercompressionZstd : kSupercompressionNone;

    const size_t idx_size = mips.size() * sizeof(Ktx2LevelIndex);
    uint64_t data_offset = sizeof(Ktx2Header) + idx_size;

    std::vector<Ktx2LevelIndex> indices(mips.size());
    // KTX2 stores level index ordered 0..N-1, data blobs smallest mip first or sequential
    for (size_t i = 0; i < mips.size(); ++i) {
        indices[i].byteOffset = data_offset;
        indices[i].byteLength = mips[i].encoded.size();
        indices[i].uncompressedByteLength = mips[i].raw.size();
        data_offset += mips[i].encoded.size();
    }

    std::vector<std::byte> out(static_cast<size_t>(data_offset));
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    std::memcpy(out.data() + sizeof(hdr), indices.data(), idx_size);
    for (size_t i = 0; i < mips.size(); ++i) {
        std::memcpy(out.data() + indices[i].byteOffset, mips[i].encoded.data(), mips[i].encoded.size());
    }
    return out;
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

Result<std::vector<uint8_t>> Ktx2Texture::decode_level_rgba8(uint32_t level_index) const noexcept {
    if (level_index >= levels.size()) {
        return make_error(ErrorCode::OutOfBounds, "ktx2 mip level out of bounds");
    }
    const auto& lv = levels[level_index];
    if (supercompression_scheme == kSupercompressionNone) {
        std::vector<uint8_t> out(lv.bytes.size());
        if (!lv.bytes.empty()) std::memcpy(out.data(), lv.bytes.data(), lv.bytes.size());
        return out;
    }
    if (supercompression_scheme == kSupercompressionZstd) {
#if MOONLITE_HAS_ZSTD
        std::vector<uint8_t> out(static_cast<size_t>(lv.uncompressed_bytes));
        const size_t rc = ZSTD_decompress(out.data(), out.size(), lv.bytes.data(), lv.bytes.size());
        if (ZSTD_isError(rc)) {
            return make_error(ErrorCode::InvalidFormat, "ktx2 zstd decompression failed");
        }
        return out;
#else
        return make_error(ErrorCode::UnsupportedVersion, "ktx2 zstd support not compiled in");
#endif
    }
    return make_error(ErrorCode::UnsupportedVersion, "unsupported ktx2 supercompression");
}

} // namespace moonlite::render
