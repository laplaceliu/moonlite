#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite {

struct VfsStats {
    size_t mounted_packages{0};
    size_t overlay_files{0};
    size_t cache_hits{0};
    size_t cache_misses{0};
};

// Virtual File System with .gpak mounting, dev overlay (hot reload), and content-hash OPFS-like cache
class Vfs {
public:
    VoidResult mount_gpak(GpakPackage pkg) noexcept;
    VoidResult mount_gpak_file(std::string_view path) noexcept;
    void mount_host_root(std::string root_dir) noexcept;

    // Hot-reload / dev overlay file injection
    void put_overlay_file(std::string virtual_path, std::vector<std::byte> data) noexcept;
    void remove_overlay_file(std::string_view virtual_path) noexcept;

    bool exists(std::string_view virtual_path) const noexcept;
    Result<std::vector<std::byte>> read_file(std::string_view virtual_path) noexcept;
    Result<std::string> read_text(std::string_view virtual_path) noexcept;

    // Resolve Luau require module name (e.g. "game/player" -> "scripts/game/player.luau" or ".luauc")
    Result<std::vector<std::byte>> resolve_module(std::string_view module_name, bool* out_is_bytecode = nullptr) noexcept;

    const VfsStats& stats() const noexcept { return stats_; }

private:
    std::vector<GpakPackage> packages_;
    std::vector<std::string> host_roots_;
    std::unordered_map<std::string, std::vector<std::byte>> overlay_;
    std::unordered_map<uint64_t, std::vector<std::byte>> hash_cache_; // keyed by folded BLAKE3
    VfsStats stats_{};
};

} // namespace moonlite
