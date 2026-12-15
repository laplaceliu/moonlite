#include "moonlite/runtime/scene_manager.hpp"

#include <cstring>

namespace moonlite {

namespace {

constexpr uint32_t kMaskMesh = 1u << 0;
constexpr uint32_t kMaskMaterial = 1u << 1;
constexpr uint32_t kMaskVelocity = 1u << 2;
constexpr uint32_t kMaskPhysicsBody = 1u << 3;
constexpr uint32_t kMaskLight = 1u << 4;
constexpr uint32_t kMaskAudioEmitter = 1u << 5;
constexpr uint32_t kMaskAnimator = 1u << 6;
constexpr uint32_t kMaskScript = 1u << 7;
constexpr uint32_t kMaskMaterialName = 1u << 8;
constexpr uint32_t kMaskMeshRef = 1u << 9;
constexpr uint32_t kMaskMaterialRef = 1u << 10;

template <typename T>
void append_pod(std::vector<std::byte>& out, const T& val) {
    const size_t off = out.size();
    out.resize(off + sizeof(T));
    std::memcpy(out.data() + off, &val, sizeof(T));
}

void append_str(std::vector<std::byte>& out, std::string_view s) {
    append_pod(out, static_cast<uint32_t>(s.size()));
    if (!s.empty()) {
        const size_t off = out.size();
        out.resize(off + s.size());
        std::memcpy(out.data() + off, s.data(), s.size());
    }
}

template <typename T>
bool read_pod(std::span<const std::byte> data, size_t& cursor, T& out) noexcept {
    if (sizeof(T) > data.size() - cursor) return false;
    std::memcpy(&out, data.data() + cursor, sizeof(T));
    cursor += sizeof(T);
    return true;
}

bool read_str(std::span<const std::byte> data, size_t& cursor, std::string& out) noexcept {
    uint32_t len = 0;
    if (!read_pod(data, cursor, len) || len > data.size() - cursor) return false;
    out.assign(reinterpret_cast<const char*>(data.data() + cursor), len);
    cursor += len;
    return true;
}

} // namespace

std::vector<std::byte> SceneAsset::serialize_binary() const noexcept {
    std::vector<std::byte> out;
    out.reserve(64 + entities.size() * 128);
    // Canonical MSCN v2 container.
    append_pod(out, kMagic);
    append_pod(out, kVersion);
    append_pod(out, static_cast<uint8_t>(kind));
    append_str(out, name);
    append_pod(out, static_cast<uint32_t>(entities.size()));

    for (const auto& e : entities) {
        append_str(out, e.name);
        append_pod(out, e.parent_index);
        append_pod(out, e.transform.position);
        append_pod(out, e.transform.rotation);
        append_pod(out, e.transform.scale);

        const uint32_t mask = (e.has_mesh ? kMaskMesh : 0u) |
                              (e.has_material ? kMaskMaterial : 0u) |
                              (e.has_velocity ? kMaskVelocity : 0u) |
                              (e.has_physics_body ? kMaskPhysicsBody : 0u) |
                              (e.has_light ? kMaskLight : 0u) |
                              (e.has_audio_emitter ? kMaskAudioEmitter : 0u) |
                              (e.has_animator ? kMaskAnimator : 0u) |
                              (e.has_script ? kMaskScript : 0u) |
                              (!e.material_name.empty() ? kMaskMaterialName : 0u) |
                              (!e.mesh_ref.empty() ? kMaskMeshRef : 0u) |
                              (!e.material_ref.empty() ? kMaskMaterialRef : 0u);
        append_pod(out, mask);

        if (e.has_mesh) append_pod(out, e.mesh);
        if (e.has_material) append_pod(out, e.material);
        if (e.has_velocity) append_pod(out, e.velocity);
        if (e.has_physics_body) append_pod(out, e.physics_body);
        if (e.has_light) append_pod(out, e.light);
        if (e.has_audio_emitter) append_pod(out, e.audio_emitter);
        if (e.has_animator) {
            append_pod(out, e.animator.animator_id);
            append_pod(out, e.animator.speed);
            append_str(out, e.animator.initial_state);
        }
        if (e.has_script) append_str(out, e.script.module);
        if (!e.material_name.empty()) append_str(out, e.material_name);
        if (!e.mesh_ref.empty()) {
            append_pod(out, e.mesh_ref.runtime_id);
            append_str(out, e.mesh_ref.guid);
            append_str(out, e.mesh_ref.path);
        }
        if (!e.material_ref.empty()) {
            append_pod(out, e.material_ref.runtime_id);
            append_str(out, e.material_ref.guid);
            append_str(out, e.material_ref.path);
        }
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
    const bool legacy = (magic == kLegacyMagic);
    if (!legacy && magic != kMagic) {
        return make_error(ErrorCode::InvalidFormat, "scene binary magic mismatch");
    }
    if (legacy) {
        if (version != 1u && version != kVersion) {
            return make_error(ErrorCode::InvalidFormat, "legacy scene version mismatch");
        }
    } else if (version != kVersion) {
        return make_error(ErrorCode::InvalidFormat, "MSCN version mismatch");
    }

    SceneAsset scene{};
    if (!legacy) {
        uint8_t kind_byte = 0;
        if (!read_pod(data, cursor, kind_byte)) {
            return make_error(ErrorCode::InvalidFormat, "MSCN document kind truncated");
        }
        if (kind_byte > static_cast<uint8_t>(SceneDocKind::Prefab)) {
            return make_error(ErrorCode::InvalidFormat, "MSCN document kind invalid");
        }
        scene.kind = static_cast<SceneDocKind>(kind_byte);
    }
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

        uint32_t mask = 0;
        if (legacy && version == 1u) {
            uint8_t mask8 = 0;
            if (!read_pod(data, cursor, mask8)) {
                return make_error(ErrorCode::InvalidFormat, "scene entity mask truncated");
            }
            mask = mask8;
        } else if (!read_pod(data, cursor, mask)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity mask truncated");
        }

        e.has_mesh = (mask & kMaskMesh) != 0;
        e.has_material = (mask & kMaskMaterial) != 0;
        e.has_velocity = (mask & kMaskVelocity) != 0;
        e.has_physics_body = (mask & kMaskPhysicsBody) != 0;
        e.has_light = (mask & kMaskLight) != 0;
        e.has_audio_emitter = (mask & kMaskAudioEmitter) != 0;
        e.has_animator = (mask & kMaskAnimator) != 0;
        e.has_script = (mask & kMaskScript) != 0;
        const bool has_material_name = (mask & kMaskMaterialName) != 0;
        const bool has_mesh_ref = !legacy && (mask & kMaskMeshRef) != 0;
        const bool has_material_ref = !legacy && (mask & kMaskMaterialRef) != 0;

        if (e.has_mesh && !read_pod(data, cursor, e.mesh)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity mesh truncated");
        }
        if (e.has_material && !read_pod(data, cursor, e.material)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity material truncated");
        }
        if (e.has_velocity && !read_pod(data, cursor, e.velocity)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity velocity truncated");
        }
        if (e.has_physics_body && !read_pod(data, cursor, e.physics_body)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity physics body truncated");
        }
        if (e.has_light && !read_pod(data, cursor, e.light)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity light truncated");
        }
        if (e.has_audio_emitter && !read_pod(data, cursor, e.audio_emitter)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity audio emitter truncated");
        }
        if (e.has_animator &&
            (!read_pod(data, cursor, e.animator.animator_id) ||
             !read_pod(data, cursor, e.animator.speed) ||
             !read_str(data, cursor, e.animator.initial_state))) {
            return make_error(ErrorCode::InvalidFormat, "scene entity animator truncated");
        }
        if (e.has_script && !read_str(data, cursor, e.script.module)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity script truncated");
        }
        if (has_material_name && !read_str(data, cursor, e.material_name)) {
            return make_error(ErrorCode::InvalidFormat, "scene entity material name truncated");
        }
        if (has_mesh_ref) {
            if (!read_pod(data, cursor, e.mesh_ref.runtime_id) ||
                !read_str(data, cursor, e.mesh_ref.guid) ||
                !read_str(data, cursor, e.mesh_ref.path)) {
                return make_error(ErrorCode::InvalidFormat, "scene entity mesh ref truncated");
            }
        }
        if (has_material_ref) {
            if (!read_pod(data, cursor, e.material_ref.runtime_id) ||
                !read_str(data, cursor, e.material_ref.guid) ||
                !read_str(data, cursor, e.material_ref.path)) {
                return make_error(ErrorCode::InvalidFormat, "scene entity material ref truncated");
            }
        }
        scene.entities.push_back(std::move(e));
    }
    return scene;
}

Prefab Prefab::from_scene_asset(const SceneAsset& asset) noexcept {
    Prefab prefab;
    prefab.name = asset.name;
    prefab.entities = asset.entities;
    return prefab;
}

SceneAsset Prefab::to_scene_asset() const noexcept {
    SceneAsset asset;
    asset.kind = SceneDocKind::Prefab;
    asset.name = name;
    asset.entities = entities;
    return asset;
}

std::vector<std::byte> Prefab::serialize_binary() const noexcept {
    return to_scene_asset().serialize_binary();
}

Result<Prefab> Prefab::deserialize_binary(std::span<const std::byte> data) noexcept {
    auto asset = SceneAsset::deserialize_binary(data);
    if (!asset) return std::unexpected(asset.error());
    if (asset->kind != SceneDocKind::Prefab) {
        return make_error(ErrorCode::InvalidFormat, "document is not a prefab");
    }
    return from_scene_asset(*asset);
}

void SceneManager::release_entity_resources(EcsWorld& world, EntityId id, const SceneSpawnContext& ctx) noexcept {
    if (!world.is_alive(id)) return;
    if (ctx.physics) {
        if (const auto* rb = world.try_get<RigidBodyComponent>(id)) {
            ctx.physics->destroy_body(rb->body_id);
        }
    }
    if (ctx.audio) {
        if (const auto* ae = world.try_get<AudioEmitterComponent>(id)) {
            ctx.audio->destroy_emitter(ae->emitter_id);
        }
    }
}

std::vector<EntityId> SceneManager::spawn_templates(EcsWorld& world,
                                                    std::span<const SceneEntityTemplate> templates,
                                                    const Vec3& offset,
                                                    EntityId root_parent,
                                                    const SceneSpawnContext& ctx) noexcept {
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

        if (tpl.has_mesh) {
            MeshRenderer mr = tpl.mesh;
            if (tpl.mesh_ref.runtime_id != 0) mr.mesh_id = tpl.mesh_ref.runtime_id;
            if (!tpl.material_name.empty() && ctx.materials) {
                mr.material_id = ctx.materials->resolve(tpl.material_name);
            } else if (tpl.material_ref.runtime_id != 0) {
                mr.material_id = tpl.material_ref.runtime_id;
            }
            world.add_component(id, mr);
        }
        if (tpl.has_material) world.add_component(id, tpl.material);
        if (tpl.has_velocity) world.add_component(id, tpl.velocity);

        if (tpl.has_light) {
            world.add_component(id, LightComponent{
                tpl.light.color, tpl.light.intensity, tpl.light.radius,
                tpl.light.enabled ? 1u : 0u});
        }

        if (tpl.has_physics_body) {
            uint32_t body_id = 0;
            if (ctx.physics) {
                physics::BodyDesc desc{};
                desc.entity = id;
                desc.shape = tpl.physics_body.shape <= 4u
                                 ? static_cast<physics::ShapeType>(tpl.physics_body.shape)
                                 : physics::ShapeType::Box;
                desc.motion = tpl.physics_body.motion <= 2u
                                  ? static_cast<physics::MotionType>(tpl.physics_body.motion)
                                  : physics::MotionType::Static;
                desc.position = tr.position;
                desc.rotation = tr.rotation;
                desc.half_extents = tpl.physics_body.half_extents;
                desc.mass = tpl.physics_body.mass;
                desc.restitution = tpl.physics_body.restitution;
                desc.is_sensor = tpl.physics_body.is_sensor != 0;
                body_id = ctx.physics->create_body(desc);
            }
            world.add_component(id, RigidBodyComponent{
                body_id, tpl.physics_body.shape, tpl.physics_body.mass,
                static_cast<uint8_t>(tpl.physics_body.motion == 2u ? 1 : 0),
                tpl.physics_body.is_sensor, tpl.physics_body.motion, 0,
                tpl.physics_body.half_extents, tpl.physics_body.restitution});
        }

        if (tpl.has_audio_emitter) {
            uint32_t emitter_id = 0;
            if (ctx.audio) {
                audio::SoundEmitterDesc desc{};
                desc.position = tr.position;
                desc.gain = tpl.audio_emitter.gain;
                desc.frequency_hz = tpl.audio_emitter.frequency_hz;
                desc.min_distance = tpl.audio_emitter.min_distance;
                desc.max_distance = tpl.audio_emitter.max_distance;
                desc.loop_clip = tpl.audio_emitter.loop != 0;
                emitter_id = ctx.audio->create_emitter(desc);
            }
            world.add_component(id, AudioEmitterComponent{
                emitter_id, tpl.audio_emitter.gain, tpl.audio_emitter.frequency_hz,
                tpl.audio_emitter.min_distance, tpl.audio_emitter.max_distance,
                static_cast<uint32_t>(tpl.audio_emitter.loop)});
        }

        if (tpl.has_animator) {
            world.add_component(id, AnimatorComponent{tpl.animator.animator_id, tpl.animator.speed, 1u});
            if (ctx.animators && !tpl.animator.initial_state.empty()) {
                (void)ctx.animators->play(tpl.animator.animator_id, tpl.animator.initial_state);
            }
        }

        if (tpl.has_script) {
            ScriptComponent sc{};
            const size_t n = std::min(tpl.script.module.size(), sizeof(sc.module) - 1);
            std::memcpy(sc.module, tpl.script.module.data(), n);
            sc.module[n] = '\0';
            sc.flags = 1u;
            world.add_component(id, sc);
        }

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
                                                       EntityId root_parent,
                                                       const SceneSpawnContext& ctx) noexcept {
    return spawn_templates(world, prefab.entities, offset, root_parent, ctx);
}

std::vector<EntityId> SceneManager::load_additive(EcsWorld& world, const SceneAsset& scene,
                                                  const SceneSpawnContext& ctx) noexcept {
    auto entities = spawn_templates(world, scene.entities, {0.0f, 0.0f, 0.0f}, EntityId::null(), ctx);
    auto& bucket = loaded_scenes_[scene.name];
    bucket.insert(bucket.end(), entities.begin(), entities.end());
    if (active_scene_.empty()) active_scene_ = scene.name;
    return entities;
}

std::vector<EntityId> SceneManager::switch_scene(EcsWorld& world, const SceneAsset& scene,
                                                 const SceneSpawnContext& ctx) noexcept {
    if (!active_scene_.empty()) {
        unload_scene(world, active_scene_, ctx);
    }
    active_scene_ = scene.name;
    return load_additive(world, scene, ctx);
}

void SceneManager::unload_scene(EcsWorld& world, std::string_view scene_name,
                                const SceneSpawnContext& ctx) noexcept {
    auto it = loaded_scenes_.find(std::string(scene_name));
    if (it == loaded_scenes_.end()) return;
    for (EntityId id : it->second) {
        release_entity_resources(world, id, ctx);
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

void SceneManager::unload_all(EcsWorld& world, const SceneSpawnContext& ctx) noexcept {
    for (auto& [name, ents] : loaded_scenes_) {
        (void)name;
        for (EntityId id : ents) {
            release_entity_resources(world, id, ctx);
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
