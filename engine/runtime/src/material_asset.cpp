#include "moonlite/runtime/material_asset.hpp"

#include "moonlite/render/ktx2_asset.hpp"

#include <cstring>

namespace moonlite {

namespace {

template <typename T>
void append_pod(std::vector<std::byte>& out, const T& val) noexcept {
    const size_t off = out.size();
    out.resize(off + sizeof(T));
    std::memcpy(out.data() + off, &val, sizeof(T));
}

void append_str(std::vector<std::byte>& out, std::string_view s) noexcept {
    append_pod(out, static_cast<uint32_t>(s.size()));
    if (!s.empty()) {
        const size_t off = out.size();
        out.resize(off + s.size());
        std::memcpy(out.data() + off, s.data(), s.size());
    }
}

template <typename T>
bool read_pod(std::span<const std::byte> data, size_t& pos, T& out) noexcept {
    if (sizeof(T) > data.size() - pos) return false;
    std::memcpy(&out, data.data() + pos, sizeof(T));
    pos += sizeof(T);
    return true;
}

bool read_str(std::span<const std::byte> data, size_t& pos, std::string& out) noexcept {
    uint32_t len = 0;
    if (!read_pod(data, pos, len) || len > data.size() - pos) return false;
    out.assign(reinterpret_cast<const char*>(data.data() + pos), len);
    pos += len;
    return true;
}

std::string stem_of(std::string_view vfs_path) noexcept {
    const size_t slash = vfs_path.find_last_of('/');
    std::string_view file = (slash == std::string_view::npos) ? vfs_path : vfs_path.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    if (dot != std::string_view::npos) file = file.substr(0, dot);
    return std::string(file);
}

} // namespace

Result<std::vector<std::byte>> MaterialAssetDoc::serialize() const noexcept {
    std::vector<std::byte> out;
    out.reserve(96 + name.size() + albedo_ktx2_path.size() + normal_ktx2_path.size() +
                metallic_roughness_ktx2_path.size() + ao_ktx2_path.size());
    append_pod(out, kMagic);
    append_pod(out, kVersion);
    append_str(out, name);
    append_pod(out, base_color);
    append_pod(out, roughness);
    append_pod(out, metallic);
    append_pod(out, ao);
    append_str(out, albedo_ktx2_path);
    append_str(out, normal_ktx2_path);
    append_str(out, metallic_roughness_ktx2_path);
    append_str(out, ao_ktx2_path);
    append_pod(out, normal_scale);
    return out;
}

Result<MaterialAssetDoc> MaterialAssetDoc::deserialize(std::span<const std::byte> data) noexcept {
    size_t pos = 0;
    uint32_t magic = 0;
    uint32_t version = 0;
    MaterialAssetDoc mat;
    if (!read_pod(data, pos, magic) || magic != kMagic ||
        !read_pod(data, pos, version) || (version != 1u && version != kVersion) ||
        !read_str(data, pos, mat.name) ||
        !read_pod(data, pos, mat.base_color) ||
        !read_pod(data, pos, mat.roughness) ||
        !read_pod(data, pos, mat.metallic) ||
        !read_pod(data, pos, mat.ao) ||
        !read_str(data, pos, mat.albedo_ktx2_path)) {
        return make_error(ErrorCode::InvalidFormat, "invalid .mat asset");
    }
    if (version >= 2u) {
        if (!read_str(data, pos, mat.normal_ktx2_path) ||
            !read_str(data, pos, mat.metallic_roughness_ktx2_path) ||
            !read_str(data, pos, mat.ao_ktx2_path) ||
            !read_pod(data, pos, mat.normal_scale)) {
            return make_error(ErrorCode::InvalidFormat, "invalid .mat v2 asset");
        }
    }
    return mat;
}

std::string MaterialRegistry::vfs_path_for(std::string_view name) noexcept {
    return "materials/" + std::string(name) + ".mat";
}

uint32_t MaterialRegistry::find(std::string_view name) const noexcept {
    const auto it = ids_.find(std::string(name));
    return (it == ids_.end()) ? 0u : it->second;
}

uint32_t MaterialRegistry::resolve(std::string_view name) noexcept {
    const std::string key(name);
    if (const auto it = ids_.find(key); it != ids_.end()) {
        return it->second;
    }

    const uint32_t id = next_id_++;
    ids_.emplace(key, id);
    if (id_to_name_.size() <= id) id_to_name_.resize(id + 1);
    id_to_name_[id] = key;

    const std::string vpath = vfs_path_for(key);
    path_to_id_[vpath] = id;
    (void)load_and_apply(id, vpath);
    return id;
}

uint32_t MaterialRegistry::resolve_path(std::string_view vfs_path) noexcept {
    if (vfs_path.empty()) return 0;
    const std::string path(vfs_path);
    if (const auto it = path_to_id_.find(path); it != path_to_id_.end()) {
        return it->second;
    }
    const std::string name = stem_of(path);
    if (const auto it = ids_.find(name); it != ids_.end()) {
        path_to_id_[path] = it->second;
        (void)load_and_apply(it->second, path);
        return it->second;
    }
    const uint32_t id = next_id_++;
    ids_.emplace(name, id);
    if (id_to_name_.size() <= id) id_to_name_.resize(id + 1);
    id_to_name_[id] = name;
    path_to_id_[path] = id;
    (void)load_and_apply(id, path);
    return id;
}

bool MaterialRegistry::apply(uint32_t id, const MaterialAssetDoc& doc) noexcept {
    if (id == 0) return false;

    render::MaterialDesc desc{};
    std::memcpy(desc.base_color, doc.base_color, sizeof(desc.base_color));
    desc.roughness = doc.roughness;
    desc.metallic = doc.metallic;
    desc.ao = doc.ao;
    desc.albedo_tex_id = 0;
    desc.normal_tex_id = 0;
    desc.metallic_roughness_tex_id = 0;
    desc.ao_tex_id = 0;
    desc.normal_scale = doc.normal_scale;

    auto resolve_texture = [&](const std::string& tex_path) -> uint32_t {
        if (tex_path.empty()) return 0;
        auto tex_it = texture_ids_.find(tex_path);
        if (tex_it == texture_ids_.end()) {
            if (auto bytes = vfs_.read_file(tex_path)) {
                if (auto ktx = render::Ktx2Texture::parse(*bytes)) {
                    const uint32_t tex_id = renderer_.register_ktx2_texture(rhi_, *ktx);
                    if (tex_id > 0) {
                        tex_it = texture_ids_.emplace(tex_path, tex_id).first;
                    }
                }
            }
        }
        return (tex_it == texture_ids_.end()) ? 0u : tex_it->second;
    };

    desc.albedo_tex_id = resolve_texture(doc.albedo_ktx2_path);
    desc.normal_tex_id = resolve_texture(doc.normal_ktx2_path);
    desc.metallic_roughness_tex_id = resolve_texture(doc.metallic_roughness_ktx2_path);
    desc.ao_tex_id = resolve_texture(doc.ao_ktx2_path);

    renderer_.set_material(id, desc);
    if (!renderer_.configure_material_textures(rhi_, id, desc.albedo_tex_id, desc.normal_tex_id,
                                               desc.metallic_roughness_tex_id, desc.ao_tex_id)) {
        // Materials can still render with the default bind group if no GPU device is active.
        return true;
    }
    return true;
}

bool MaterialRegistry::load_and_apply(uint32_t id, std::string_view vfs_path) noexcept {
    auto bytes = vfs_.read_file(vfs_path);
    if (!bytes) return false;
    auto doc = MaterialAssetDoc::deserialize(*bytes);
    if (!doc) return false;
    return apply(id, *doc);
}

bool MaterialRegistry::reload_name(std::string_view name) noexcept {
    const uint32_t id = resolve(name);
    return load_and_apply(id, vfs_path_for(name));
}

bool MaterialRegistry::reload_path(std::string_view vfs_path) noexcept {
    const std::string path(vfs_path);
    uint32_t id = 0;
    if (const auto it = path_to_id_.find(path); it != path_to_id_.end()) {
        id = it->second;
    } else {
        id = resolve(stem_of(path));
    }
    return load_and_apply(id, path);
}

uint32_t MaterialRegistry::id_for_path(std::string_view vfs_path) const noexcept {
    const auto it = path_to_id_.find(std::string(vfs_path));
    return (it == path_to_id_.end()) ? 0u : it->second;
}

const std::string& MaterialRegistry::name_of(uint32_t id) const noexcept {
    static const std::string kEmpty;
    return (id < id_to_name_.size()) ? id_to_name_[id] : kEmpty;
}

} // namespace moonlite
