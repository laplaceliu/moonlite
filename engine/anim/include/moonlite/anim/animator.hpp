#pragma once

#include "moonlite/anim/animation.hpp"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::anim {

struct AnimEvent {
    float time_sec{0.0f};
    std::string name;
};

struct AnimState {
    std::string name;
    AnimationClip clip;
    float speed{1.0f};
    bool looping{true};
    std::vector<AnimEvent> events;
};

// Runtime Animation State Machine with smooth crossfade blending (Vec3::lerp / Quat::slerp),
// root motion delta extraction, and keyframe event callbacks.
class AnimatorStateMachine {
public:
    using EventCallback = std::function<void(std::string_view)>;

    AnimatorStateMachine() noexcept = default;

    void add_state(AnimState state) noexcept;
    bool play(std::string_view state_name) noexcept;
    bool crossfade_to(std::string_view state_name, float blend_duration_sec) noexcept;
    void set_event_callback(EventCallback cb) noexcept { event_cb_ = std::move(cb); }

    // Advances state time(s), fires crossed keyframe events, evaluates blended skin matrices,
    // and returns the root-bone translation delta (root motion) for this step.
    Vec3 update(const Skeleton& skel, float dt, std::span<Mat4> out_skin_matrices) noexcept;

    const std::string& current_state() const noexcept { return current_state_; }
    const std::string& target_state() const noexcept { return target_state_; }
    bool is_blending() const noexcept { return blending_; }
    float blend_alpha() const noexcept {
        return (blending_ && blend_duration_ > 1e-6f) ? std::clamp(blend_elapsed_ / blend_duration_, 0.0f, 1.0f) : 0.0f;
    }
    float current_time() const noexcept { return current_time_; }

private:
    struct BonePose {
        Vec3 pos{0.0f, 0.0f, 0.0f};
        Quat rot{Quat::identity()};
    };

    static void sample_clip_poses(const AnimationClip& clip, const Skeleton& skel, float t,
                                  std::vector<BonePose>& out_poses) noexcept;
    static void fire_events(const AnimState& state, float prev_t, float cur_t, const EventCallback& cb) noexcept;

    std::unordered_map<std::string, AnimState> states_;
    std::string current_state_;
    std::string target_state_;
    float current_time_{0.0f};
    float target_time_{0.0f};
    bool blending_{false};
    float blend_elapsed_{0.0f};
    float blend_duration_{0.0f};
    Vec3 prev_root_pos_{0.0f, 0.0f, 0.0f};
    bool has_prev_root_{false};
    EventCallback event_cb_{};

    std::vector<BonePose> pose_a_;
    std::vector<BonePose> pose_b_;
    std::vector<Mat4> globals_;
};

} // namespace moonlite::anim
