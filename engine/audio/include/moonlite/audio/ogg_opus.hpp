#pragma once

#include "moonlite/core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace moonlite::audio {

// Streaming Ogg/Opus decoder: demuxes Ogg pages into Opus packets and decodes
// interleaved stereo F32 frames on demand (no whole-track PCM materialization).
class OggOpusStreamDecoder {
public:
    OggOpusStreamDecoder() noexcept;
    ~OggOpusStreamDecoder();

    OggOpusStreamDecoder(const OggOpusStreamDecoder&) = delete;
    OggOpusStreamDecoder& operator=(const OggOpusStreamDecoder&) = delete;
    OggOpusStreamDecoder(OggOpusStreamDecoder&&) noexcept;
    OggOpusStreamDecoder& operator=(OggOpusStreamDecoder&&) noexcept;

    // Parses Ogg pages, validates OpusHead/OpusTags, allocates the Opus decoder.
    VoidResult open(std::span<const std::byte> ogg_bytes) noexcept;
    void reset() noexcept;

    // Writes up to out.size()/2 interleaved stereo frames. Returns frames written;
    // 0 means end of stream or not initialized.
    size_t decode(std::span<float> out_interleaved_stereo) noexcept;

    // Returns the next stereo sample pair (for per-sample mixer integration).
    bool next_stereo(float& out_left, float& out_right) noexcept;

    bool is_ready() const noexcept;
    bool finished() const noexcept;
    uint32_t channels() const noexcept;
    uint32_t sample_rate() const noexcept;
    uint32_t pre_skip() const noexcept;
    size_t packet_count() const noexcept;
    uint64_t frames_decoded() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace moonlite::audio
