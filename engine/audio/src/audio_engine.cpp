#include "moonlite/audio/audio_engine.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite::audio {

uint32_t AudioEngine::create_emitter(const SoundEmitterDesc& desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(emitters_.size());
    emitters_.push_back(EmitterSlot{desc, 0.0, true, 0});
    return id;
}

void AudioEngine::destroy_emitter(uint32_t id) noexcept {
    if (id != 0 && id < emitters_.size()) {
        emitters_[id].alive = false;
    }
}

void AudioEngine::compute_spatial_gains(const SpatialListener& listener,
                                        const SoundEmitterDesc& emitter,
                                        float& out_left,
                                        float& out_right) noexcept {
    const Vec3 to_emitter = emitter.position - listener.position;
    const float dist = to_emitter.length();
    if (dist >= emitter.max_distance) {
        out_left = 0.0f;
        out_right = 0.0f;
        return;
    }

    const float clamped_dist = std::max(dist, emitter.min_distance);
    const float dist_atten = emitter.min_distance / clamped_dist;
    const float rolloff = 1.0f - std::clamp((dist - emitter.min_distance) /
                                            std::max(0.001f, emitter.max_distance - emitter.min_distance),
                                            0.0f, 1.0f);

    float cone_atten = 1.0f;
    if (dist > 1e-4f) {
        const Vec3 dir_to_listener = (listener.position - emitter.position).normalized();
        const float cos_angle = Vec3::dot(emitter.direction.normalized(), dir_to_listener);
        if (cos_angle < emitter.inner_cone_cos) {
            if (cos_angle <= emitter.outer_cone_cos) {
                cone_atten = emitter.outer_cone_gain;
            } else {
                const float t = (cos_angle - emitter.outer_cone_cos) /
                                std::max(1e-4f, emitter.inner_cone_cos - emitter.outer_cone_cos);
                cone_atten = emitter.outer_cone_gain + t * (1.0f - emitter.outer_cone_gain);
            }
        }
    }

    const float total_gain = emitter.gain * dist_atten * rolloff * cone_atten;
    const float pan = (dist > 1e-4f) ? std::clamp(Vec3::dot(to_emitter.normalized(), listener.right), -1.0f, 1.0f) : 0.0f;
    const float angle = (pan + 1.0f) * 0.25f * 3.14159265f;
    out_left = total_gain * std::cos(angle);
    out_right = total_gain * std::sin(angle);
}

void AudioEngine::mix_and_submit(std::span<float> out_interleaved_stereo) noexcept {
    std::fill(out_interleaved_stereo.begin(), out_interleaved_stereo.end(), 0.0f);
    const size_t frames = out_interleaved_stereo.size() / 2;
    const double inv_sr = 1.0 / static_cast<double>(sample_rate_);

    for (size_t f = 0; f < frames; ++f) {
        float dry_l = 0.0f, dry_r = 0.0f, wet_send = 0.0f;
        for (size_t i = 1; i < emitters_.size(); ++i) {
            auto& e = emitters_[i];
            if (!e.alive) continue;
            float gl = 0.0f, gr = 0.0f;
            compute_spatial_gains(listener_, e.desc, gl, gr);
            const float sample = static_cast<float>(std::sin(e.phase * 6.28318530718));
            e.phase += static_cast<double>(e.desc.frequency_hz) * inv_sr;
            if (e.phase >= 1.0) e.phase -= 1.0;

            dry_l += sample * gl;
            dry_r += sample * gr;
            wet_send += sample * (gl + gr) * 0.5f * e.desc.reverb_send;
        }

        // Simple feedback delay reverb bus
        const float delayed = reverb_delay_[reverb_cursor_];
        reverb_delay_[reverb_cursor_] = wet_send + delayed * 0.35f;
        reverb_cursor_ = (reverb_cursor_ + 1) & 4095;

        out_interleaved_stereo[f * 2 + 0] = std::clamp(dry_l + delayed * 0.25f, -1.0f, 1.0f);
        out_interleaved_stereo[f * 2 + 1] = std::clamp(dry_r + delayed * 0.25f, -1.0f, 1.0f);
    }

    ring_.push(out_interleaved_stereo);
}

void AudioEngine::add_script_ref(uint32_t resource_id) noexcept {
    if (resource_id != 0 && resource_id < emitters_.size()) ++emitters_[resource_id].script_refs;
}

void AudioEngine::release_script_ref(uint32_t resource_id) noexcept {
    if (resource_id != 0 && resource_id < emitters_.size() && emitters_[resource_id].script_refs > 0) {
        --emitters_[resource_id].script_refs;
    }
}

void AudioEngine::explicit_destroy(uint32_t resource_id) noexcept {
    destroy_emitter(resource_id);
}

bool AudioEngine::is_alive(uint32_t resource_id) const noexcept {
    return resource_id != 0 && resource_id < emitters_.size() && emitters_[resource_id].alive;
}

} // namespace moonlite::audio
