#include "moonlite/runtime/scene_manager.hpp"

#include <cstring>

namespace moonlite {

namespace {

constexpr uint32_t kSceneMagic = 0x43534C4Du; // "MLSC"
constexpr uint32_t kSceneVersion = 1u;

template <typename T>
void append_pod(std::vector<std::byte>& out, const T& val) {
    const size_t off = out.size();
    out.resize(off + sizeof(T));
    std::memcpy(out.data() + off, &val, sizeof(T));
}

void append_str(std::vector<std::byte>& out, std::string_view s) {
    const uint32_t len = static_cast<uint32_t>(s.size());
    append_pod(out, len);
    if (len > 0) {
        const size_t off = out.size();
        out.resize(off + len);
        std::memcpy(out.data() + off, s.data(), len);
    }
}

template <typename T>
bool read_pod(std::span<const std::byte> data, size_t& cursor, T& out) noexcept {
    if (cursor + sizeof(T) > data.size()) return false;
    std::memcpy(&out, data.data() + cursor, sizeof(T));
    cursor += sizeof(T);
    return true;
}

bool read_str(std::span<const std::byte> data, size_t& cursor, std::string& out) noexcept {
    uint32_t len = 0;
    if (!read_pod(data, cursor, len)) return false;
    if (cursor + len > data.size()) return false;
    out.assign(reinterpret_cast<const char*>(data.data() + cursor), len);
    cursor += len;
    return true;
}

} // namespace

std::vector<std::byte> SceneAsset::serialize_binary() const noexcept {
    std::vector<std::byte> out;
    out.reserve(64 + entities.size() * 96);
    append_pod(out, kSceneMagic);
    append_pod(out, kSceneVersion);
    append_str(out, name);
    const uint32_t count = static_cast<uint32_t>(entities.size());
    append_pod(out, count);

    for (const auto& e : entities) {
        append_str(out, e.name);
        append_pod(out, e.parent_index);
        append_pod(out, e.transform.position);
        append_pod(out, e.transform.rotation);
        append_pod(out, e.transform.scale);
        const uint8_t mask = (e.has_mesh ? 1u : 0u) | (e.has_material ? 2u : 0u) | (e.has_velocity ? 4u : 0u);
        append_pod(out, mask);
        if (e.has_mesh) append_pod(out, e.mesh);
        if (e.has_material) append_pod(out, e.material);
        if (e.has_velocity) append_pod(out, e.velocity);
    }
    return out;
}

Result<SceneAsset> SceneAsset::deserialize_binary(std::span<const std::byte> data) noexcept {
    size_t cursor = 0;
    uint32_t magic = 0;
    uint32_t version = 0;
    if (!read_pod(data, cursor, magic) || !read_pod(data, cursor, version)) {
        return make_error(ErrorCode::InvalidFormat, "scene binary header truncated");
    }
    if (magic != kSceneMagic || version != kSceneVersion) {
        return make_error(ErrorCode::InvalidFormat, "scene binary magic or version mismatch");
    }

    SceneAsset scene{};
    if (!read_str(data, cursor, scene.name)) {
        return make_error(ErrorCode::InvalidFormat, "scene name truncated");
    }
    uint32_t count = 0;
    if (!read_pod(data, cursor, count) || count > 100000u) {
        return make_error(ErrorCode::InvalidFormat, "scene entity count invalid");
    }
    scene.entities.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        SceneEntityTemplate e{};
        if (!read_str(data, cursor, e.name) ||
            !read_pod(data, cursor, e.parent_index) ||
            !read_pod(data, cursor, e.transform.position) ||
            !read_pod(data, cursor, e.transform.rotation) ||
            !read_pod(data, cursor, e.transform.scale)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity transform truncated");
        }
        e.transform.dirty = 1;
        uint8_t mask = 0;
        if (!read_pod(data, cursor, mask)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity mask truncated");
        }
        e.has_mesh = (mask & 1u) != 0;
        e.has_material = (mask & 2u) != 0;
        e.has_velocity = (mask & 4u) != 0;
        if (e.has_mesh && !read_pod(data, cursor, e.mesh)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity mesh truncated");
        }
        if (e.has_material && !read_pod(data, cursor, e.material)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity material truncated");
        }
        if (e.has_velocity && !read_pod(data, cursor, e.velocity)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity velocity truncated");
        }
        scene.entities.push_back(std::move(e));
    }
    return scene;
}

std::vector<EntityId> SceneManager::spawn_templates(EcsWorld& world,
                                                    std::span<const SceneEntityTemplate> templates,
                                                    const Vec3& offset,
                                                    EntityId root_parent) noexcept {
    std::vector<EntityId> spawned;
    spawned.reserve(templates.size());
    for (size_t i = 0; i < templates.size(); ++i) {
        const auto& tpl = templates[i];
        const EntityId id = world.spawn();
        Transform tr = tpl.transform;
        tr.dirty = 1;
        if (tpl.parent_index < 0) {
            tr.position += offset;
        }
        world.add_component(id, tr);
        if (tpl.has_mesh) world.add_component(id, tpl.mesh);
        if (tpl.has_material) world.add_component(id, tpl.material);
        if (tpl.has_velocity) world.add_component(id, tpl.velocity);
        spawned.push_back(id);
    }

    // Wire Parent hierarchy in a second pass so forward references work too
    for (size_t i = 0; i < templates.size(); ++i) {
        const int32_t pidx = templates[i].parent_index;
        if (pidx >= 0 && static_cast<size_t>(pidx) < spawned.size()) {
            uint16_t depth = 1;
            int32_t walk = templates[static_cast<size_t>(pidx)].parent_index;
            while (walk >= 0 && static_cast<size_t>(walk) < templates.size() && depth < 64) {
                ++depth;
                walk = templates[static_cast<size_t>(walk)].parent_index;
            }
            world.add_component(spawned[i], Parent{spawned[static_cast<size_t>(pidx)], depth, 0});
        } else if (!root_parent.is_null()) {
            world.add_component(spawned[i], Parent{root_parent, 1, 0});
        }
    }
    world.flush_commands();
    return spawned;
}

std::vector<EntityId> SceneManager::instantiate_prefab(EcsWorld& world,
                                                       const Prefab& prefab,
                                                       const Vec3& offset,
                                                       EntityId root_parent) noexcept {
    return spawn_templates(world, prefab.entities, offset, root_parent);
}

std::vector<EntityId> SceneManager::load_additive(EcsWorld& world, const SceneAsset& scene) noexcept {
    auto entities = spawn_templates(world, scene.entities, {0.0f, 0.0f, 0.0f}, EntityId::null());
    auto& bucket = loaded_scenes_[scene.name];
    bucket.insert(bucket.end(), entities.begin(), entities.end());
    if (active_scene_.empty()) active_scene_ = scene.name;
    return entities;
}

std::vector<EntityId> SceneManager::switch_scene(EcsWorld& world, const SceneAsset& scene) noexcept {
    if (!active_scene_.empty()) {
        unload_scene(world, active_scene_);
    }
    active_scene_ = scene.name;
    return load_additive(world, scene);
}

void SceneManager::unload_scene(EcsWorld& world, std::string_view scene_name) noexcept {
    auto it = loaded_scenes_.find(std::string(scene_name));
    if (it == loaded_scenes_.end()) return;
    for (EntityId id : it->second) {
        if (world.is_alive(id)) {
            world.destroy(id);
        }
    }
    world.flush_commands();
    loaded_scenes_.erase(it);
    if (active_scene_ == scene_name) {
        active_scene_.clear();
    }
}

void SceneManager::unload_all(EcsWorld& world) noexcept {
    for (auto& [name, ents] : loaded_scenes_) {
        (void)name;
        for (EntityId id : ents) {
            if (world.is_alive(id)) {
                world.destroy(id);
            }
        }
    }
    world.flush_commands();
    loaded_scenes_.clear();
    active_scene_.clear();
}

size_t SceneManager::scene_entity_count(std::string_view scene_name) const noexcept {
    auto it = loaded_scenes_.find(std::string(scene_name));
    if (it == loaded_scenes_.end()) return 0;
    return it->second.size();
}

} // namespace moonlite
