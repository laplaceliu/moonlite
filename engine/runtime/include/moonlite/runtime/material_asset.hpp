#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/rhi_device.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite {

// Binary ".mat" material asset (magic "MMAT"). Shared by the runtime and Forge so that
// hot-reloaded material files and editor-authored documents use one on-disk model.
struct MaterialAssetDoc {
    static constexpr uint32_t kMagic = 0x54414D4Du; // "MMAT"
    static constexpr uint32_t kVersion = 2u;

    std::string name{"DefaultPbr"};
    float base_color[4]{0.8f, 0.8f, 0.8f, 1.0f};
    float roughness{0.4f};
    float metallic{0.0f};
    float ao{1.0f};
    std::string albedo_ktx2_path;
    std::string normal_ktx2_path;
    std::string metallic_roughness_ktx2_path;
    std::string ao_ktx2_path;
    float normal_scale{1.0f};

    Result<std::vector<std::byte>> serialize() const noexcept;
    static Result<MaterialAssetDoc> deserialize(std::span<const std::byte> data) noexcept;
};

// Name -> renderer material slot registry with lazy ".mat" loading from the VFS.
// Material ids are stable so scene templates and MeshRenderer components can reference them;
// reloading a ".mat" re-applies the document to the same slot and is visible immediately.
class MaterialRegistry {
public:
    static constexpr uint32_t kFirstId = 2; // 0/1 are renderer built-in defaults

    MaterialRegistry(Vfs& vfs, render::ForwardPlusRenderer& renderer, rhi::RhiDevice& rhi) noexcept
        : vfs_(vfs), renderer_(renderer), rhi_(rhi) {}

    static std::string vfs_path_for(std::string_view name) noexcept;

    // Returns the material id for `name`, loading "materials/<name>.mat" on first use.
    // Unknown files still yield a valid id backed by a default PBR material.
    uint32_t resolve(std::string_view name) noexcept;
    // Resolves a material by explicit VFS path (used by GUID asset references).
    uint32_t resolve_path(std::string_view vfs_path) noexcept;

    // 0 when the name has never been resolved.
    uint32_t find(std::string_view name) const noexcept;

    bool apply(uint32_t id, const MaterialAssetDoc& doc) noexcept;

    // Re-reads the ".mat" file backing `name` (or `vfs_path`) and re-applies it.
    bool reload_name(std::string_view name) noexcept;
    bool reload_path(std::string_view vfs_path) noexcept;

    uint32_t id_for_path(std::string_view vfs_path) const noexcept;
    const std::string& name_of(uint32_t id) const noexcept;
    size_t count() const noexcept { return ids_.size(); }

private:
    bool load_and_apply(uint32_t id, std::string_view vfs_path) noexcept;

    Vfs& vfs_;
    render::ForwardPlusRenderer& renderer_;
    rhi::RhiDevice& rhi_;

    std::unordered_map<std::string, uint32_t> ids_;
    std::unordered_map<std::string, uint32_t> path_to_id_;
    std::unordered_map<std::string, uint32_t> texture_ids_;
    std::vector<std::string> id_to_name_{"", ""};
    uint32_t next_id_{kFirstId};
};

} // namespace moonlite
