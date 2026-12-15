#include "moonlite/audio/audio_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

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

#if defined(__EMSCRIPTEN__)
EM_JS(int, ml_web_init_audioworklet, (int sample_rate), {
    if (typeof window === 'undefined' || typeof AudioContext === 'undefined' || typeof AudioWorkletNode === 'undefined') {
        return 0;
    }
    if (window.__moonliteWorkletRegistered) return 1;
    window.__moonliteWorkletRegistered = true;
    const workletCode =
        "class MoonLiteWorkletProcessor extends AudioWorkletProcessor {" +
        "  constructor() { super(); this.q = []; this.off = 0; this.port.onmessage = (e) => { if (e.data) this.q.push(e.data); }; }" +
        "  process(inputs, outputs) {" +
        "    const out = outputs[0]; if (!out || out.length < 2) return true;" +
        "    const L = out[0], R = out[1]; L.fill(0); R.fill(0);" +
        "    let fi = 0;" +
        "    while (fi < L.length && this.q.length > 0) {" +
        "      const buf = this.q[0];" +
        "      const avail = (buf.length - this.off) >> 1;" +
        "      const n = Math.min(L.length - fi, avail);" +
        "      for (let i = 0; i < n; ++i) { L[fi + i] = buf[this.off + i * 2]; R[fi + i] = buf[this.off + i * 2 + 1]; }" +
        "      fi += n; this.off += n * 2;" +
        "      if (this.off >= buf.length) { this.q.shift(); this.off = 0; }" +
        "    }" +
        "    return true;" +
        "  }" +
        "}" +
        "registerProcessor('moonlite-mixer', MoonLiteWorkletProcessor);";
    try {
        const ctx = new AudioContext({ sampleRate: sample_rate });
        const resumeCtx = () => { if (ctx.state === 'suspended') ctx.resume().catch(() => {}); };
        window.addEventListener('pointerdown', resumeCtx, { passive: true });
        window.addEventListener('keydown', resumeCtx, { passive: true });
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
});

EM_JS(void, ml_web_push_audio_chunk, (const float* ptr, int float_count), {
    if (typeof window === 'undefined' || !window.__moonliteAudioNode) return;
    const copy = new Float32Array(float_count);
    copy.set(HEAPF32.subarray(ptr >> 2, (ptr >> 2) + float_count));
    window.__moonliteAudioNode.port.postMessage(copy, [copy.buffer]);
});
#endif

Result<AudioClipAsset> AudioClipAsset::decode_wav(std::span<const std::byte> wav_bytes) noexcept {
    if (wav_bytes.size() < 44) {
        return make_error(ErrorCode::InvalidFormat, "WAV buffer too small");
    }
    auto rd16 = [&](size_t off) -> uint16_t {
        return static_cast<uint16_t>(uint8_t(wav_bytes[off]) | (uint8_t(wav_bytes[off + 1]) << 8));
    };
    auto rd32 = [&](size_t off) -> uint32_t {
        return uint32_t(uint8_t(wav_bytes[off])) |
               (uint32_t(uint8_t(wav_bytes[off + 1])) << 8) |
               (uint32_t(uint8_t(wav_bytes[off + 2])) << 16) |
               (uint32_t(uint8_t(wav_bytes[off + 3])) << 24);
    };
    if (std::memcmp(wav_bytes.data(), "RIFF", 4) != 0 || std::memcmp(wav_bytes.data() + 8, "WAVE", 4) != 0) {
        return make_error(ErrorCode::InvalidFormat, "invalid RIFF/WAVE signature");
    }

    AudioClipAsset clip;
    uint16_t bits_per_sample = 16;
    bool found_fmt = false;
    bool found_data = false;
    size_t pos = 12;
    while (pos + 8 <= wav_bytes.size()) {
        const uint32_t chunk_sz = rd32(pos + 4);
        const size_t data_off = pos + 8;
        if (data_off + chunk_sz > wav_bytes.size()) break;

        if (std::memcmp(wav_bytes.data() + pos, "fmt ", 4) == 0 && chunk_sz >= 16) {
            const uint16_t audio_fmt = rd16(data_off + 0);
            clip.channels = rd16(data_off + 2);
            clip.sample_rate = rd32(data_off + 4);
            bits_per_sample = rd16(data_off + 14);
            if (audio_fmt != 1 || bits_per_sample != 16 || (clip.channels != 1 && clip.channels != 2)) {
                return make_error(ErrorCode::UnsupportedVersion, "only PCM16 mono/stereo WAV supported");
            }
            found_fmt = true;
        } else if (std::memcmp(wav_bytes.data() + pos, "data", 4) == 0) {
            const size_t sample_count = chunk_sz / 2;
            clip.samples.resize(sample_count);
            for (size_t i = 0; i < sample_count; ++i) {
                const int16_t s = static_cast<int16_t>(rd16(data_off + i * 2));
                clip.samples[i] = static_cast<float>(s) / 32768.0f;
            }
            found_data = true;
            break;
        }
        pos = data_off + chunk_sz + (chunk_sz & 1u);
    }
    if (!found_fmt || !found_data) {
        return make_error(ErrorCode::InvalidFormat, "WAV missing fmt or data chunk");
    }
    return clip;
}

Result<AudioClipAsset> AudioClipAsset::decode_ogg_opus(std::span<const std::byte> ogg_bytes) noexcept {
    OggOpusStreamDecoder dec;
    if (auto r = dec.open(ogg_bytes); !r) return std::unexpected(r.error());
    AudioClipAsset clip;
    clip.sample_rate = dec.sample_rate();
    clip.channels = static_cast<uint16_t>(dec.channels() > 0 ? dec.channels() : 2);
    if (clip.channels == 1) {
        std::vector<float> block(2048 * 2);
        for (;;) {
            const size_t frames = dec.decode(block);
            if (frames == 0) break;
            for (size_t i = 0; i < frames; ++i) clip.samples.push_back(block[i * 2]);
        }
    } else {
        clip.channels = 2;
        std::vector<float> block(2048 * 2);
        for (;;) {
            const size_t frames = dec.decode(block);
            if (frames == 0) break;
            clip.samples.insert(clip.samples.end(), block.begin(),
                                block.begin() + static_cast<std::ptrdiff_t>(frames * 2));
        }
    }
    return clip;
}

std::vector<std::byte> AudioClipAsset::encode_wav(std::span<const int16_t> pcm,
                                                  uint32_t sample_rate,
                                                  uint16_t channels) noexcept {
    const uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
    const uint32_t riff_sz = 36u + data_bytes;
    const uint32_t byte_rate = sample_rate * channels * 2u;
    const uint16_t block_align = static_cast<uint16_t>(channels * 2u);
    std::vector<std::byte> out(44 + data_bytes);
    auto wr16 = [&](size_t off, uint16_t v) {
        out[off] = static_cast<std::byte>(v & 0xFF);
        out[off + 1] = static_cast<std::byte>((v >> 8) & 0xFF);
    };
    auto wr32 = [&](size_t off, uint32_t v) {
        for (int i = 0; i < 4; ++i) out[off + i] = static_cast<std::byte>((v >> (i * 8)) & 0xFF);
    };
    std::memcpy(out.data(), "RIFF", 4);
    wr32(4, riff_sz);
    std::memcpy(out.data() + 8, "WAVEfmt ", 8);
    wr32(16, 16u);
    wr16(20, 1u);
    wr16(22, channels);
    wr32(24, sample_rate);
    wr32(28, byte_rate);
    wr16(32, block_align);
    wr16(34, 16u);
    std::memcpy(out.data() + 36, "data", 4);
    wr32(40, data_bytes);
    if (data_bytes > 0) {
        std::memcpy(out.data() + 44, pcm.data(), data_bytes);
    }
    return out;
}

bool AudioEngine::register_web_audioworklet() noexcept {
#if defined(__EMSCRIPTEN__)
    return ml_web_init_audioworklet(static_cast<int>(sample_rate_)) != 0;
#else
    return false;
#endif
}

uint32_t AudioEngine::register_clip(AudioClipAsset clip) noexcept {
    const uint32_t id = static_cast<uint32_t>(clips_.size());
    clips_.push_back(std::move(clip));
    return id;
}

uint32_t AudioEngine::play_one_shot(uint32_t clip_id, const Vec3& position, float gain, AudioBus bus) noexcept {
    if (clip_id == 0 || clip_id >= clips_.size()) return 0;
    SoundEmitterDesc desc{};
    desc.position = position;
    desc.gain = gain;
    desc.bus = bus;
    desc.clip_id = clip_id;
    desc.loop_clip = false;
    return create_emitter(desc);
}

void AudioEngine::set_bus_volume(AudioBus bus, float volume) noexcept {
    const size_t idx = static_cast<size_t>(bus);
    if (idx < bus_volumes_.size()) bus_volumes_[idx] = std::clamp(volume, 0.0f, 2.0f);
}

void AudioEngine::set_bus_muted(AudioBus bus, bool muted) noexcept {
    const size_t idx = static_cast<size_t>(bus);
    if (idx < bus_muted_.size()) bus_muted_[idx] = muted;
}

float AudioEngine::bus_volume(AudioBus bus) const noexcept {
    const size_t idx = static_cast<size_t>(bus);
    return (idx < bus_volumes_.size()) ? bus_volumes_[idx] : 1.0f;
}

float AudioEngine::effective_bus_gain(AudioBus bus) const noexcept {
    if (bus_muted_[0]) return 0.0f;
    const size_t idx = static_cast<size_t>(bus);
    if (idx >= bus_volumes_.size() || bus_muted_[idx]) return 0.0f;
    return (idx == 0) ? bus_volumes_[0] : (bus_volumes_[0] * bus_volumes_[idx]);
}

uint32_t AudioEngine::create_emitter(const SoundEmitterDesc& desc) noexcept {
    const uint32_t id = static_cast<uint32_t>(emitters_.size());
    EmitterSlot slot;
    slot.desc = desc;
    slot.alive = true;
    emitters_.push_back(std::move(slot));
    return id;
}

uint32_t AudioEngine::create_timed_emitter(const SoundEmitterDesc& desc, float duration_sec) noexcept {
    const uint32_t id = static_cast<uint32_t>(emitters_.size());
    EmitterSlot slot;
    slot.desc = desc;
    slot.alive = true;
    slot.remaining_sec = duration_sec > 0.0f ? duration_sec : 0.0f;
    emitters_.push_back(std::move(slot));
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

uint32_t AudioEngine::create_opus_stream_emitter(SoundEmitterDesc desc,
                                                 std::span<const std::byte> ogg_bytes,
                                                 bool loop) noexcept {
    if (ogg_bytes.empty()) return 0;
    EmitterSlot slot;
    slot.desc = desc;
    slot.desc.streaming = true;
    slot.desc.loop_clip = loop;
    slot.opus_bytes.assign(ogg_bytes.begin(), ogg_bytes.end());
    if (auto r = slot.opus_stream.open(slot.opus_bytes); !r) return 0;
    if (slot.opus_stream.sample_rate() != sample_rate_) {
        // Mixer operates at the engine sample rate; keep the decoder's native 48 kHz stream
        // when rates match (the common case). Non-48k devices remain unsupported for now.
        if (sample_rate_ != 48000) return 0;
    }
    slot.opus_loop = loop;
    slot.alive = true;
    const uint32_t id = static_cast<uint32_t>(emitters_.size());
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
    const float frame_dt = static_cast<float>(inv_sr);

    for (size_t f = 0; f < frames; ++f) {
        float dry_l = 0.0f, dry_r = 0.0f, wet_send = 0.0f;
        for (size_t i = 1; i < emitters_.size(); ++i) {
            auto& e = emitters_[i];
            if (!e.alive) continue;
            if (e.remaining_sec > 0.0f) {
                e.remaining_sec -= frame_dt;
                if (e.remaining_sec <= 0.0f) {
                    e.alive = false;
                    continue;
                }
            }
            const float bg = effective_bus_gain(e.desc.bus);
            if (bg <= 1e-5f) continue;

            float gl = 0.0f, gr = 0.0f;
            compute_spatial_gains(listener_, e.desc, gl, gr);
            gl *= bg;
            gr *= bg;

            float sample = 0.0f;
            if (e.desc.clip_id > 0 && e.desc.clip_id < clips_.size()) {
                const auto& clip = clips_[e.desc.clip_id];
                if (clip.samples.empty()) {
                    e.alive = false;
                    continue;
                }
                if (e.clip_cursor >= clip.samples.size()) {
                    if (e.desc.loop_clip) {
                        e.clip_cursor = 0;
                    } else {
                        e.alive = false;
                        continue;
                    }
                }
                if (clip.channels == 2 && e.clip_cursor + 1 < clip.samples.size()) {
                    sample = 0.5f * (clip.samples[e.clip_cursor] + clip.samples[e.clip_cursor + 1]);
                    e.clip_cursor += 2;
                } else {
                    sample = clip.samples[e.clip_cursor++];
                }
            } else if (e.opus_stream.is_ready()) {
                float sl = 0.0f, sr = 0.0f;
                if (!e.opus_stream.next_stereo(sl, sr)) {
                    bool replayed = false;
                    if (e.opus_loop && !e.opus_bytes.empty()) {
                        e.opus_stream.reset();
                        if (e.opus_stream.open(e.opus_bytes).has_value()) {
                            replayed = e.opus_stream.next_stereo(sl, sr);
                        }
                    }
                    if (!replayed) {
                        e.alive = false;
                        continue;
                    }
                }
                sample = 0.5f * (sl + sr);
            } else if (e.desc.streaming) {
                sample = e.stream.next_sample();
                if (e.stream.finished()) e.alive = false;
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
#if defined(__EMSCRIPTEN__)
    if (!out_interleaved_stereo.empty()) {
        ml_web_push_audio_chunk(out_interleaved_stereo.data(), static_cast<int>(out_interleaved_stereo.size()));
    }
#endif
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
