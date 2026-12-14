#include "moonlite/anim/animation.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace moonlite::anim {

namespace {
Quat unpack_quat(const CompressedQuatKey& k) noexcept {
    constexpr float kInv = 1.0f / 32767.0f;
    return Quat{k.qx * kInv, k.qy * kInv, k.qz * kInv, k.qw * kInv}.normalized();
}

Vec3 sample_vec3(std::span<const Vec3Key> keys, float t) noexcept {
    if (keys.empty()) return {0.0f, 0.0f, 0.0f};
    if (keys.size() == 1 || t <= keys.front().time) return keys.front().value;
    if (t >= keys.back().time) return keys.back().value;
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t <= keys[i + 1].time) {
            const float dt = keys[i + 1].time - keys[i].time;
            const float alpha = dt > 1e-6f ? (t - keys[i].time) / dt : 0.0f;
            return Vec3::lerp(keys[i].value, keys[i + 1].value, alpha);
        }
    }
    return keys.back().value;
}

Quat sample_quat(std::span<const CompressedQuatKey> keys, float t) noexcept {
    if (keys.empty()) return Quat::identity();
    if (keys.size() == 1 || t <= keys.front().time) return unpack_quat(keys.front());
    if (t >= keys.back().time) return unpack_quat(keys.back());
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t <= keys[i + 1].time) {
            const float dt = keys[i + 1].time - keys[i].time;
            const float alpha = dt > 1e-6f ? (t - keys[i].time) / dt : 0.0f;
            return Quat::slerp(unpack_quat(keys[i]), unpack_quat(keys[i + 1]), alpha);
        }
    }
    return unpack_quat(keys.back());
}
} // namespace

void AnimationClip::evaluate(const Skeleton& skel, float time_seconds, std::span<Mat4> out_skin_matrices) const noexcept {
    const size_t n = std::min(skel.joints.size(), out_skin_matrices.size());
    if (n == 0) return;

    float t = time_seconds;
    if (duration > 1e-6f) {
        t = looping ? std::fmod(std::max(0.0f, t), duration) : std::clamp(t, 0.0f, duration);
    }

    std::vector<Mat4> local(n, Mat4::identity());
    for (const BoneTrack& tr : tracks) {
        if (tr.bone_index >= n) continue;
        const Vec3 pos = sample_vec3(tr.translations, t);
        const Quat rot = sample_quat(tr.rotations, t);
        local[tr.bone_index] = Mat4::from_trs(pos, rot, {1.0f, 1.0f, 1.0f});
    }

    std::vector<Mat4> global(n, Mat4::identity());
    for (size_t i = 0; i < n; ++i) {
        const int32_t p = skel.joints[i].parent_index;
        if (p >= 0 && static_cast<size_t>(p) < i) {
            global[i] = global[static_cast<size_t>(p)] * local[i];
        } else {
            global[i] = local[i];
        }
        out_skin_matrices[i] = global[i] * skel.joints[i].inverse_bind_matrix;
    }
}

Result<std::vector<std::byte>> AnimationClip::serialize(const AnimationClip& clip) noexcept {
    std::vector<std::byte> out;
    auto write_pod = [&](const void* p, size_t n) {
        const auto* b = static_cast<const std::byte*>(p);
        out.insert(out.end(), b, b + n);
    };
    const uint32_t magic = kMagic;
    const uint32_t ver = kVersion;
    const uint8_t loop = clip.looping ? 1 : 0;
    const uint32_t track_count = static_cast<uint32_t>(clip.tracks.size());
    write_pod(&magic, sizeof(magic));
    write_pod(&ver, sizeof(ver));
    write_pod(&clip.duration, sizeof(clip.duration));
    write_pod(&loop, sizeof(loop));
    write_pod(&track_count, sizeof(track_count));
    for (const auto& tr : clip.tracks) {
        const uint32_t tcount = static_cast<uint32_t>(tr.translations.size());
        const uint32_t rcount = static_cast<uint32_t>(tr.rotations.size());
        write_pod(&tr.bone_index, sizeof(tr.bone_index));
        write_pod(&tcount, sizeof(tcount));
        write_pod(&rcount, sizeof(rcount));
        if (tcount > 0) write_pod(tr.translations.data(), tcount * sizeof(Vec3Key));
        if (rcount > 0) write_pod(tr.rotations.data(), rcount * sizeof(CompressedQuatKey));
    }
    return out;
}

Result<AnimationClip> AnimationClip::deserialize(std::span<const std::byte> data) noexcept {
    size_t pos = 0;
    auto read_pod = [&](void* dst, size_t n) -> bool {
        if (n > data.size() - pos) return false;
        std::memcpy(dst, data.data() + pos, n);
        pos += n;
        return true;
    };

    uint32_t magic = 0, ver = 0, track_count = 0;
    uint8_t loop = 0;
    AnimationClip clip;
    if (!read_pod(&magic, sizeof(magic)) || !read_pod(&ver, sizeof(ver)) ||
        !read_pod(&clip.duration, sizeof(clip.duration)) || !read_pod(&loop, sizeof(loop)) ||
        !read_pod(&track_count, sizeof(track_count))) {
        return make_error(ErrorCode::InvalidFormat, "anim header truncated");
    }
    if (magic != kMagic) return make_error(ErrorCode::InvalidFormat, "invalid anim magic");
    if (ver != kVersion) return make_error(ErrorCode::UnsupportedVersion, "unsupported anim version");
    clip.looping = (loop != 0);

    clip.tracks.resize(track_count);
    for (uint32_t i = 0; i < track_count; ++i) {
        uint32_t tcount = 0, rcount = 0;
        if (!read_pod(&clip.tracks[i].bone_index, sizeof(uint32_t)) ||
            !read_pod(&tcount, sizeof(tcount)) || !read_pod(&rcount, sizeof(rcount))) {
            return make_error(ErrorCode::InvalidFormat, "anim track header truncated");
        }
        const size_t tbytes = size_t(tcount) * sizeof(Vec3Key);
        const size_t rbytes = size_t(rcount) * sizeof(CompressedQuatKey);
        if (tbytes > data.size() - pos || rbytes > data.size() - pos - tbytes) {
            return make_error(ErrorCode::OutOfBounds, "anim track out of bounds");
        }
        clip.tracks[i].translations.resize(tcount);
        clip.tracks[i].rotations.resize(rcount);
        if (tbytes > 0) read_pod(clip.tracks[i].translations.data(), tbytes);
        if (rbytes > 0) read_pod(clip.tracks[i].rotations.data(), rbytes);
    }
    return clip;
}

} // namespace moonlite::anim
