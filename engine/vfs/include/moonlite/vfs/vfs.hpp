#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace moonlite {

struct VfsStats {
    size_t mounted_packages{0};
    size_t overlay_files{0};
    size_t cache_hits{0};
    size_t cache_misses{0};
    size_t cache_bytes{0};
    size_t cache_evictions{0};
    size_t opfs_hits{0};
};

// Persistent Content-Hash OPFS Bridge (Emscripten OPFS in Browser, Disk/Memory Cache on Native)
class OpfsCacheBridge {
public:
    void configure_native_dir(std::string dir_path) noexcept;
    void put(const Hash256& key, std::span<const std::byte> data) noexcept;
    bool try_get(const Hash256& key, std::vector<std::byte>& out) const noexcept;
    TaskId register_browser_opfs_warmup(TaskGraph& tg) noexcept;

    size_t entry_count() const noexcept { return mem_store_.size(); }

private:
    std::string native_dir_;
    mutable std::unordered_map<Hash256, std::vector<std::byte>, Hash256Hasher> mem_store_;
};

// Virtual File System with .gpak mounting, dev overlay (hot reload), full Hash256 LRU cache & OPFS bridge
class Vfs {
public:
    explicit Vfs(size_t max_cache_bytes = 64ULL * 1024ULL * 1024ULL) noexcept
        : max_cache_bytes_(max_cache_bytes) {}

    VoidResult mount_gpak(GpakPackage pkg) noexcept;
    VoidResult mount_gpak_file(std::string_view path) noexcept;
    void mount_host_root(std::string root_dir) noexcept;

    void set_max_cache_bytes(size_t max_bytes) noexcept {
        max_cache_bytes_ = max_bytes;
        evict_if_needed();
    }
    OpfsCacheBridge& opfs_cache() noexcept { return opfs_; }

    // Hot-reload / dev overlay file injection
    void put_overlay_file(std::string virtual_path, std::vector<std::byte> data) noexcept;
    void remove_overlay_file(std::string_view virtual_path) noexcept;

    bool exists(std::string_view virtual_path) const noexcept;
    // Async host fetch bridge: records a missing virtual path so the Worker can
    // request it from the Renderer/OPFS without blocking the render loop.
    void request_async_file(std::string_view virtual_path) noexcept;
    bool pop_async_request(std::string& out_path) noexcept;
    size_t pending_async_requests() const noexcept { return async_requests_.size(); }
    void clear_async_requests() noexcept;
    Result<std::vector<std::byte>> read_file(std::string_view virtual_path) noexcept;
    Result<std::shared_ptr<const std::vector<std::byte>>> read_file_shared(std::string_view virtual_path) noexcept;
    Result<std::string> read_text(std::string_view virtual_path) noexcept;

    // Resolve Luau require module name (e.g. "game/player" -> "scripts/game/player.luau" or ".luauc")
    Result<std::vector<std::byte>> resolve_module(std::string_view module_name, bool* out_is_bytecode = nullptr) noexcept;

    const VfsStats& stats() const noexcept { return stats_; }

private:
    struct CacheNode {
        std::shared_ptr<const std::vector<std::byte>> data;
        std::list<Hash256>::iterator lru_it;
    };

    void cache_insert(const Hash256& key, std::shared_ptr<const std::vector<std::byte>> data) noexcept;
    void evict_if_needed() noexcept;

    std::vector<GpakPackage> packages_;
    std::vector<std::string> host_roots_;
    std::unordered_map<std::string, std::vector<std::byte>> overlay_;
    std::vector<std::string> async_requests_;
    std::unordered_set<std::string> async_request_set_;
    std::list<Hash256> lru_order_;
    std::unordered_map<Hash256, CacheNode, Hash256Hasher> hash_cache_;
    OpfsCacheBridge opfs_;
    size_t max_cache_bytes_{64ULL * 1024ULL * 1024ULL};
    VfsStats stats_{};
};

} // namespace moonlite
