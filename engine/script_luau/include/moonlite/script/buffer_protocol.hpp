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
    static constexpr uint32_t kLayoutRaycastReq32 = 2u;
    static constexpr uint32_t kLayoutRaycastHit32 = 3u;
    static constexpr uint32_t kLayoutInput32 = 4u;
    static constexpr uint32_t kLayoutCollision32 = 5u;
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

// 32-byte Raycast Request packet for zero-copy batch physics queries
struct RaycastReqPacket {
    float origin[3]{0.0f, 0.0f, 0.0f};
    float max_distance{100.0f};
    float dir[3]{0.0f, 0.0f, -1.0f};
    uint32_t layer_mask{0xFFFFFFFFu};
};
static_assert(sizeof(RaycastReqPacket) == 32);

// 32-byte Raycast Hit result packet written back into script buffer
struct RaycastHitPacket {
    uint32_t hit{0};
    uint32_t body_id{0};
    float distance{0.0f};
    float pad0{0.0f};
    float position[3]{0.0f, 0.0f, 0.0f};
    float pad1{0.0f};
};
static_assert(sizeof(RaycastHitPacket) == 32);

// 32-byte Input Snapshot packet written into script buffer
struct InputPacket {
    float move_x{0.0f};
    float move_y{0.0f};
    float look_dx{0.0f};
    float look_dy{0.0f};
    uint32_t buttons{0};
    uint32_t pad[3]{0, 0, 0};
};
static_assert(sizeof(InputPacket) == 32);

// 32-byte Collision Event packet written into script buffer
struct CollisionPacket {
    uint32_t entity_a_bits{0};
    uint32_t entity_b_bits{0};
    uint32_t body_a{0};
    uint32_t body_b{0};
    float point[3]{0.0f, 0.0f, 0.0f};
    uint32_t event_flags{0}; // bits 0..1: 0=Enter, 1=Stay, 2=Exit; bit 2: is_sensor
};
static_assert(sizeof(CollisionPacket) == 32);

// 40-byte full input snapshot packet for the script-facing moonlite.input() binding
struct InputStatePacket {
    float move_x{0.0f};
    float move_y{0.0f};
    float look_dx{0.0f};
    float look_dy{0.0f};
    float mouse_x{0.5f};
    float mouse_y{0.5f};
    uint32_t buttons{0};       // held button mask
    uint32_t pressed{0};       // edge-triggered presses this frame
    int32_t viz_mode_key{-1};  // 0..5 when a render pass key was pressed, else -1
    uint32_t pad0{0};
};
static_assert(sizeof(InputStatePacket) == 40);

// 32-byte network player snapshot packet for script-facing moonlite.net_players()
struct NetPlayerPacket {
    uint64_t peer_id{0};
    float position[3]{0.0f, 0.0f, 0.0f};
    int32_t score{0};
    uint32_t last_input_seq{0};
    uint32_t pad{0};
};
static_assert(sizeof(NetPlayerPacket) == 32);

inline bool all_finite(const TransformPacket& p) noexcept {
    return std::isfinite(p.pos[0]) && std::isfinite(p.pos[1]) && std::isfinite(p.pos[2]) &&
           std::isfinite(p.rot[0]) && std::isfinite(p.rot[1]) && std::isfinite(p.rot[2]) && std::isfinite(p.rot[3]);
}

inline bool all_finite(const RaycastReqPacket& p) noexcept {
    return std::isfinite(p.origin[0]) && std::isfinite(p.origin[1]) && std::isfinite(p.origin[2]) &&
           std::isfinite(p.dir[0]) && std::isfinite(p.dir[1]) && std::isfinite(p.dir[2]) &&
           std::isfinite(p.max_distance);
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
