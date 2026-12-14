#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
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

struct Hash256Hasher {
    size_t operator()(const Hash256& h) const noexcept {
        return static_cast<size_t>(fnv1a_64(std::as_bytes(std::span{h})));
    }
};

// Genuine single-chunk / streaming BLAKE3-256 cryptographic hash
// Used as content-addressed keys for .gpak chunks & OPFS caching.
Hash256 blake3_256(std::span<const std::byte> data) noexcept;

// Keyed BLAKE3-256 MAC (RFC-aligned BLAKE3 KEYED_HASH flag) for bytecode signature verification
Hash256 blake3_keyed_256(const Hash256& key, std::span<const std::byte> data) noexcept;

std::string hash_to_hex(const Hash256& h) noexcept;

inline Hash256 blake3_256(std::string_view sv) noexcept {
    return blake3_256(std::as_bytes(std::span{sv.data(), sv.size()}));
}

} // namespace moonlite
