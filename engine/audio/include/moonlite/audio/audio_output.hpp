#pragma once

#include "moonlite/audio/audio_engine.hpp"
#include "moonlite/core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace moonlite::audio {

// Native desktop playback sink. On desktop builds it opens an SDL3 audio stream and pulls
// interleaved stereo F32 frames directly from AudioEngine's lock-free SPSC ring buffer
// (shared with the browser AudioWorklet path). `pull()` is also usable without a device for
// deterministic tests / offline capture.
class NativeAudioOutput {
public:
    NativeAudioOutput() noexcept = default;
    ~NativeAudioOutput() noexcept;

    NativeAudioOutput(const NativeAudioOutput&) = delete;
    NativeAudioOutput& operator=(const NativeAudioOutput&) = delete;

    void attach(AudioEngine& engine) noexcept { engine_ = &engine; }
    VoidResult open(AudioEngine& engine) noexcept;
    void close() noexcept;

    bool is_open() const noexcept { return stream_ != nullptr; }

    // Drain ring into interleaved stereo floats, zero-filling any underrun remainder.
    // Returns the number of frames written (out.size() / 2 rounded down).
    size_t pull(std::span<float> out_interleaved_stereo) noexcept;

    uint64_t frames_pulled() const noexcept { return frames_pulled_; }
    uint64_t underrun_frames() const noexcept { return underrun_frames_; }

private:
    AudioEngine* engine_{nullptr};
    void* stream_{nullptr};
#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
    bool sdl_audio_inited_{false};
#endif
    uint64_t frames_pulled_{0};
    uint64_t underrun_frames_{0};
};

} // namespace moonlite::audio
