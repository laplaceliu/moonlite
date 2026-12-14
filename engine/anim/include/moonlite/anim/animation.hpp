#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace moonlite::anim {

// Compressed quaternion keyframe (8 bytes instead of 16 bytes, snorm16)
struct CompressedQuatKey {
    float time{0.0f};
    int16_t qx{0}, qy{0}, qz{0}, qw{32767};
};

struct Vec3Key {
    float time{0.0f};
    Vec3 value{0.0f, 0.0f, 0.0f};
};

struct BoneTrack {
    uint32_t bone_index{0};
    std::vector<Vec3Key> translations;
    std::vector<CompressedQuatKey> rotations;
};

struct JointDesc {
    std::string name;
    int32_t parent_index{-1};
    Mat4 inverse_bind_matrix{Mat4::identity()};
};

struct Skeleton {
    std::vector<JointDesc> joints;
};

struct AnimationClip {
    static constexpr uint32_t kMagic = 0x4D494E41u; // "ANIM"
    static constexpr uint32_t kVersion = 1;

    float duration{1.0f};
    bool looping{true};
    std::vector<BoneTrack> tracks;

    void evaluate(const Skeleton& skel, float time_seconds, std::span<Mat4> out_skin_matrices) const noexcept;
    static Result<std::vector<std::byte>> serialize(const AnimationClip& clip) noexcept;
    static Result<AnimationClip> deserialize(std::span<const std::byte> data) noexcept;
};

} // namespace moonlite::anim
