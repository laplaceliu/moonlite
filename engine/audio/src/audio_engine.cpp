#include "moonlite/audio/audio_engine.hpp"

#include <algorithm>
#include <cmath>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite::audio {

namespace {

constexpr int kIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
};

constexpr int kStepTable[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

} // namespace

std::vector<std::byte> AudioStreamDecoder::encode_ima_adpcm(std::span<const int16_t> mono_pcm) noexcept {
    std::vector<std::byte> out;
    out.reserve(4 + (mono_pcm.size() + 1) / 2);
    const uint32_t sample_count = static_cast<uint32_t>(mono_pcm.size());
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>((sample_count >> (i * 8)) & 0xFF));
    }

    int32_t predictor = 0;
    int32_t step_idx = 0;
    uint8_t packed = 0;
    for (size_t i = 0; i < mono_pcm.size(); ++i) {
        const int32_t sample = mono_pcm[i];
        int32_t step = kStepTable[step_idx];
        int32_t diff = sample - predictor;
        uint8_t nibble = 0;
        if (diff < 0) {
            nibble = 8;
            diff = -diff;
        }
        int32_t delta = step >> 3;
        if (diff >= step) { nibble |= 4; diff -= step; delta += step; }
        step >>= 1;
        if (diff >= step) { nibble |= 2; diff -= step; delta += step; }
        step >>= 1;
        if (diff >= step) { nibble |= 1; delta += step; }
        if (nibble & 8) predictor -= delta;
        else predictor += delta;
        predictor = std::clamp(predictor, -32768, 32767);
        step_idx = std::clamp(step_idx + kIndexTable[nibble], 0, 88);

        if ((i & 1u) == 0u) {
            packed = nibble;
        } else {
            packed |= static_cast<uint8_t>(nibble << 4);
            out.push_back(static_cast<std::byte>(packed));
            packed = 0;
        }
    }
    if ((mono_pcm.size() & 1u) != 0u) {
        out.push_back(static_cast<std::byte>(packed));
    }
    return out;
}

void AudioStreamDecoder::reset(std::vector<std::byte> encoded_stream, bool loop) noexcept {
    data_ = std::move(encoded_stream);
    loop_ = loop;
    cursor_nibble_ = 0;
    predictor_ = 0;
    step_index_ = 0;
    total_nibbles_ = 0;
    if (data_.size() >= 4) {
        total_nibbles_ =
            uint32_t(uint8_t(data_[0])) |
            (uint32_t(uint8_t(data_[1])) << 8) |
            (uint32_t(uint8_t(data_[2])) << 16) |
            (uint32_t(uint8_t(data_[3])) << 24);
        const size_t max_nibbles = (data_.size() - 4) * 2;
        if (total_nibbles_ > max_nibbles) total_nibbles_ = max_nibbles;
    }
}

float AudioStreamDecoder::next_sample() noexcept {
    if (total_nibbles_ == 0 || data_.size() <= 4) return 0.0f;
    if (cursor_nibble_ >= total_nibbles_) {
        if (!loop_) return 0.0f;
        cursor_nibble_ = 0;
        predictor_ = 0;
        step_index_ = 0;
    }
    const size_t byte_idx = 4 + (cursor_nibble_ >> 1);
    const uint8_t b = static_cast<uint8_t>(data_[byte_idx]);
    const uint8_t nibble = (cursor_nibble_ & 1u) ? (b >> 4) : (b & 0x0F);
    ++cursor_nibble_;

    const int32_t step = kStepTable[step_index_];
    int32_t delta = step >> 3;
    if (nibble & 4) delta += step;
    if (nibble & 2) delta += step >> 1;
    if (nibble & 1) delta += step >> 2;
    if (nibble & 8) predictor_ -= delta;
    else predictor_ += delta;
    predictor_ = std::clamp(predictor_, -32768, 32767);
    step_index_ = std::clamp(step_index_ + kIndexTable[nibble], 0, 88);
    return static_cast<float>(predictor_) / 32768.0f;
}

bool AudioEngine::register_web_audioworklet() noexcept {
#if defined(__EMSCRIPTEN__)
    const int ok = EM_ASM_INT({
        if (typeof window === 'undefined' || typeof AudioContext === 'undefined' || typeof AudioWorkletNode === 'undefined') {
            return 0;
        }
        if (window.__moonliteWorkletRegistered) return 1;
        window.__moonliteWorkletRegistered = true;
        const workletCode = `
            class MoonLiteWorkletProcessor extends AudioWorkletProcessor {
                process(inputs, outputs) {
                    const out = outputs[0];
                    if (out && out.length >= 2) {
                        out[0].fill(0);
                        out[1].fill(0);
                    }
                    return true;
                }
            }
            registerProcessor('moonlite-mixer', MoonLiteWorkletProcessor);
        `;
        try {
            const ctx = new AudioContext({ sampleRate: $0 });
            const blob = new Blob([workletCode], { type: 'application/javascript' });
            const url = URL.createObjectURL(blob);
            ctx.audioWorklet.addModule(url).then(() => {
                const node = new AudioWorkletNode(ctx, 'moonlite-mixer', { outputChannelCount: [2] });
                node.connect(ctx.destination);
                window.__moonliteAudioCtx = ctx;
                window.__moonliteAudioNode = node;
            }).catch(() => {});
            return 1;
        } catch (e) {
            return 0;
        }
    }, static_cast<int>(sample_rate_));
    return ok != 0;
#else
    return false;
#endif
}

uint32_t AudioEngine::create_emitter(const SoundEmitterDesc& desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(emitters_.size());
    emitters_.push_back(EmitterSlot{desc, 0.0, {}, true, 0});
    return id;
}

uint32_t AudioEngine::create_streaming_emitter(SoundEmitterDesc desc,
                                               std::vector<std::byte> encoded_adpcm,
                                               bool loop) noexcept {
    desc.streaming = true;
    const uint32_t id = static_cast<uint32_t>(emitters_.size());
    EmitterSlot slot;
    slot.desc = desc;
    slot.stream.reset(std::move(encoded_adpcm), loop);
    slot.alive = true;
    emitters_.push_back(std::move(slot));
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

            float sample = 0.0f;
            if (e.desc.streaming) {
                sample = e.stream.next_sample();
            } else {
                sample = static_cast<float>(std::sin(e.phase * 6.28318530718));
                e.phase += static_cast<double>(e.desc.frequency_hz) * inv_sr;
                if (e.phase >= 1.0) e.phase -= 1.0;
            }

            dry_l += sample * gl;
            dry_r += sample * gr;
            wet_send += sample * (gl + gr) * 0.5f * e.desc.reverb_send;
        }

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
