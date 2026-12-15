#pragma once

#include "moonlite/audio/ogg_opus.hpp"
#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/script/resource_handle.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::audio {

enum class AudioBus : uint8_t {
    Master = 0,
    Sfx = 1,
    Bgm = 2,
    Voice = 3,
};

struct AudioClipAsset {
    uint32_t sample_rate{48000};
    uint16_t channels{1};
    std::vector<float> samples; // Normalized [-1, 1] mono or interleaved stereo

    static Result<AudioClipAsset> decode_wav(std::span<const std::byte> wav_bytes) noexcept;
    // Decodes an entire Ogg/Opus stream into interleaved float PCM using OggOpusStreamDecoder.
    static Result<AudioClipAsset> decode_ogg_opus(std::span<const std::byte> ogg_bytes) noexcept;
    static std::vector<std::byte> encode_wav(std::span<const int16_t> pcm,
                                             uint32_t sample_rate = 48000,
                                             uint16_t channels = 1) noexcept;
};

// Lock-free SPSC ring buffer compatible with AudioWorklet + SharedArrayBuffer (engine_design.md §4.3)
template <size_t CapacitySamples>
class SpscAudioRingBuffer {
    static_assert((CapacitySamples & (CapacitySamples - 1)) == 0, "CapacitySamples must be power of two");

public:
    size_t push(std::span<const float> samples) noexcept {
        const size_t w = write_idx_.load(std::memory_order_relaxed);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        const size_t avail = CapacitySamples - (w - r);
        const size_t n = samples.size() < avail ? samples.size() : avail;
        for (size_t i = 0; i < n; ++i) {
            buffer_[(w + i) & (CapacitySamples - 1)] = samples[i];
        }
        write_idx_.store(w + n, std::memory_order_release);
        return n;
    }

    size_t pop(std::span<float> out) noexcept {
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t avail = w - r;
        const size_t n = out.size() < avail ? out.size() : avail;
        for (size_t i = 0; i < n; ++i) {
            out[i] = buffer_[(r + i) & (CapacitySamples - 1)];
        }
        read_idx_.store(r + n, std::memory_order_release);
        return n;
    }

    size_t readable() const noexcept {
        return write_idx_.load(std::memory_order_acquire) - read_idx_.load(std::memory_order_acquire);
    }

    const float* raw_buffer() const noexcept { return buffer_; }
    size_t capacity() const noexcept { return CapacitySamples; }

private:
    float buffer_[CapacitySamples]{};
    alignas(64) std::atomic<size_t> write_idx_{0};
    alignas(64) std::atomic<size_t> read_idx_{0};
};

// Streaming 4-bit IMA-ADPCM chunked decoder: decodes one small nibble window at a time
// so long music streams incrementally without materializing whole tracks on the heap.
class AudioStreamDecoder {
public:
    static std::vector<std::byte> encode_ima_adpcm(std::span<const int16_t> mono_pcm) noexcept;

    void reset(std::vector<std::byte> encoded_stream, bool loop = true) noexcept;
    float next_sample() noexcept;
    bool finished() const noexcept { return !loop_ && cursor_nibble_ >= total_nibbles_; }
    size_t compressed_bytes() const noexcept { return data_.size(); }

private:
    std::vector<std::byte> data_;
    size_t cursor_nibble_{0};
    size_t total_nibbles_{0};
    int32_t predictor_{0};
    int32_t step_index_{0};
    bool loop_{true};
};

struct SpatialListener {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};
};

struct SoundEmitterDesc {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 direction{0.0f, 0.0f, 1.0f};
    float min_distance{1.0f};
    float max_distance{50.0f};
    float inner_cone_cos{0.866f}; // 30 deg
    float outer_cone_cos{0.0f};   // 90 deg
    float outer_cone_gain{0.25f};
    float reverb_send{0.15f};
    float gain{1.0f};
    float frequency_hz{440.0f}; // Fallback synth / test tone when streaming=false & clip_id=0
    bool streaming{false};
    AudioBus bus{AudioBus::Sfx};
    uint32_t clip_id{0};        // >0 => plays registered AudioClipAsset
    bool loop_clip{false};
};

// Spatial 3D Audio Engine with AudioWorklet ring bridge, WAV clips, IMA-ADPCM streaming, AudioBuses, cone attenuation & reverb
class AudioEngine : public script::ResourceHandleTarget {
public:
    explicit AudioEngine(uint32_t sample_rate = 48000) noexcept : sample_rate_(sample_rate) {
        emitters_.emplace_back(); // slot 0 is the invalid sentinel
    }

    uint32_t sample_rate() const noexcept { return sample_rate_; }
    uint32_t mix_buffer_frames(double dt_seconds) const noexcept {
        if (dt_seconds <= 0.0) return 0;
        const double frames = dt_seconds * static_cast<double>(sample_rate_) + 0.5;
        return frames > 4096.0 ? 4096u : static_cast<uint32_t>(frames);
    }

    bool register_web_audioworklet() noexcept;

    uint32_t register_clip(AudioClipAsset clip) noexcept;
    uint32_t play_one_shot(uint32_t clip_id, const Vec3& position, float gain = 1.0f, AudioBus bus = AudioBus::Sfx) noexcept;

    void set_bus_volume(AudioBus bus, float volume) noexcept;
    void set_bus_muted(AudioBus bus, bool muted) noexcept;
    float bus_volume(AudioBus bus) const noexcept;

    uint32_t create_emitter(const SoundEmitterDesc& desc) noexcept;
    // Emitter that expires automatically after `duration_sec` of mixing (one-shot synth tones)
    uint32_t create_timed_emitter(const SoundEmitterDesc& desc, float duration_sec) noexcept;
    uint32_t create_streaming_emitter(SoundEmitterDesc desc,
                                      std::vector<std::byte> encoded_adpcm,
                                      bool loop = true) noexcept;
    // Streaming Ogg/Opus emitter: packets are decoded on demand by the mixer (no whole-track PCM).
    uint32_t create_opus_stream_emitter(SoundEmitterDesc desc,
                                        std::span<const std::byte> ogg_bytes,
                                        bool loop = false) noexcept;
    void destroy_emitter(uint32_t id) noexcept;
    void set_listener(const SpatialListener& listener) noexcept { listener_ = listener; }

    // Compute spatial gain & stereo pan for an emitter
    static void compute_spatial_gains(const SpatialListener& listener,
                                      const SoundEmitterDesc& emitter,
                                      float& out_left,
                                      float& out_right) noexcept;

    // Mix `frame_count` stereo frames into `out_interleaved` and push to SAB / WebAudio ring
    void mix_and_submit(std::span<float> out_interleaved_stereo) noexcept;

    SpscAudioRingBuffer<16384>& output_ring() noexcept { return ring_; }
    size_t emitter_count() const noexcept {
        size_t n = 0;
        for (const auto& e : emitters_) if (e.alive) ++n;
        return n;
    }

    // script::ResourceHandleTarget
    void add_script_ref(uint32_t resource_id) noexcept override;
    void release_script_ref(uint32_t resource_id) noexcept override;
    void explicit_destroy(uint32_t resource_id) noexcept override;
    bool is_alive(uint32_t resource_id) const noexcept override;

private:
    struct EmitterSlot {
        SoundEmitterDesc desc;
        double phase{0.0};
        size_t clip_cursor{0};
        AudioStreamDecoder stream;
        OggOpusStreamDecoder opus_stream;
        std::vector<std::byte> opus_bytes;
        bool opus_loop{false};
        bool alive{false};
        uint32_t script_refs{0};
        float remaining_sec{0.0f}; // <= 0 => unlimited
    };

    float effective_bus_gain(AudioBus bus) const noexcept;

    uint32_t sample_rate_{48000};
    SpatialListener listener_{};
    std::array<float, 4> bus_volumes_{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<bool, 4> bus_muted_{false, false, false, false};
    std::vector<AudioClipAsset> clips_{AudioClipAsset{}}; // 0 = invalid
    std::vector<EmitterSlot> emitters_{};
    SpscAudioRingBuffer<16384> ring_;
    float reverb_delay_[4096]{};
    size_t reverb_cursor_{0};
};

} // namespace moonlite::audio
