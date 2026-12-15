#include "moonlite/audio/audio_output.hpp"

#include <algorithm>

#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
#include <SDL3/SDL.h>
#endif

namespace moonlite::audio {

#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
namespace {

constexpr size_t kAudioCallbackFrames = 1024;

void SDLCALL sdl_audio_stream_callback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                                       int /*total_amount*/) noexcept {
    auto* self = static_cast<NativeAudioOutput*>(userdata);
    if (!self || !stream || additional_amount <= 0) return;

    constexpr int kFrameBytes = static_cast<int>(2 * sizeof(float));
    float scratch[kAudioCallbackFrames * 2];
    int remaining = additional_amount;
    while (remaining >= kFrameBytes) {
        const int frames = std::min(remaining / kFrameBytes, static_cast<int>(kAudioCallbackFrames));
        self->pull(std::span<float>(scratch, static_cast<size_t>(frames) * 2));
        const int bytes = frames * kFrameBytes;
        if (!SDL_PutAudioStreamData(stream, scratch, bytes)) break;
        remaining -= bytes;
    }
}

} // namespace
#endif

NativeAudioOutput::~NativeAudioOutput() noexcept {
    close();
}

VoidResult NativeAudioOutput::open(AudioEngine& engine) noexcept {
    engine_ = &engine;
    if (stream_) return {};
#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
    if (!sdl_audio_inited_) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            return make_error(ErrorCode::InternalError, "SDL_InitSubSystem(AUDIO) failed");
        }
        sdl_audio_inited_ = true;
    }
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = 2;
    spec.freq = static_cast<int>(engine.sample_rate());
    SDL_AudioStream* stream =
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
                                  sdl_audio_stream_callback, this);
    if (!stream) {
        return make_error(ErrorCode::InternalError, "SDL_OpenAudioDeviceStream failed");
    }
    if (!SDL_ResumeAudioStreamDevice(stream)) {
        SDL_DestroyAudioStream(stream);
        return make_error(ErrorCode::InternalError, "SDL_ResumeAudioStreamDevice failed");
    }
    stream_ = stream;
    return {};
#else
    (void)engine;
    return make_error(ErrorCode::InternalError, "native audio output is not available on this target");
#endif
}

void NativeAudioOutput::close() noexcept {
#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
    if (stream_) {
        SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(stream_));
        stream_ = nullptr;
    }
    if (sdl_audio_inited_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_audio_inited_ = false;
    }
#else
    stream_ = nullptr;
#endif
}

size_t NativeAudioOutput::pull(std::span<float> out_interleaved_stereo) noexcept {
    const size_t frames = out_interleaved_stereo.size() / 2;
    if (frames == 0) return 0;
    const size_t samples = frames * 2;
    size_t read = 0;
    if (engine_) {
        read = engine_->output_ring().pop(std::span<float>(out_interleaved_stereo.data(), samples));
    }
    if (read < samples) {
        std::fill(out_interleaved_stereo.begin() + static_cast<std::ptrdiff_t>(read),
                  out_interleaved_stereo.begin() + static_cast<std::ptrdiff_t>(samples), 0.0f);
        underrun_frames_ += (samples - read) / 2;
    }
    frames_pulled_ += frames;
    return frames;
}

} // namespace moonlite::audio
