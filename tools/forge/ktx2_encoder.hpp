#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/render/ktx2_asset.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::forge {

// Offline KTX2 encoder (mip generation + BC7 mode-6 / ASTC void-extent blocks + optional
// Zstd supercompression). Kept in the native-only Forge asset pipeline so the runtime
// renderer and moonlite_studio.wasm only link KTX2 parsing/decoding.
Result<std::vector<std::byte>> pack_rgba8_offline(
    uint32_t width,
    uint32_t height,
    std::span<const uint8_t> rgba,
    bool generate_mips = true,
    bool use_zstd = true,
    render::Ktx2Compression compression = render::Ktx2Compression::None) noexcept;

} // namespace moonlite::forge
