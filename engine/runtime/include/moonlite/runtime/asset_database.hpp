#pragma once

#include "moonlite/core/error.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::asset {

// Stable 128-bit asset identifier stored in `.meta` sidecars (32 lowercase hex chars).
inline constexpr size_t kAssetGuidHexLength = 32;
inline constexpr size_t kBlake3HexLength = 64;

struct AssetGuid {
    std::string hex;

    bool valid() const noexcept;
    bool operator==(const AssetGuid& o) const noexcept { return hex == o.hex; }
    static AssetGuid generate(std::string_view seed = {}) noexcept;
    static AssetGuid from_path(std::string_view path) noexcept;
};

bool is_valid_asset_guid(std::string_view hex) noexcept;

// `.meta` sidecar document (see design §4.10.2). Kept free of file IO so it can be
// shared between native Forge services and the browser/Worker build.
struct AssetRecord {
    static constexpr uint32_t kFormatVersion = 1;

    uint32_t format_version{kFormatVersion};
    std::string guid;
    std::string type;
    std::string blake3;
    std::string source;
    std::vector<std::string> dependencies;
    std::string importer{"forge"};
    std::string importer_version{"0.1"};
    std::string import_compression{"none"};
    bool import_generate_mips{true};
    std::string import_oriented{"none"};
    std::string thumbnail;

    std::string serialize_json() const;
    static Result<AssetRecord> parse_json(std::string_view json) noexcept;

    bool valid() const noexcept { return is_valid_asset_guid(guid); }
};

std::string asset_type_from_path(std::string_view path) noexcept;
std::string asset_blake3_hex(std::span<const std::byte> data) noexcept;
std::string asset_blake3_hex(std::string_view text) noexcept;
std::string meta_path_for(std::string_view asset_path);
std::string thumbnail_vfs_path(std::string_view guid) noexcept;

} // namespace moonlite::asset
