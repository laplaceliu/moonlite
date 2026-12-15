#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/runtime/material_asset.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::forge {

struct GltfImportSummary {
    uint32_t meshes_exported{0};
    uint32_t animations_exported{0};
    uint32_t textures_exported{0};
    uint32_t materials_exported{0};
    std::vector<std::string> output_files;
};

// Imports a .gltf / .glb file via cgltf + meshoptimizer, generating:
// - .mesh (quantized vertices, meshopt cache/overdraw/fetch optimization, auto LOD0..LOD2)
// - .anim (snorm16 compressed quaternion + vec3 curves)
// - .ktx2 (mipmapped Zstd-supercompressed KTX2 v2.0 textures, optional BC7/ASTC blocks)
// - .mat  (MaterialAssetDoc v2 with baseColor / normal / metallicRoughness / AO texture slots)
Result<GltfImportSummary> import_gltf_to_dir(
    std::string_view gltf_path, std::string_view out_dir,
    render::Ktx2Compression compression = render::Ktx2Compression::None) noexcept;

} // namespace moonlite::forge
