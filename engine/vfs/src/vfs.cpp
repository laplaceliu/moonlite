#include "moonlite/vfs/vfs.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace moonlite {

namespace {

bool is_safe_virtual_path(std::string_view p) noexcept {
    if (p.empty() || p.front() == '/') return false;
    if (p.find("..") != std::string_view::npos) return false;
    return true;
}

Result<std::vector<std::byte>> read_host_file(const std::string& full_path) noexcept {
    std::FILE* f = std::fopen(full_path.c_str(), "rb");
    if (!f) {
        return make_error(ErrorCode::NotFound, "host file not found");
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "fseek failed");
    }
    const long sz = std::ftell(f);
    if (sz < 0) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "ftell failed");
    }
    std::rewind(f);
    std::vector<std::byte> buf(static_cast<size_t>(sz));
    if (sz > 0 && std::fread(buf.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        return make_error(ErrorCode::IoError, "fread failed");
    }
    std::fclose(f);
    return buf;
}

} // namespace

void OpfsCacheBridge::configure_native_dir(std::string dir_path) noexcept {
    native_dir_ = std::move(dir_path);
    if (!native_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(native_dir_, ec);
    }
}

void OpfsCacheBridge::put(const Hash256& key, std::span<const std::byte> data) noexcept {
    mem_store_[key] = std::vector<std::byte>(data.begin(), data.end());
    if (!native_dir_.empty()) {
        const std::string fpath = native_dir_ + "/" + hash_to_hex(key) + ".opfs";
        if (std::FILE* f = std::fopen(fpath.c_str(), "wb")) {
            if (!data.empty()) std::fwrite(data.data(), 1, data.size(), f);
            std::fclose(f);
        }
    }
#if defined(__EMSCRIPTEN__)
    const std::string hex = hash_to_hex(key);
    EM_ASM({
        const k = UTF8ToString($0);
        if (typeof navigator !== 'undefined' && navigator.storage && navigator.storage.getDirectory) {
            navigator.storage.getDirectory().then(async (root) => {
                const fh = await root.getFileHandle(k + '.opfs', { create: true });
                const wr = await fh.createWritable();
                const view = HEAPU8.subarray($1, $1 + $2);
                await wr.write(view);
                await wr.close();
            }).catch(() => {});
        }
    }, hex.c_str(), data.data(), static_cast<int>(data.size()));
#endif
}

bool OpfsCacheBridge::try_get(const Hash256& key, std::vector<std::byte>& out) const noexcept {
    if (auto it = mem_store_.find(key); it != mem_store_.end()) {
        out = it->second;
        return true;
    }
    if (!native_dir_.empty()) {
        const std::string fpath = native_dir_ + "/" + hash_to_hex(key) + ".opfs";
        if (auto res = read_host_file(fpath)) {
            mem_store_[key] = *res;
            out = std::move(*res);
            return true;
        }
    }
    return false;
}

TaskId OpfsCacheBridge::register_browser_opfs_warmup(TaskGraph& tg) noexcept {
    return tg.add_task("VFS.OpfsWarmup", []() -> Result<TaskState> {
#if defined(__EMSCRIPTEN__)
        EM_ASM({
            if (typeof navigator !== 'undefined' && navigator.storage && navigator.storage.getDirectory) {
                navigator.storage.getDirectory().catch(() => {});
            }
        });
#endif
        return TaskState::Completed;
    });
}

VoidResult Vfs::mount_gpak(GpakPackage pkg) noexcept {
    packages_.push_back(std::move(pkg));
    stats_.mounted_packages = packages_.size();
    return {};
}

VoidResult Vfs::mount_gpak_file(std::string_view path) noexcept {
    auto res = GpakPackage::open_from_file(path);
    if (!res) return std::unexpected(res.error());
    return mount_gpak(std::move(*res));
}

void Vfs::mount_host_root(std::string root_dir) noexcept {
    if (!root_dir.empty() && root_dir.back() == '/') {
        root_dir.pop_back();
    }
    host_roots_.push_back(std::move(root_dir));
}

void Vfs::put_overlay_file(std::string virtual_path, std::vector<std::byte> data) noexcept {
    overlay_[std::move(virtual_path)] = std::move(data);
    stats_.overlay_files = overlay_.size();
}

void Vfs::remove_overlay_file(std::string_view virtual_path) noexcept {
    overlay_.erase(std::string(virtual_path));
    stats_.overlay_files = overlay_.size();
}

void Vfs::request_async_file(std::string_view virtual_path) noexcept {
    if (!is_safe_virtual_path(virtual_path)) return;
    std::string path(virtual_path);
    if (!async_request_set_.insert(path).second) return;
    async_requests_.push_back(std::move(path));
}

bool Vfs::pop_async_request(std::string& out_path) noexcept {
    if (async_requests_.empty()) return false;
    out_path = std::move(async_requests_.front());
    async_requests_.erase(async_requests_.begin());
    async_request_set_.erase(out_path);
    return true;
}

void Vfs::clear_async_requests() noexcept {
    async_requests_.clear();
    async_request_set_.clear();
}

bool Vfs::exists(std::string_view virtual_path) const noexcept {
    if (!is_safe_virtual_path(virtual_path)) return false;
    if (overlay_.find(std::string(virtual_path)) != overlay_.end()) return true;
    for (auto it = packages_.rbegin(); it != packages_.rend(); ++it) {
        if (it->find_entry(virtual_path) != nullptr) return true;
    }
    for (auto it = host_roots_.rbegin(); it != host_roots_.rend(); ++it) {
        std::string full = *it + "/" + std::string(virtual_path);
        if (std::FILE* f = std::fopen(full.c_str(), "rb")) {
            std::fclose(f);
            return true;
        }
    }
    return false;
}

void Vfs::cache_insert(const Hash256& key, std::shared_ptr<const std::vector<std::byte>> data) noexcept {
    if (!data) return;
    if (auto it = hash_cache_.find(key); it != hash_cache_.end()) {
        lru_order_.erase(it->second.lru_it);
        stats_.cache_bytes -= it->second.data->size();
        hash_cache_.erase(it);
    }
    lru_order_.push_front(key);
    stats_.cache_bytes += data->size();
    hash_cache_.emplace(key, CacheNode{std::move(data), lru_order_.begin()});
    evict_if_needed();
}

void Vfs::evict_if_needed() noexcept {
    while (stats_.cache_bytes > max_cache_bytes_ && !lru_order_.empty()) {
        const Hash256 victim = lru_order_.back();
        lru_order_.pop_back();
        if (auto it = hash_cache_.find(victim); it != hash_cache_.end()) {
            stats_.cache_bytes -= it->second.data->size();
            hash_cache_.erase(it);
            ++stats_.cache_evictions;
        }
    }
}

Result<std::shared_ptr<const std::vector<std::byte>>> Vfs::read_file_shared(std::string_view virtual_path) noexcept {
    if (!is_safe_virtual_path(virtual_path)) {
        return make_error(ErrorCode::InvalidArgument, "unsafe virtual path");
    }

    if (auto it = overlay_.find(std::string(virtual_path)); it != overlay_.end()) {
        return std::make_shared<const std::vector<std::byte>>(it->second);
    }

    for (auto it = packages_.rbegin(); it != packages_.rend(); ++it) {
        if (const GpakChunkEntry* entry = it->find_entry(virtual_path)) {
            const Hash256& key = entry->content_hash;
            if (auto cit = hash_cache_.find(key); cit != hash_cache_.end()) {
                ++stats_.cache_hits;
                lru_order_.splice(lru_order_.begin(), lru_order_, cit->second.lru_it);
                return cit->second.data;
            }
            std::vector<std::byte> opfs_bytes;
            if (opfs_.try_get(key, opfs_bytes)) {
                ++stats_.opfs_hits;
                auto sp = std::make_shared<const std::vector<std::byte>>(std::move(opfs_bytes));
                cache_insert(key, sp);
                return sp;
            }
            ++stats_.cache_misses;
            auto dec_res = it->read_chunk_decoded(virtual_path, true);
            if (!dec_res) return std::unexpected(dec_res.error());
            opfs_.put(key, *dec_res);
            auto sp = std::make_shared<const std::vector<std::byte>>(std::move(*dec_res));
            cache_insert(key, sp);
            return sp;
        }
    }

    for (auto it = host_roots_.rbegin(); it != host_roots_.rend(); ++it) {
        std::string full = *it + "/" + std::string(virtual_path);
        if (auto res = read_host_file(full)) {
            return std::make_shared<const std::vector<std::byte>>(std::move(*res));
        }
    }

    return make_error(ErrorCode::NotFound, "virtual file not found");
}

Result<std::vector<std::byte>> Vfs::read_file(std::string_view virtual_path) noexcept {
    auto res = read_file_shared(virtual_path);
    if (!res) return std::unexpected(res.error());
    return *(*res);
}

Result<std::string> Vfs::read_text(std::string_view virtual_path) noexcept {
    auto res = read_file_shared(virtual_path);
    if (!res) return std::unexpected(res.error());
    return std::string(reinterpret_cast<const char*>((*res)->data()), (*res)->size());
}

Result<std::vector<std::byte>> Vfs::resolve_module(std::string_view module_name, bool* out_is_bytecode) noexcept {
    if (!is_safe_virtual_path(module_name)) {
        return make_error(ErrorCode::InvalidArgument, "unsafe module path");
    }

    const std::string name(module_name);
    const std::string candidates[4] = {
        "scripts/" + name + ".luauc",
        name + ".luauc",
        "scripts/" + name + ".luau",
        name + ".luau",
    };

    for (size_t i = 0; i < 4; ++i) {
        if (exists(candidates[i])) {
            if (out_is_bytecode) *out_is_bytecode = (i < 2);
            return read_file(candidates[i]);
        }
    }

    return make_error(ErrorCode::NotFound, "luau module not found in VFS");
}

} // namespace moonlite
