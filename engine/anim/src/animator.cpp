#include "moonlite/anim/animator.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite::anim {

namespace {

inline Quat unpack_quat(const CompressedQuatKey& k) noexcept {
    constexpr float inv = 1.0f / 32767.0f;
    return Quat{k.qx * inv, k.qy * inv, k.qz * inv, k.qw * inv}.normalized();
}

Vec3 sample_translation(const std::vector<Vec3Key>& keys, float t) noexcept {
    if (keys.empty()) return {0.0f, 0.0f, 0.0f};
    if (keys.size() == 1 || t <= keys.front().time) return keys.front().value;
    if (t >= keys.back().time) return keys.back().value;
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t >= keys[i].time && t <= keys[i + 1].time) {
            const float span = std::max(1e-6f, keys[i + 1].time - keys[i].time);
            return Vec3::lerp(keys[i].value, keys[i + 1].value, (t - keys[i].time) / span);
        }
    }
    return keys.back().value;
}

Quat sample_rotation(const std::vector<CompressedQuatKey>& keys, float t) noexcept {
    if (keys.empty()) return Quat::identity();
    if (keys.size() == 1 || t <= keys.front().time) return unpack_quat(keys.front());
    if (t >= keys.back().time) return unpack_quat(keys.back());
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (t >= keys[i].time && t <= keys[i + 1].time) {
            const float span = std::max(1e-6f, keys[i + 1].time - keys[i].time);
            return Quat::slerp(unpack_quat(keys[i]), unpack_quat(keys[i + 1]), (t - keys[i].time) / span);
        }
    }
    return unpack_quat(keys.back());
}

float wrap_time(float t, float duration, bool looping) noexcept {
    if (duration <= 1e-6f) return 0.0f;
    if (looping) {
        t = std::fmod(t, duration);
        if (t < 0.0f) t += duration;
        return t;
    }
    return std::clamp(t, 0.0f, duration);
}

} // namespace

void AnimatorStateMachine::add_state(AnimState state) noexcept {
    const std::string key = state.name;
    states_[key] = std::move(state);
    if (current_state_.empty()) {
        current_state_ = key;
    }
}

bool AnimatorStateMachine::play(std::string_view state_name) noexcept {
    const std::string key(state_name);
    if (states_.find(key) == states_.end()) return false;
    current_state_ = key;
    current_time_ = 0.0f;
    blending_ = false;
    target_state_.clear();
    target_time_ = 0.0f;
    blend_elapsed_ = 0.0f;
    blend_duration_ = 0.0f;
    has_prev_root_ = false;
    return true;
}

bool AnimatorStateMachine::crossfade_to(std::string_view state_name, float blend_duration_sec) noexcept {
    const std::string key(state_name);
    if (states_.find(key) == states_.end()) return false;
    if (current_state_.empty() || blend_duration_sec <= 1e-5f) {
        return play(state_name);
    }
    target_state_ = key;
    target_time_ = 0.0f;
    blending_ = true;
    blend_elapsed_ = 0.0f;
    blend_duration_ = blend_duration_sec;
    return true;
}

void AnimatorStateMachine::sample_clip_poses(const AnimationClip& clip, const Skeleton& skel, float t,
                                             std::vector<BonePose>& out_poses) noexcept {
    const size_t n = skel.joints.size();
    out_poses.assign(n, BonePose{});
    for (const auto& track : clip.tracks) {
        if (track.bone_index >= n) continue;
        out_poses[track.bone_index].pos = sample_translation(track.translations, t);
        out_poses[track.bone_index].rot = sample_rotation(track.rotations, t);
    }
}

void AnimatorStateMachine::fire_events(const AnimState& state, float prev_t, float cur_t,
                                       const EventCallback& cb) noexcept {
    if (!cb || state.events.empty()) return;
    for (const auto& ev : state.events) {
        if (cur_t >= prev_t) {
            if (ev.time_sec > prev_t && ev.time_sec <= cur_t) {
                cb(ev.name);
            }
        } else {
            // Wrapped around loop boundary
            if (ev.time_sec > prev_t || ev.time_sec <= cur_t) {
                cb(ev.name);
            }
        }
    }
}

Vec3 AnimatorStateMachine::update(const Skeleton& skel, float dt, std::span<Mat4> out_skin_matrices) noexcept {
    const size_t n = std::min(skel.joints.size(), out_skin_matrices.size());
    if (n == 0 || current_state_.empty()) return {0.0f, 0.0f, 0.0f};

    auto cur_it = states_.find(current_state_);
    if (cur_it == states_.end()) return {0.0f, 0.0f, 0.0f};
    const AnimState& cur = cur_it->second;

    const float prev_cur_t = current_time_;
    current_time_ = wrap_time(current_time_ + dt * cur.speed, cur.clip.duration, cur.looping);
    fire_events(cur, prev_cur_t, current_time_, event_cb_);

    sample_clip_poses(cur.clip, skel, current_time_, pose_a_);

    if (blending_) {
        auto tgt_it = states_.find(target_state_);
        if (tgt_it != states_.end()) {
            const AnimState& tgt = tgt_it->second;
            const float prev_tgt_t = target_time_;
            target_time_ = wrap_time(target_time_ + dt * tgt.speed, tgt.clip.duration, tgt.looping);
            fire_events(tgt, prev_tgt_t, target_time_, event_cb_);

            blend_elapsed_ += dt;
            const float alpha = std::clamp(blend_elapsed_ / std::max(1e-5f, blend_duration_), 0.0f, 1.0f);
            sample_clip_poses(tgt.clip, skel, target_time_, pose_b_);

            for (size_t i = 0; i < n; ++i) {
                pose_a_[i].pos = Vec3::lerp(pose_a_[i].pos, pose_b_[i].pos, alpha);
                pose_a_[i].rot = Quat::slerp(pose_a_[i].rot, pose_b_[i].rot, alpha);
            }

            if (blend_elapsed_ >= blend_duration_) {
                current_state_ = target_state_;
                current_time_ = target_time_;
                target_state_.clear();
                blending_ = false;
                blend_elapsed_ = 0.0f;
                blend_duration_ = 0.0f;
            }
        } else {
            blending_ = false;
        }
    }

    // Compute root motion delta from joint 0
    Vec3 root_delta{0.0f, 0.0f, 0.0f};
    const Vec3 cur_root = pose_a_[0].pos;
    if (has_prev_root_) {
        root_delta = cur_root - prev_root_pos_;
    }
    prev_root_pos_ = cur_root;
    has_prev_root_ = true;

    // Build global joint transforms & final skin matrices
    globals_.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const Mat4 local = Mat4::from_trs(pose_a_[i].pos, pose_a_[i].rot, {1.0f, 1.0f, 1.0f});
        const int32_t parent = skel.joints[i].parent_index;
        if (parent >= 0 && static_cast<size_t>(parent) < i) {
            globals_[i] = globals_[static_cast<size_t>(parent)] * local;
        } else {
            globals_[i] = local;
        }
        out_skin_matrices[i] = globals_[i] * skel.joints[i].inverse_bind_matrix;
    }
    return root_delta;
}

// ---------------- AnimatorRegistry ----------------

Skeleton AnimatorRegistry::make_single_bone_skeleton() noexcept {
    Skeleton skel;
    skel.joints.push_back(JointDesc{"root", -1, Mat4::identity()});
    return skel;
}

uint32_t AnimatorRegistry::create(const Skeleton& skel) noexcept {
    for (size_t i = 1; i < slots_.size(); ++i) {
        if (!slots_[i].alive) {
            slots_[i] = Slot{skel, AnimatorStateMachine{}, true};
            return static_cast<uint32_t>(i);
        }
    }
    slots_.push_back(Slot{skel, AnimatorStateMachine{}, true});
    return static_cast<uint32_t>(slots_.size() - 1);
}

bool AnimatorRegistry::destroy(uint32_t id) noexcept {
    if (id == kInvalid || id >= slots_.size() || !slots_[id].alive) return false;
    slots_[id].alive = false;
    slots_[id].machine = AnimatorStateMachine{};
    slots_[id].skel = Skeleton{};
    return true;
}

bool AnimatorRegistry::is_alive(uint32_t id) const noexcept {
    return id != kInvalid && id < slots_.size() && slots_[id].alive;
}

size_t AnimatorRegistry::count() const noexcept {
    size_t n = 0;
    for (size_t i = 1; i < slots_.size(); ++i) {
        if (slots_[i].alive) ++n;
    }
    return n;
}

bool AnimatorRegistry::add_state(uint32_t id, AnimState state) noexcept {
    if (!is_alive(id)) return false;
    slots_[id].machine.add_state(std::move(state));
    return true;
}

bool AnimatorRegistry::play(uint32_t id, std::string_view state_name, float blend_duration_sec) noexcept {
    if (!is_alive(id)) return false;
    if (blend_duration_sec > 0.0f) {
        return slots_[id].machine.crossfade_to(state_name, blend_duration_sec);
    }
    return slots_[id].machine.play(state_name);
}

bool AnimatorRegistry::set_event_callback(uint32_t id, AnimatorStateMachine::EventCallback cb) noexcept {
    if (!is_alive(id)) return false;
    slots_[id].machine.set_event_callback(std::move(cb));
    return true;
}

bool AnimatorRegistry::update(uint32_t id, float dt, std::span<Mat4> out_skin_matrices, Vec3& out_root_delta) noexcept {
    out_root_delta = {0.0f, 0.0f, 0.0f};
    if (!is_alive(id)) return false;
    const size_t n = std::min(slots_[id].skel.joints.size(), out_skin_matrices.size());
    if (n == 0) return false;
    out_root_delta = slots_[id].machine.update(slots_[id].skel, dt, out_skin_matrices.subspan(0, n));
    return true;
}

const Skeleton* AnimatorRegistry::skeleton(uint32_t id) const noexcept {
    return is_alive(id) ? &slots_[id].skel : nullptr;
}

const AnimatorStateMachine* AnimatorRegistry::machine(uint32_t id) const noexcept {
    return is_alive(id) ? &slots_[id].machine : nullptr;
}

std::string_view AnimatorRegistry::current_state(uint32_t id) const noexcept {
    return is_alive(id) ? std::string_view(slots_[id].machine.current_state()) : std::string_view{};
}

} // namespace moonlite::anim
