#include "moonlite/editor/asset_resolver.hpp"

namespace moonlite::editor {

void AssetResolver::bind(const std::string& guid, std::string_view vfs_path, AssetType type) noexcept {
    if (guid.empty() || vfs_path.empty()) return;
    ResolvedAsset record;
    record.guid = guid;
    record.vfs_path = std::string(vfs_path);
    record.type = type;
    if (auto it = records_.find(guid); it != records_.end() && it->second.type == type &&
        it->second.vfs_path == record.vfs_path) {
        record.runtime_id = it->second.runtime_id;
    }
    records_[guid] = std::move(record);
}

void AssetResolver::unbind(std::string_view guid) noexcept {
    records_.erase(std::string(guid));
}

bool AssetResolver::contains(std::string_view guid) const noexcept {
    return records_.find(std::string(guid)) != records_.end();
}

void AssetResolver::set_runtime_id(std::string_view guid, uint32_t runtime_id) noexcept {
    if (auto it = records_.find(std::string(guid)); it != records_.end()) {
        it->second.runtime_id = runtime_id;
    }
}

const ResolvedAsset* AssetResolver::find(std::string_view guid) const noexcept {
    const auto it = records_.find(std::string(guid));
    return it == records_.end() ? nullptr : &it->second;
}

std::string AssetResolver::path_for(std::string_view guid) const {
    const auto* rec = find(guid);
    return rec ? rec->vfs_path : std::string{};
}

void AssetResolver::clear() noexcept {
    records_.clear();
}

Result<uint32_t> AssetResolver::resolve_as(std::string_view guid, AssetType type, Loader& loader) noexcept {
    if (guid.empty()) return make_error(ErrorCode::InvalidArgument, "empty asset guid");
    auto it = records_.find(std::string(guid));
    if (it == records_.end()) {
        return make_error(ErrorCode::NotFound, "asset guid is not bound");
    }
    ResolvedAsset& record = it->second;
    if (record.type != type) {
        return make_error(ErrorCode::InvalidArgument, "asset guid type mismatch");
    }
    if (record.runtime_id != 0) return record.runtime_id;
    if (!loader) {
        return make_error(ErrorCode::UnsupportedVersion, "no asset loader registered");
    }
    auto loaded = loader(record.vfs_path, record.guid);
    if (!loaded) return loaded;
    record.runtime_id = *loaded;
    return record.runtime_id;
}

Result<uint32_t> AssetResolver::resolve_mesh(std::string_view guid) noexcept {
    return resolve_as(guid, AssetType::Mesh, mesh_loader_);
}

Result<uint32_t> AssetResolver::resolve_material(std::string_view guid) noexcept {
    return resolve_as(guid, AssetType::Material, material_loader_);
}

Result<uint32_t> AssetResolver::resolve_texture(std::string_view guid) noexcept {
    return resolve_as(guid, AssetType::Texture, texture_loader_);
}

} // namespace moonlite::editor
