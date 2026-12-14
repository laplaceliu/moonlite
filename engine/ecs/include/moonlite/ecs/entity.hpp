#pragma once

#include <cstdint>

namespace moonlite {

// 32-bit algebraic EntityId compatible with Luau tagged lightuserdata on WASM32.
// 20-bit index (up to ~1M concurrent entities) + 12-bit generation (1..4095).
// Generation 0 is reserved as null/invalid.
// After 4095 reuses, a slot is permanently quarantined (never wraps around).
struct EntityId {
    static constexpr uint32_t kIndexBits = 20;
    static constexpr uint32_t kGenBits = 12;
    static constexpr uint32_t kIndexMask = (1u << kIndexBits) - 1u;
    static constexpr uint32_t kMaxGen = (1u << kGenBits) - 1u; // 4095

    uint32_t index : kIndexBits {0};
    uint32_t gen : kGenBits {0};

    constexpr bool is_null() const noexcept { return gen == 0; }
    constexpr explicit operator bool() const noexcept { return gen != 0; }

    static constexpr EntityId null() noexcept { return EntityId{0, 0}; }

    static constexpr EntityId from_bits(uintptr_t b) noexcept {
        return EntityId{
            static_cast<uint32_t>(b & kIndexMask),
            static_cast<uint32_t>((b >> kIndexBits) & kMaxGen),
        };
    }

    constexpr uintptr_t to_bits() const noexcept {
        return static_cast<uintptr_t>(index) | (static_cast<uintptr_t>(gen) << kIndexBits);
    }

    constexpr bool operator==(const EntityId& o) const noexcept {
        return index == o.index && gen == o.gen;
    }
};

static_assert(sizeof(EntityId) == 4);

} // namespace moonlite
