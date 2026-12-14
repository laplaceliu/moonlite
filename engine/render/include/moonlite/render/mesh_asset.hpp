#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::render {

// Quantized vertex format for compact .mesh streaming (engine_design.md §4.3)
struct QuantizedVertex {
    int16_t pos[3]{0, 0, 0};     // quantized relative to AABB
    int16_t normal[3]{0, 0, 1};  // snorm16
    int16_t uv[2]{0, 0};         // unorm16
    uint8_t tangent_sign{0};
    uint8_t _pad{0};
};
static_assert(sizeof(QuantizedVertex) == 18);

struct MeshLod {
    uint32_t first_index{0};
    uint32_t index_count{0};
    float screen_size_threshold{0.0f};
};

struct MeshAsset {
    static constexpr uint32_t kMagic = 0x48534D4Du; // "MMSH"
    static constexpr uint32_t kVersion = 1;

    Aabb bounds{};
    std::vector<QuantizedVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<MeshLod> lods;

    static Result<std::vector<std::byte>> serialize(const MeshAsset& mesh) noexcept;
    static Result<MeshAsset> deserialize(std::span<const std::byte> data) noexcept;
    static MeshAsset make_unit_cube() noexcept;
};

} // namespace moonlite::render
