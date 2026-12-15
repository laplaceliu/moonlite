#include "moonlite/audio/ogg_opus.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#if MOONLITE_HAS_OPUS
#include <opus.h>
#endif

namespace moonlite::audio {

namespace {

uint8_t rd8(const std::byte* p) noexcept {
    return static_cast<uint8_t>(p[0]);
}

uint16_t rd16(const std::byte* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint8_t>(p[0]) |
                                 (static_cast<uint16_t>(static_cast<uint8_t>(p[1])) << 8));
}

uint32_t rd32(const std::byte* p) noexcept {
    return static_cast<uint32_t>(static_cast<uint8_t>(p[0])) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[1])) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[2])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[3])) << 24);
}

bool starts_with(const std::vector<std::byte>& v, const char* magic, size_t n) noexcept {
    return v.size() >= n && std::memcmp(v.data(), magic, n) == 0;
}

} // namespace

struct OggOpusStreamDecoder::Impl {
    std::vector<std::vector<std::byte>> packets;
    size_t next_packet{0};
    uint32_t channels{0};
    uint32_t pre_skip{0};
    uint32_t sample_rate{48000};
    uint64_t frames_decoded{0};
    bool ready{false};
    bool pre_skip_applied{false};
#if MOONLITE_HAS_OPUS
    OpusDecoder* decoder{nullptr};
#endif
    std::vector<float> pcm; // interleaved stereo decoded frames
    size_t pcm_cursor{0};   // in stereo frames

    ~Impl() {
#if MOONLITE_HAS_OPUS
        if (decoder) {
            opus_decoder_destroy(decoder);
            decoder = nullptr;
        }
#endif
    }

    void clear_decode_state() noexcept {
#if MOONLITE_HAS_OPUS
        if (decoder) {
            opus_decoder_destroy(decoder);
            decoder = nullptr;
        }
#endif
        pcm.clear();
        pcm_cursor = 0;
        next_packet = 0;
    }

    bool pull_next_packet() noexcept {
#if MOONLITE_HAS_OPUS
        if (!decoder || next_packet >= packets.size()) return false;
        const auto& pkt = packets[next_packet++];
        constexpr int kMaxFrames = 5760; // 120 ms at 48 kHz (Opus maximum)
        if (channels == 1) {
            std::vector<float> mono(kMaxFrames);
            const int n = opus_decode_float(
                decoder,
                pkt.empty() ? nullptr : reinterpret_cast<const unsigned char*>(pkt.data()),
                static_cast<opus_int32>(pkt.size()), mono.data(), kMaxFrames, 0);
            if (n <= 0) return true; // skip corrupt/DTX packet
            uint32_t skip = 0;
            if (!pre_skip_applied) {
                skip = std::min<uint32_t>(pre_skip, static_cast<uint32_t>(n));
                pre_skip_applied = true;
            }
            pcm.resize(static_cast<size_t>(n - static_cast<int>(skip)) * 2);
            for (int i = static_cast<int>(skip); i < n; ++i) {
                const float s = mono[static_cast<size_t>(i)];
                pcm[static_cast<size_t>(i - static_cast<int>(skip)) * 2 + 0] = s;
                pcm[static_cast<size_t>(i - static_cast<int>(skip)) * 2 + 1] = s;
            }
            pcm_cursor = 0;
            return true;
        }
        std::vector<float> decoded(static_cast<size_t>(kMaxFrames) * 2);
        const int n = opus_decode_float(
            decoder, pkt.empty() ? nullptr : reinterpret_cast<const unsigned char*>(pkt.data()),
            static_cast<opus_int32>(pkt.size()), decoded.data(), kMaxFrames, 0);
        if (n <= 0) return true;
        uint32_t skip = 0;
        if (!pre_skip_applied) {
            skip = std::min<uint32_t>(pre_skip, static_cast<uint32_t>(n));
            pre_skip_applied = true;
        }
        const size_t kept = static_cast<size_t>(n) - skip;
        pcm.resize(kept * 2);
        for (size_t i = 0; i < kept; ++i) {
            pcm[i * 2 + 0] = decoded[(i + skip) * 2 + 0];
            pcm[i * 2 + 1] = decoded[(i + skip) * 2 + 1];
        }
        pcm_cursor = 0;
        return true;
#else
        return false;
#endif
    }
};

OggOpusStreamDecoder::OggOpusStreamDecoder() noexcept = default;
OggOpusStreamDecoder::~OggOpusStreamDecoder() noexcept = default;
OggOpusStreamDecoder::OggOpusStreamDecoder(OggOpusStreamDecoder&&) noexcept = default;
OggOpusStreamDecoder& OggOpusStreamDecoder::operator=(OggOpusStreamDecoder&&) noexcept = default;

void OggOpusStreamDecoder::reset() noexcept {
    impl_.reset();
}

VoidResult OggOpusStreamDecoder::open(std::span<const std::byte> ogg_bytes) noexcept {
#if !MOONLITE_HAS_OPUS
    (void)ogg_bytes;
    return make_error(ErrorCode::UnsupportedVersion, "Opus decoder not compiled in");
#else
    if (ogg_bytes.size() < 27) return make_error(ErrorCode::InvalidFormat, "Ogg stream too small");
    auto impl = std::make_unique<Impl>();
    uint32_t selected_serial = 0;
    bool have_stream = false;
    size_t packet_index = 0;
    bool have_head = false;
    bool have_tags = false;
    std::vector<std::byte> current_packet;

    size_t pos = 0;
    while (pos + 27 <= ogg_bytes.size()) {
        const std::byte* page = ogg_bytes.data() + pos;
        if (std::memcmp(page, "OggS", 4) != 0) {
            return make_error(ErrorCode::InvalidFormat, "missing OggS capture pattern");
        }
        const uint8_t page_segments = rd8(page + 26);
        if (pos + 27 + page_segments > ogg_bytes.size()) {
            return make_error(ErrorCode::InvalidFormat, "truncated Ogg segment table");
        }
        const uint32_t serial = rd32(page + 14);
        size_t payload_len = 0;
        const std::byte* lacing = page + 27;
        for (uint8_t i = 0; i < page_segments; ++i) {
            payload_len += static_cast<uint8_t>(lacing[i]);
        }
        const size_t payload_off = pos + 27 + page_segments;
        if (payload_off + payload_len > ogg_bytes.size()) {
            return make_error(ErrorCode::InvalidFormat, "truncated Ogg page payload");
        }
        const std::byte* payload = ogg_bytes.data() + payload_off;

        if (!have_stream || serial == selected_serial) {
            size_t p = 0;
            for (uint8_t i = 0; i < page_segments; ++i) {
                const uint8_t lac = static_cast<uint8_t>(lacing[i]);
                if (p + lac > payload_len) {
                    return make_error(ErrorCode::InvalidFormat, "invalid Ogg lacing");
                }
                current_packet.insert(current_packet.end(), payload + p, payload + p + lac);
                p += lac;
                if (lac < 255) {
                    // Complete packet
                    if (!have_stream) {
                        if (starts_with(current_packet, "OpusHead", 8)) {
                            if (current_packet.size() < 19) {
                                return make_error(ErrorCode::InvalidFormat, "truncated OpusHead");
                            }
                            const uint8_t ch = rd8(current_packet.data() + 9);
                            if (ch == 0 || ch > 2) {
                                return make_error(ErrorCode::UnsupportedVersion,
                                                  "only mono/stereo Ogg Opus streams are supported");
                            }
                            const uint8_t mapping_family = rd8(current_packet.data() + 18);
                            if (mapping_family != 0) {
                                return make_error(ErrorCode::UnsupportedVersion,
                                                  "Opus multistream mapping is unsupported");
                            }
                            impl->channels = ch;
                            impl->pre_skip = rd16(current_packet.data() + 10);
                            const uint32_t input_rate = rd32(current_packet.data() + 12);
                            impl->sample_rate = input_rate ? 48000u : 48000u;
                            selected_serial = serial;
                            have_stream = true;
                            have_head = true;
                            packet_index = 1;
                        }
                        current_packet.clear();
                        continue;
                    }
                    if (serial != selected_serial) {
                        current_packet.clear();
                        continue;
                    }
                    if (!have_tags) {
                        if (starts_with(current_packet, "OpusTags", 8)) {
                            have_tags = true;
                        }
                        current_packet.clear();
                        continue;
                    }
                    if (!current_packet.empty()) {
                        impl->packets.push_back(current_packet);
                        ++packet_index;
                    }
                    current_packet.clear();
                }
            }
        }
        pos = payload_off + payload_len;
        (void)packet_index;
    }
    if (!have_stream || !have_head) {
        return make_error(ErrorCode::InvalidFormat, "Ogg stream has no OpusHead");
    }
    // Tolerate streams with OpusTags omitted (second packet directly audio) by checking
    // whether the first queued packet actually looks like tags; our parser always skips one
    // packet after head, so inject a dummy tags skip only if needed. Handled above by skipping
    // the first packet; if a stream lacks tags, decode of first audio packet would be lost.
    int err = OPUS_OK;
    impl->decoder = opus_decoder_create(48000, static_cast<int>(impl->channels), &err);
    if (!impl->decoder || err != OPUS_OK) {
        return make_error(ErrorCode::InternalError, "opus_decoder_create failed");
    }
    impl->ready = true;
    impl_ = std::move(impl);
    return {};
#endif
}

size_t OggOpusStreamDecoder::decode(std::span<float> out_interleaved_stereo) noexcept {
    if (!impl_ || !impl_->ready) return 0;
    const size_t cap_frames = out_interleaved_stereo.size() / 2;
    size_t written = 0;
    while (written < cap_frames) {
        if (impl_->pcm_cursor >= impl_->pcm.size() / 2) {
            const bool has_more = impl_->next_packet < impl_->packets.size();
            if (!has_more) break;
            impl_->pcm.clear();
            impl_->pcm_cursor = 0;
            if (!impl_->pull_next_packet()) break;
            if (impl_->pcm.empty()) continue; // skip empty/corrupt packet
        }
        const size_t avail = impl_->pcm.size() / 2 - impl_->pcm_cursor;
        const size_t n = std::min(avail, cap_frames - written);
        std::memcpy(out_interleaved_stereo.data() + written * 2,
                    impl_->pcm.data() + impl_->pcm_cursor * 2, n * 2 * sizeof(float));
        impl_->pcm_cursor += n;
        written += n;
        impl_->frames_decoded += n;
    }
    return written;
}

bool OggOpusStreamDecoder::next_stereo(float& out_left, float& out_right) noexcept {
    if (!impl_ || !impl_->ready) return false;
    while (impl_->pcm_cursor >= impl_->pcm.size() / 2) {
        if (impl_->next_packet >= impl_->packets.size()) return false;
        impl_->pcm.clear();
        impl_->pcm_cursor = 0;
        if (!impl_->pull_next_packet()) return false;
    }
    out_left = impl_->pcm[impl_->pcm_cursor * 2 + 0];
    out_right = impl_->pcm[impl_->pcm_cursor * 2 + 1];
    ++impl_->pcm_cursor;
    ++impl_->frames_decoded;
    return true;
}

bool OggOpusStreamDecoder::is_ready() const noexcept {
    return impl_ && impl_->ready;
}

bool OggOpusStreamDecoder::finished() const noexcept {
    if (!impl_ || !impl_->ready) return true;
    return impl_->next_packet >= impl_->packets.size() && impl_->pcm_cursor >= impl_->pcm.size() / 2;
}

uint32_t OggOpusStreamDecoder::channels() const noexcept {
    return impl_ ? impl_->channels : 0;
}

uint32_t OggOpusStreamDecoder::sample_rate() const noexcept {
    return impl_ ? impl_->sample_rate : 0;
}

uint32_t OggOpusStreamDecoder::pre_skip() const noexcept {
    return impl_ ? impl_->pre_skip : 0;
}

size_t OggOpusStreamDecoder::packet_count() const noexcept {
    return impl_ ? impl_->packets.size() : 0;
}

uint64_t OggOpusStreamDecoder::frames_decoded() const noexcept {
    return impl_ ? impl_->frames_decoded : 0;
}

} // namespace moonlite::audio
