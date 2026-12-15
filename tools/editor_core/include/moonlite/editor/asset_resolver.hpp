#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/runtime/asset_manager.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace moonlite::editor {

struct ResolvedAsset {
    std::string guid;
    std::string vfs_path;
    AssetType type{AssetType::Mesh};
    uint32_t runtime_id{0};
};

// Worker-side GUID -> VFS path / runtime handle resolver. Renderer/Forge push `.meta`
// bindings over `asset.bind`; the loader callbacks are provided by StudioRuntime so
// mesh/material/texture assets are decoded and registered lazily on first scene use.
class AssetResolver {
public:
    using Loader = std::function<Result<uint32_t>(std::string_view vfs_path, std::string_view guid)>;

    void bind(const std::string& guid, std::string_view vfs_path, AssetType type) noexcept;
    void unbind(std::string_view guid) noexcept;
    bool contains(std::string_view guid) const noexcept;
    void set_runtime_id(std::string_view guid, uint32_t runtime_id) noexcept;
    const ResolvedAsset* find(std::string_view guid) const noexcept;
    std::string path_for(std::string_view guid) const;
    void clear() noexcept;

    void set_mesh_loader(Loader loader) noexcept { mesh_loader_ = std::move(loader); }
    void set_material_loader(Loader loader) noexcept { material_loader_ = std::move(loader); }
    void set_texture_loader(Loader loader) noexcept { texture_loader_ = std::move(loader); }

    Result<uint32_t> resolve_mesh(std::string_view guid) noexcept;
    Result<uint32_t> resolve_material(std::string_view guid) noexcept;
    Result<uint32_t> resolve_texture(std::string_view guid) noexcept;
    uint32_t fallback_mesh_id(uint32_t legacy_id) noexcept { return legacy_id; }

    size_t size() const noexcept { return records_.size(); }

private:
    Result<uint32_t> resolve_as(std::string_view guid, AssetType type, Loader& loader) noexcept;

    std::unordered_map<std::string, ResolvedAsset> records_;
    Loader mesh_loader_;
    Loader material_loader_;
    Loader texture_loader_;
};

} // namespace moonlite::editor
