#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace moonlite {

constexpr uint64_t fnv1a_64(std::span<const std::byte> data) noexcept {
    uint64_t hash = 14695981039346656037ULL;
    for (std::byte b : data) {
        hash ^= static_cast<uint64_t>(b);
        hash *= 1099511628211ULL;
    }
    return hash;
}

constexpr uint64_t fnv1a_64(std::string_view sv) noexcept {
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : sv) {
        hash ^= static_cast<uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

using Hash256 = std::array<uint8_t, 32>;

// Genuine single-chunk / streaming BLAKE3-256 cryptographic hash
// Used as content-addressed keys for .gpak chunks & OPFS caching.
Hash256 blake3_256(std::span<const std::byte> data) noexcept;

inline Hash256 blake3_256(std::string_view sv) noexcept {
    return blake3_256(std::as_bytes(std::span{sv.data(), sv.size()}));
}

} // namespace moonlite
