#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace moonlite::script {

// 16-byte buffer protocol frame header (ecs_luau_binding.md §2.1)
struct BufferFrameHeader {
    uint32_t magic_ver{kMagicVer};
    uint32_t count{0};
    uint32_t layout_id{kLayoutTransform48};
    uint32_t flags{0};

    static constexpr uint32_t kMagicVer = 0x4D4C0100u; // "ML" v1.0
    static constexpr uint32_t kLayoutTransform48 = 1u;
    static constexpr uint32_t kFlagTruncated = 1u << 0;
};
static_assert(sizeof(BufferFrameHeader) == 16);

// 48-byte quaternion Transform packet (ecs_luau_binding.md §2.1)
// Layout: entity_bits(u32), flags(u32), pos(f32x3), pad0(f32), rot(f32x4), pad1(f32x2)
struct TransformPacket {
    uint32_t entity_bits{0};
    uint32_t flags{0};
    float pos[3]{0.0f, 0.0f, 0.0f};
    float pad0{0.0f};
    float rot[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float pad1[2]{0.0f, 0.0f};
};
static_assert(sizeof(TransformPacket) == 48);

inline bool all_finite(const TransformPacket& p) noexcept {
    return std::isfinite(p.pos[0]) && std::isfinite(p.pos[1]) && std::isfinite(p.pos[2]) &&
           std::isfinite(p.rot[0]) && std::isfinite(p.rot[1]) && std::isfinite(p.rot[2]) && std::isfinite(p.rot[3]);
}

inline BufferFrameHeader read_buffer_header(const void* buf) noexcept {
    BufferFrameHeader h;
    std::memcpy(&h, buf, sizeof(BufferFrameHeader));
    return h;
}

inline void write_buffer_header(void* buf, const BufferFrameHeader& h) noexcept {
    std::memcpy(buf, &h, sizeof(BufferFrameHeader));
}

} // namespace moonlite::script
