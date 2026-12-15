#include "ktx2_encoder.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#if MOONLITE_HAS_ZSTD
#include <zstd.h>
#endif

namespace moonlite::forge {

namespace {

// KTX2Header layout: 12 + 13*4 + 2*8 = 80 bytes (matches runtime ktx2_asset.cpp).
struct Ktx2HeaderCompat {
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
static_assert(sizeof(Ktx2HeaderCompat) == 80);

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

constexpr uint8_t kBc7Weights4[16] = {
    0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64
};

void write_block_bits(uint8_t* block, uint32_t value, int offset, int count) noexcept {
    for (int i = 0; i < count; ++i) {
        const int bit = offset + i;
        if ((value >> i) & 1u) block[bit >> 3] |= static_cast<uint8_t>(1u << (bit & 7));
    }
}

void quantize_bc7_endpoint(const int target[4], uint8_t stored[4], uint8_t& out_pbit) noexcept {
    int best_err = 0x7fffffff;
    int best_q[4]{0, 0, 0, 0};
    int best_p = 0;
    for (int p = 0; p < 2; ++p) {
        int q[4]{};
        int err = 0;
        for (int c = 0; c < 4; ++c) {
            const int v = std::clamp(target[c], 0, 255);
            int k = (v - p + 1) / 2;
            k = std::clamp(k, 0, 127);
            q[c] = p + 2 * k;
            const int d = v - q[c];
            err += d * d;
        }
        if (err < best_err) {
            best_err = err;
            best_p = p;
            for (int c = 0; c < 4; ++c) best_q[c] = q[c];
        }
    }
    out_pbit = static_cast<uint8_t>(best_p);
    for (int c = 0; c < 4; ++c) stored[c] = static_cast<uint8_t>(best_q[c] >> 1);
}

void quantize_bc7_endpoint_float(const float target[4], uint8_t stored[4], uint8_t& out_pbit) noexcept {
    float best_err = 1e30f;
    uint8_t best_stored[4]{0, 0, 0, 0};
    uint8_t best_p = 0;
    for (int p = 0; p < 2; ++p) {
        uint8_t candidate[4]{};
        float err = 0.0f;
        for (int c = 0; c < 4; ++c) {
            const float v = std::clamp(target[c], 0.0f, 255.0f);
            int k = static_cast<int>(std::lround((v - static_cast<float>(p)) * 0.5f));
            k = std::clamp(k, 0, 127);
            candidate[c] = static_cast<uint8_t>(k);
            const float rec = static_cast<float>((k << 1) | p);
            const float d = v - rec;
            err += d * d;
        }
        if (err < best_err) {
            best_err = err;
            best_p = static_cast<uint8_t>(p);
            for (int c = 0; c < 4; ++c) best_stored[c] = candidate[c];
        }
    }
    out_pbit = best_p;
    for (int c = 0; c < 4; ++c) stored[c] = best_stored[c];
}

int bc7_choose_indices(const uint8_t pixels[16][4], const int lo8[4], const int hi8[4],
                       uint8_t indices[16]) noexcept {
    int total_err = 0;
    for (int i = 0; i < 16; ++i) {
        int best_w = 0;
        int best_err = 0x7fffffff;
        for (int wi = 0; wi < 16; ++wi) {
            const int w = kBc7Weights4[wi];
            int err = 0;
            for (int c = 0; c < 4; ++c) {
                const int interp = (lo8[c] * (64 - w) + hi8[c] * w + 32) >> 6;
                const int d = static_cast<int>(pixels[i][c]) - interp;
                err += d * d;
            }
            if (err < best_err) {
                best_err = err;
                best_w = wi;
            }
        }
        indices[i] = static_cast<uint8_t>(best_w);
        total_err += best_err;
    }
    return total_err;
}

void bc7_encode_block_mode6(const uint8_t pixels[16][4], uint8_t block[16]) noexcept {
    int lo[4]{255, 255, 255, 255};
    int hi[4]{0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 4; ++c) {
            lo[c] = std::min(lo[c], static_cast<int>(pixels[i][c]));
            hi[c] = std::max(hi[c], static_cast<int>(pixels[i][c]));
        }
    }

    uint8_t lo7[4]{}, hi7[4]{};
    uint8_t p_lo = 0, p_hi = 0;
    quantize_bc7_endpoint(lo, lo7, p_lo);
    quantize_bc7_endpoint(hi, hi7, p_hi);
    int lo8[4]{}, hi8[4]{};
    for (int c = 0; c < 4; ++c) {
        lo8[c] = (lo7[c] << 1) | p_lo;
        hi8[c] = (hi7[c] << 1) | p_hi;
    }
    uint8_t indices[16]{};
    int best_err = bc7_choose_indices(pixels, lo8, hi8, indices);
    uint8_t best_lo7[4]{}, best_hi7[4]{};
    uint8_t best_p_lo = p_lo, best_p_hi = p_hi;
    for (int c = 0; c < 4; ++c) {
        best_lo7[c] = lo7[c];
        best_hi7[c] = hi7[c];
    }

    // Least-squares endpoint refinement (3 iterations) with p-bit re-quantization.
    for (int iter = 0; iter < 3; ++iter) {
        float a00 = 0.0f, a01 = 0.0f, a11 = 0.0f;
        float b0[4]{}, b1[4]{};
        for (int i = 0; i < 16; ++i) {
            const float a = static_cast<float>(kBc7Weights4[indices[i] & 15u]) / 64.0f;
            const float ia = 1.0f - a;
            a00 += ia * ia;
            a01 += ia * a;
            a11 += a * a;
            for (int c = 0; c < 4; ++c) {
                const float p = static_cast<float>(pixels[i][c]);
                b0[c] += p * ia;
                b1[c] += p * a;
            }
        }
        const float det = a00 * a11 - a01 * a01;
        if (std::fabs(det) < 1e-6f) break;
        float lo_f[4]{}, hi_f[4]{};
        for (int c = 0; c < 4; ++c) {
            lo_f[c] = std::clamp((b0[c] * a11 - b1[c] * a01) / det, 0.0f, 255.0f);
            hi_f[c] = std::clamp((b1[c] * a00 - b0[c] * a01) / det, 0.0f, 255.0f);
        }
        uint8_t q_lo7[4]{}, q_hi7[4]{};
        uint8_t q_p_lo = 0, q_p_hi = 0;
        quantize_bc7_endpoint_float(lo_f, q_lo7, q_p_lo);
        quantize_bc7_endpoint_float(hi_f, q_hi7, q_p_hi);
        int q_lo8[4]{}, q_hi8[4]{};
        for (int c = 0; c < 4; ++c) {
            q_lo8[c] = (q_lo7[c] << 1) | q_p_lo;
            q_hi8[c] = (q_hi7[c] << 1) | q_p_hi;
        }
        uint8_t q_indices[16]{};
        const int q_err = bc7_choose_indices(pixels, q_lo8, q_hi8, q_indices);
        if (q_err < best_err) {
            best_err = q_err;
            for (int i = 0; i < 16; ++i) indices[i] = q_indices[i];
            for (int c = 0; c < 4; ++c) {
                best_lo7[c] = q_lo7[c];
                best_hi7[c] = q_hi7[c];
            }
            best_p_lo = q_p_lo;
            best_p_hi = q_p_hi;
        } else {
            break;
        }
    }

    lo7[0] = best_lo7[0]; lo7[1] = best_lo7[1]; lo7[2] = best_lo7[2]; lo7[3] = best_lo7[3];
    hi7[0] = best_hi7[0]; hi7[1] = best_hi7[1]; hi7[2] = best_hi7[2]; hi7[3] = best_hi7[3];
    p_lo = best_p_lo;
    p_hi = best_p_hi;

    // Anchor texel 0 stores only 3 index bits (MSB implied zero): flip when needed.
    if (indices[0] & 8u) {
        std::swap(p_lo, p_hi);
        for (int c = 0; c < 4; ++c) std::swap(lo7[c], hi7[c]);
        for (int i = 0; i < 16; ++i) indices[i] = static_cast<uint8_t>(15u - indices[i]);
    }

    std::memset(block, 0, 16);
    int bit = 0;
    write_block_bits(block, 1u << 6, 0, 7); // mode 6
    bit = 7;
    for (int c = 0; c < 4; ++c) {
        write_block_bits(block, lo7[c], bit, 7);
        bit += 7;
        write_block_bits(block, hi7[c], bit, 7);
        bit += 7;
    }
    write_block_bits(block, p_lo, bit, 1);
    ++bit;
    write_block_bits(block, p_hi, bit, 1);
    ++bit; // bit == 65
    write_block_bits(block, indices[0], bit, 3);
    bit += 3;
    for (int i = 1; i < 16; ++i) {
        write_block_bits(block, indices[i], bit, 4);
        bit += 4;
    }
}

// ---- ASTC 4x4 constant-color void-extent block (UNORM16, 2D) ----
void astc_encode_block_void_extent(const uint8_t pixels[16][4], uint8_t block[16]) noexcept {
    static constexpr uint8_t kHeader[8] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    std::memcpy(block, kHeader, 8);
    for (int c = 0; c < 4; ++c) {
        uint32_t sum = 0;
        for (int i = 0; i < 16; ++i) sum += pixels[i][c];
        const uint8_t avg = static_cast<uint8_t>((sum + 8u) / 16u);
        const uint16_t u16 = static_cast<uint16_t>(static_cast<uint32_t>(avg) * 257u);
        block[8 + c * 2 + 0] = static_cast<uint8_t>(u16 & 0xFFu);
        block[8 + c * 2 + 1] = static_cast<uint8_t>((u16 >> 8) & 0xFFu);
    }
}

std::vector<uint8_t> encode_compressed_mip(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h,
                                           render::Ktx2Compression comp) noexcept {
    const uint32_t bx = (w + 3u) / 4u;
    const uint32_t by = (h + 3u) / 4u;
    std::vector<uint8_t> out(static_cast<size_t>(bx) * by * 16u);
    size_t dst_off = 0;
    for (uint32_t b_y = 0; b_y < by; ++b_y) {
        for (uint32_t b_x = 0; b_x < bx; ++b_x) {
            uint8_t pixels[16][4]{};
            for (uint32_t py = 0; py < 4; ++py) {
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t sx = std::min(b_x * 4u + px, w - 1u);
                    const uint32_t sy = std::min(b_y * 4u + py, h - 1u);
                    const size_t src = (static_cast<size_t>(sy) * w + sx) * 4u;
                    for (int c = 0; c < 4; ++c) pixels[py * 4 + px][c] = rgba[src + c];
                }
            }
            if (comp == render::Ktx2Compression::BC7) {
                bc7_encode_block_mode6(pixels, out.data() + dst_off);
            } else {
                astc_encode_block_void_extent(pixels, out.data() + dst_off);
            }
            dst_off += 16;
        }
    }
    return out;
}

} // namespace

Result<std::vector<std::byte>> pack_rgba8_offline(uint32_t width, uint32_t height,
                                                  std::span<const uint8_t> rgba,
                                                  bool generate_mips,
                                                  bool use_zstd,
                                                  render::Ktx2Compression compression) noexcept {
    using render::Ktx2Compression;
    using render::Ktx2Texture;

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
        std::vector<uint8_t> payload;
        if (compression == Ktx2Compression::None) {
            payload = m.raw;
        } else {
            payload = encode_compressed_mip(m.raw, m.w, m.h, compression);
        }
#if MOONLITE_HAS_ZSTD
        if (using_zstd) {
            const size_t bound = ZSTD_compressBound(payload.size());
            std::vector<std::byte> comp(bound);
            const size_t csz = ZSTD_compress(comp.data(), bound, payload.data(), payload.size(), 3);
            if (!ZSTD_isError(csz)) {
                comp.resize(csz);
                m.encoded = std::move(comp);
                continue;
            }
            using_zstd = false;
        }
#endif
        const auto raw_bytes = std::as_bytes(std::span{payload});
        m.encoded.assign(raw_bytes.begin(), raw_bytes.end());
    }

    Ktx2HeaderCompat hdr{};
    std::memcpy(hdr.identifier, Ktx2Texture::kIdentifier, sizeof(Ktx2Texture::kIdentifier));
    hdr.vkFormat = compression == Ktx2Compression::BC7
                       ? Ktx2Texture::kVkFormatBC7UnormBlock
                       : (compression == Ktx2Compression::ASTC4x4
                              ? Ktx2Texture::kVkFormatAstc4x4UnormBlock
                              : Ktx2Texture::kVkFormatR8G8B8A8Unorm);
    hdr.typeSize = 1;
    hdr.pixelWidth = width;
    hdr.pixelHeight = height;
    hdr.pixelDepth = 0;
    hdr.layerCount = 0;
    hdr.faceCount = 1;
    hdr.levelCount = static_cast<uint32_t>(mips.size());
    hdr.supercompressionScheme =
        using_zstd ? Ktx2Texture::kSupercompressionZstd : Ktx2Texture::kSupercompressionNone;

    const size_t idx_size = mips.size() * sizeof(Ktx2LevelIndex);
    uint64_t data_offset = sizeof(Ktx2HeaderCompat) + idx_size;

    std::vector<Ktx2LevelIndex> indices(mips.size());
    for (size_t i = 0; i < mips.size(); ++i) {
        // Uncompressed byte length must describe the post-supercompression payload size.
        const uint64_t payload_bytes = compression == Ktx2Compression::None
                                           ? mips[i].raw.size()
                                           : static_cast<uint64_t>(((mips[i].w + 3u) / 4u) *
                                                                   ((mips[i].h + 3u) / 4u) * 16u);
        indices[i].byteOffset = data_offset;
        indices[i].byteLength = mips[i].encoded.size();
        indices[i].uncompressedByteLength = payload_bytes;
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

} // namespace moonlite::forge
