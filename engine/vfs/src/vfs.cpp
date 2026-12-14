#include "moonlite/vfs/vfs.hpp"

#include <cstdio>
#include <cstring>

namespace moonlite {

namespace {
uint64_t fold_hash(const Hash256& h) noexcept {
    uint64_t out = 0;
    std::memcpy(&out, h.data(), sizeof(out));
    return out;
}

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

Result<std::vector<std::byte>> Vfs::read_file(std::string_view virtual_path) noexcept {
    if (!is_safe_virtual_path(virtual_path)) {
        return make_error(ErrorCode::InvalidArgument, "unsafe virtual path");
    }

    // 1. Hot-reload overlay takes precedence
    if (auto it = overlay_.find(std::string(virtual_path)); it != overlay_.end()) {
        return it->second;
    }

    // 2. Mounted .gpak packages (latest mounted wins) + BLAKE3 cache
    for (auto it = packages_.rbegin(); it != packages_.rend(); ++it) {
        if (const GpakChunkEntry* entry = it->find_entry(virtual_path)) {
            const uint64_t key = fold_hash(entry->content_hash);
            if (auto cit = hash_cache_.find(key); cit != hash_cache_.end()) {
                ++stats_.cache_hits;
                return cit->second;
            }
            ++stats_.cache_misses;
            auto span_res = it->read_chunk(virtual_path, true);
            if (!span_res) return std::unexpected(span_res.error());
            std::vector<std::byte> copy(span_res->begin(), span_res->end());
            hash_cache_[key] = copy;
            return copy;
        }
    }

    // 3. Host dev root fallback
    for (auto it = host_roots_.rbegin(); it != host_roots_.rend(); ++it) {
        std::string full = *it + "/" + std::string(virtual_path);
        if (auto res = read_host_file(full)) {
            return res;
        }
    }

    return make_error(ErrorCode::NotFound, "virtual file not found");
}

Result<std::string> Vfs::read_text(std::string_view virtual_path) noexcept {
    auto res = read_file(virtual_path);
    if (!res) return std::unexpected(res.error());
    return std::string(reinterpret_cast<const char*>(res->data()), res->size());
}

Result<std::vector<std::byte>> Vfs::resolve_module(std::string_view module_name, bool* out_is_bytecode) noexcept {
    if (!is_safe_virtual_path(module_name)) {
        return make_error(ErrorCode::InvalidArgument, "unsafe module path");
    }

    // Candidate order: bytecode first (.luauc), then source (.luau), with or without scripts/ prefix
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
