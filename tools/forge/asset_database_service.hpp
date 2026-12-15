#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/runtime/asset_database.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::forge {

struct ImportedAsset {
    std::string path;       // workspace-relative or absolute generic path
    std::string guid;
    std::string thumbnail;  // workspace-relative thumbnail path ("" when not generated)
    std::string blake3;
};

struct AssetScanStats {
    size_t total{0};
    size_t created_meta{0};
    size_t updated_meta{0};
    std::vector<std::string> changed_guids;
};

// Native-only `.meta` sidecar database: scans a project directory, preserves stable GUIDs,
// maintains BLAKE3 content hashes, generates 128x128 PNG thumbnails and wraps glTF/PNG
// imports (see design §4.10).
class AssetDatabase {
public:
    explicit AssetDatabase(std::filesystem::path root) noexcept;

    const std::filesystem::path& root() const noexcept { return root_; }
    const asset::AssetRecord* find_by_guid(std::string_view guid) const noexcept;
    std::string path_for_guid(std::string_view guid) const;
    std::string guid_for_path(const std::filesystem::path& path) const;
    size_t record_count() const noexcept { return records_.size(); }
    const std::unordered_map<std::string, asset::AssetRecord>& records() const noexcept { return records_; }

    // Scans supported asset files under root: ensures `.meta`, refreshes changed hashes and
    // reports GUIDs whose content changed.
    AssetScanStats scan(bool generate_thumbnails = true) noexcept;

    // Ensures a `.meta` sidecar for one asset, preserving an existing GUID when present.
    bool ensure_meta(const std::filesystem::path& asset_path, bool generate_thumbnail = true) noexcept;

    // Recomputes BLAKE3 for an existing record; sets out_changed when content changed.
    bool refresh_asset(const std::filesystem::path& asset_path, bool* out_changed = nullptr) noexcept;

    // Import helpers (create `.meta` + 128x128 thumbnails for every output asset).
    Result<std::vector<ImportedAsset>> import_gltf(const std::filesystem::path& gltf_path,
                                                   const std::filesystem::path& out_dir,
                                                   render::Ktx2Compression compression =
                                                       render::Ktx2Compression::None) noexcept;
    Result<ImportedAsset> import_texture(const std::filesystem::path& image_path,
                                         const std::filesystem::path& out_dir,
                                         render::Ktx2Compression compression =
                                             render::Ktx2Compression::None) noexcept;

    const std::string& last_error() const noexcept { return last_error_; }

private:
    std::string relative_path(const std::filesystem::path& path) const;
    bool read_bytes(const std::filesystem::path& path, std::vector<std::byte>& out) const noexcept;
    bool write_bytes(const std::filesystem::path& path, std::span<const std::byte> data) const noexcept;
    bool write_meta_file(const std::filesystem::path& asset_path, const asset::AssetRecord& rec) const noexcept;
    bool ensure_meta_internal(const std::filesystem::path& asset_path, bool generate_thumbnail,
                              bool* created, bool* updated, bool* hash_changed) noexcept;
    bool ensure_thumbnail(const std::filesystem::path& asset_path, asset::AssetRecord& rec) noexcept;
    bool generate_swatch_thumbnail(const std::filesystem::path& thumb_path,
                                   std::string_view seed, std::string_view type) const noexcept;
    asset::AssetRecord* record_for_import(const std::filesystem::path& asset_path,
                                          std::string_view source,
                                          std::string_view compression);

    std::filesystem::path root_;
    std::unordered_map<std::string, asset::AssetRecord> records_; // guid -> record
    std::unordered_map<std::string, std::string> path_to_guid_;  // relative path -> guid
    std::unordered_map<std::string, std::string> guid_to_path_;  // guid -> relative path
    std::string last_error_;
};

} // namespace moonlite::forge
