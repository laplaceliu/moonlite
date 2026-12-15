#include "moonlite/editor/editor_session.hpp"

#include "moonlite/editor/play_mode_session.hpp"
#include "moonlite/editor/scene_document.hpp"
#include "moonlite/editor/undo_history.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace moonlite::editor {

namespace {

template <size_t N>
void copy_ref_string(char (&dst)[N], std::string_view src) noexcept {
    const size_t n = std::min(src.size(), N - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

} // namespace

// ============================================================================
// SceneDocument
// ============================================================================

SceneAsset SceneDocument::to_scene_asset() const noexcept {
    SceneAsset asset;
    asset.name = name;
    asset.entities = entities;
    asset.kind = kind;
    return asset;
}

SceneDocument SceneDocument::from_scene_asset(const SceneAsset& asset) noexcept {
    SceneDocument doc;
    doc.name = asset.name;
    doc.kind = asset.kind;
    doc.entities = asset.entities;
    return doc;
}

Prefab SceneDocument::to_prefab() const noexcept {
    Prefab prefab;
    prefab.name = name;
    prefab.entities = entities;
    return prefab;
}

SceneDocument SceneDocument::from_prefab(const Prefab& prefab) noexcept {
    SceneDocument doc;
    doc.name = prefab.name;
    doc.kind = SceneDocKind::Prefab;
    doc.entities = prefab.entities;
    return doc;
}

SceneDocument SceneDocument::capture_from_world(EcsWorld& world, std::string scene_name) noexcept {
    SceneDocument doc;
    doc.name = std::move(scene_name);

    std::vector<EntityId> ids;
    world.each<Transform>([&](EntityId id, Transform&) { ids.push_back(id); });
    std::unordered_map<uint32_t, int32_t> index_of;
    index_of.reserve(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        index_of[static_cast<uint32_t>(ids[i].to_bits())] = static_cast<int32_t>(i);
    }

    doc.entities.reserve(ids.size());
    for (EntityId id : ids) {
        SceneEntityTemplate t;
        t.name = "Entity_" + std::to_string(id.index);
        if (const auto* tr = world.try_get<Transform>(id)) t.transform = *tr;
        if (const auto* mr = world.try_get<MeshRenderer>(id)) {
            t.has_mesh = true;
            t.mesh = *mr;
        }
        if (const auto* rm = world.try_get<RenderMaterial>(id)) {
            t.has_material = true;
            t.material = *rm;
        }
        if (const auto* vel = world.try_get<Velocity>(id)) {
            t.has_velocity = true;
            t.velocity = *vel;
        }
        if (const auto* rb = world.try_get<RigidBodyComponent>(id)) {
            t.has_physics_body = true;
            t.physics_body.shape = static_cast<uint8_t>(rb->shape_type);
            t.physics_body.motion = rb->motion <= 2 ? rb->motion : static_cast<uint8_t>(rb->is_kinematic ? 2 : 1);
            t.physics_body.is_sensor = rb->is_sensor;
            t.physics_body.half_extents = rb->half_extents;
            t.physics_body.mass = rb->mass;
            t.physics_body.restitution = rb->restitution;
        }
        if (const auto* emitter = world.try_get<AudioEmitterComponent>(id)) {
            t.has_audio_emitter = true;
            t.audio_emitter.gain = emitter->gain;
            t.audio_emitter.frequency_hz = emitter->frequency_hz;
            t.audio_emitter.min_distance = emitter->min_distance;
            t.audio_emitter.max_distance = emitter->max_distance;
            t.audio_emitter.loop = static_cast<uint8_t>(emitter->loop != 0 ? 1 : 0);
        }
        if (const auto* refs = world.try_get<AssetRefComponent>(id)) {
            if (refs->mesh_guid[0] || refs->mesh_path[0] || refs->mesh_runtime_id != 0) {
                t.mesh_ref.guid = refs->mesh_guid;
                t.mesh_ref.path = refs->mesh_path;
                t.mesh_ref.runtime_id = refs->mesh_runtime_id;
            }
            if (refs->material_guid[0] || refs->material_path[0] || refs->material_runtime_id != 0) {
                t.material_ref.guid = refs->material_guid;
                t.material_ref.path = refs->material_path;
                t.material_ref.runtime_id = refs->material_runtime_id;
            }
        }
        if (const auto* light = world.try_get<LightComponent>(id)) {
            t.has_light = true;
            t.light.color = light->color;
            t.light.intensity = light->intensity;
            t.light.radius = light->radius;
            t.light.enabled = (light->flags & 1u) != 0 ? 1 : 0;
        }
        if (const auto* animator = world.try_get<AnimatorComponent>(id)) {
            t.has_animator = true;
            t.animator.animator_id = animator->animator_id;
            t.animator.speed = animator->speed;
        }
        if (const auto* script = world.try_get<ScriptComponent>(id)) {
            t.has_script = true;
            t.script.module = script->module;
        }
        if (const auto* parent = world.try_get<Parent>(id)) {
            const auto it = index_of.find(static_cast<uint32_t>(parent->entity.to_bits()));
            if (it != index_of.end()) t.parent_index = it->second;
        }
        doc.entities.push_back(std::move(t));
    }
    return doc;
}

void SceneDocument::restore_to_world(EcsWorld& world) const noexcept {
    (void)restore_to_world_ids(world);
}

std::vector<EntityId> SceneDocument::restore_to_world_ids(EcsWorld& world) const noexcept {
    std::vector<EntityId> alive_ids;
    world.each<Transform>([&](EntityId id, Transform&) { alive_ids.push_back(id); });
    for (EntityId id : alive_ids) {
        world.destroy(id);
    }

    std::vector<EntityId> spawned;
    spawned.reserve(entities.size());
    for (const auto& ed : entities) {
        const EntityId id = world.spawn();
        if (id.is_null()) break;
        Transform tr = ed.transform;
        tr.dirty = 1;
        (void)world.add_component<Transform>(id, tr);
        (void)world.add_component<WorldTransform>(id, WorldTransform{});
        if (ed.has_mesh) (void)world.add_component<MeshRenderer>(id, ed.mesh);
        if (ed.has_material) (void)world.add_component<RenderMaterial>(id, ed.material);
        if (ed.has_velocity) (void)world.add_component<Velocity>(id, ed.velocity);
        if (ed.has_physics_body) {
            (void)world.add_component<RigidBodyComponent>(id, RigidBodyComponent{
                0u, ed.physics_body.shape, ed.physics_body.mass,
                static_cast<uint8_t>(ed.physics_body.motion == 2u ? 1 : 0),
                ed.physics_body.is_sensor, ed.physics_body.motion, 0,
                ed.physics_body.half_extents, ed.physics_body.restitution});
        }
        if (ed.has_audio_emitter) {
            (void)world.add_component<AudioEmitterComponent>(id, AudioEmitterComponent{
                0u, ed.audio_emitter.gain, ed.audio_emitter.frequency_hz,
                ed.audio_emitter.min_distance, ed.audio_emitter.max_distance,
                static_cast<uint32_t>(ed.audio_emitter.loop != 0 ? 1 : 0)});
        }
        if (!ed.mesh_ref.empty() || !ed.material_ref.empty()) {
            AssetRefComponent refs{};
            copy_ref_string(refs.mesh_guid, ed.mesh_ref.guid);
            copy_ref_string(refs.mesh_path, ed.mesh_ref.path);
            refs.mesh_runtime_id = ed.mesh_ref.runtime_id;
            copy_ref_string(refs.material_guid, ed.material_ref.guid);
            copy_ref_string(refs.material_path, ed.material_ref.path);
            refs.material_runtime_id = ed.material_ref.runtime_id;
            (void)world.add_component<AssetRefComponent>(id, refs);
        }
        if (ed.has_light) {
            (void)world.add_component<LightComponent>(id, LightComponent{
                ed.light.color, ed.light.intensity, ed.light.radius, ed.light.enabled ? 1u : 0u});
        }
        if (ed.has_animator) {
            (void)world.add_component<AnimatorComponent>(id, AnimatorComponent{
                ed.animator.animator_id, ed.animator.speed, 1u});
        }
        if (ed.has_script) {
            ScriptComponent sc{};
            const size_t n = std::min(ed.script.module.size(), sizeof(sc.module) - 1);
            std::memcpy(sc.module, ed.script.module.data(), n);
            sc.module[n] = '\0';
            (void)world.add_component<ScriptComponent>(id, sc);
        }
        spawned.push_back(id);
    }

    for (size_t i = 0; i < spawned.size() && i < entities.size(); ++i) {
        const int32_t pidx = entities[i].parent_index;
        if (pidx >= 0 && static_cast<size_t>(pidx) < spawned.size()) {
            (void)world.add_component<Parent>(spawned[i], Parent{spawned[static_cast<size_t>(pidx)], 1, 0});
        }
    }
    world.flush_commands();
    return spawned;
}

Result<std::vector<std::byte>> SceneDocument::serialize() const noexcept {
    return to_scene_asset().serialize_binary();
}

Result<SceneDocument> SceneDocument::deserialize(std::span<const std::byte> data) noexcept {
    auto asset = SceneAsset::deserialize_binary(data);
    if (!asset) return std::unexpected(asset.error());
    return from_scene_asset(*asset);
}

Result<SceneDocument> SceneDocument::load_scene_or_prefab(std::span<const std::byte> data) noexcept {
    return deserialize(data);
}

// ============================================================================
// PlayModeSession
// ============================================================================

bool PlayModeSession::enter_play(EcsWorld& world) noexcept {
    if (playing_) return false;
    pre_play_snapshot_ = SceneDocument::capture_from_world(world, "PrePlaySnapshot");
    playing_ = true;
    return true;
}

bool PlayModeSession::exit_play_rollback(EcsWorld& world) noexcept {
    std::vector<EntityId> ignored;
    return exit_play_rollback_with_ids(world, ignored);
}

bool PlayModeSession::exit_play_rollback_with_ids(EcsWorld& world,
                                                   std::vector<EntityId>& out_ids) noexcept {
    if (!playing_) return false;
    out_ids = pre_play_snapshot_.restore_to_world_ids(world);
    playing_ = false;
    return true;
}

// ============================================================================
// UndoHistory
// ============================================================================

void UndoHistory::push_and_execute(std::unique_ptr<UndoCommand> cmd) noexcept {
    if (!cmd) return;
    if (cursor_ < stack_.size()) {
        stack_.erase(stack_.begin() + static_cast<ptrdiff_t>(cursor_), stack_.end());
    }
    cmd->execute();
    stack_.push_back(std::move(cmd));
    cursor_ = stack_.size();
}

bool UndoHistory::undo() noexcept {
    if (!can_undo()) return false;
    --cursor_;
    stack_[cursor_]->undo();
    return true;
}

bool UndoHistory::redo() noexcept {
    if (!can_redo()) return false;
    stack_[cursor_]->execute();
    ++cursor_;
    return true;
}

namespace {

constexpr uint32_t entity_key(EntityId id) noexcept {
    return static_cast<uint32_t>(id.to_bits());
}

bool ray_aabb(const Ray& ray, const Vec3& mn, const Vec3& mx, float& out_t) noexcept {
    float tmin = 0.0f;
    float tmax = std::numeric_limits<float>::max();
    const float origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const float dir[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const float lo[3] = {mn.x, mn.y, mn.z};
    const float hi[3] = {mx.x, mx.y, mx.z};
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(dir[i]) < 1e-8f) {
            if (origin[i] < lo[i] || origin[i] > hi[i]) return false;
            continue;
        }
        float t1 = (lo[i] - origin[i]) / dir[i];
        float t2 = (hi[i] - origin[i]) / dir[i];
        if (t1 > t2) std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        if (tmin > tmax) return false;
    }
    if (tmax < 0.0f) return false;
    out_t = tmin;
    return true;
}

Vec3 axis_vector(GizmoAxis axis) noexcept {
    switch (axis) {
        case GizmoAxis::X: return {1.0f, 0.0f, 0.0f};
        case GizmoAxis::Y: return {0.0f, 1.0f, 0.0f};
        case GizmoAxis::Z: return {0.0f, 0.0f, 1.0f};
        default: return {0.0f, 0.0f, 0.0f};
    }
}

// Closest parameter t along the infinite axis line (origin + t*axis) to a ray.
float ray_axis_param(const Ray& ray, const Vec3& origin, const Vec3& axis) noexcept {
    const Vec3 w0 = origin - ray.origin;
    const float b = Vec3::dot(axis, ray.direction);
    const float d = Vec3::dot(axis, w0);
    const float e = Vec3::dot(ray.direction, w0);
    const float denom = 1.0f - b * b;
    if (std::fabs(denom) < 1e-5f) return d;
    return (b * e - d) / denom;
}

bool ray_plane(const Ray& ray, const Vec3& origin, const Vec3& normal, Vec3& out_hit) noexcept {
    const float denom = Vec3::dot(ray.direction, normal);
    if (std::fabs(denom) < 1e-6f) return false;
    const float t = Vec3::dot(origin - ray.origin, normal) / denom;
    if (t < 0.0f) return false;
    out_hit = ray.origin + ray.direction * t;
    return true;
}

Vec3 camera_forward(const render::CameraState& cam) noexcept {
    const Vec3 d = cam.target - cam.position;
    const float len = std::sqrt(Vec3::dot(d, d));
    return len > 1e-6f ? d * (1.0f / len) : Vec3{0.0f, 0.0f, -1.0f};
}

} // namespace

// ============================================================================
// EditorSession
// ============================================================================

Ray EditorSession::screen_ray(const render::CameraState& cam, float px, float py,
                              float width, float height) const noexcept {
    const float w = width > 1.0f ? width : 1.0f;
    const float h = height > 1.0f ? height : 1.0f;
    const float ndc_x = (px / w) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - (py / h) * 2.0f;
    const Vec3 f = camera_forward(cam);
    const Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 r = Vec3::cross(f, up);
    const float rlen = std::sqrt(Vec3::dot(r, r));
    r = rlen > 1e-6f ? r * (1.0f / rlen) : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 u = Vec3::cross(r, f);
    const float aspect = w / h;
    const float tan_half = std::tan(cam.fov_y_rad * 0.5f);
    const Vec3 dir = (f + r * (ndc_x * tan_half * aspect) + u * (ndc_y * tan_half)).normalized();
    return Ray{cam.position, dir};
}

bool EditorSession::world_to_screen(const render::CameraState& cam, const Vec3& world,
                                    float width, float height, float& out_px, float& out_py) const noexcept {
    const float w = width > 1.0f ? width : 1.0f;
    const float h = height > 1.0f ? height : 1.0f;
    const Mat4 view = Mat4::look_at(cam.position, cam.target, {0.0f, 1.0f, 0.0f});
    const Vec3 v = view.transform_point(world);
    const float depth = -v.z;
    if (depth <= 1e-4f) return false;
    const float aspect = w / h;
    const float tan_half = std::tan(cam.fov_y_rad * 0.5f);
    const float ndc_x = v.x / (depth * tan_half * aspect);
    const float ndc_y = v.y / (depth * tan_half);
    out_px = (ndc_x * 0.5f + 0.5f) * w;
    out_py = (0.5f - ndc_y * 0.5f) * h;
    return true;
}

EntityId EditorSession::pick_entity(const render::CameraState& cam, float px, float py,
                                    float width, float height) const noexcept {
    const Ray ray = screen_ray(cam, px, py, width, height);
    EntityId best = EntityId::null();
    float best_t = std::numeric_limits<float>::max();
    const_cast<EcsWorld&>(world_).each<Transform>([&](EntityId id, Transform& t) {
        if (const auto* mr = world_.try_get<MeshRenderer>(id)) {
            if ((mr->flags & 1u) == 0u) return;
        }
        const Vec3 half{std::fabs(t.scale.x) * 0.5f, std::fabs(t.scale.y) * 0.5f,
                        std::fabs(t.scale.z) * 0.5f};
        float hit_t = 0.0f;
        if (ray_aabb(ray, t.position - half, t.position + half, hit_t) && hit_t < best_t) {
            best_t = hit_t;
            best = id;
        }
    });
    return best;
}

EntityId EditorSession::pick_entity_gpu(render::ForwardPlusRenderer& renderer, rhi::RhiDevice& device,
                                        uint32_t px, uint32_t py) noexcept {
    const EntityId id = renderer.pick_entity_at(device, px, py);
    if (!id.is_null() && world_.is_alive(id)) {
        selected_ = id;
        return id;
    }
    return EntityId::null();
}

std::vector<EntityId> EditorSession::pick_entities_rect(render::ForwardPlusRenderer& renderer,
                                                       rhi::RhiDevice& device, uint32_t x, uint32_t y,
                                                       uint32_t width, uint32_t height) noexcept {
    auto raw = renderer.pick_entities_rect(device, x, y, width, height);
    std::vector<EntityId> out;
    out.reserve(raw.size());
    for (EntityId id : raw) {
        if (world_.is_alive(id)) out.push_back(id);
    }
    return out;
}

std::vector<EntityId> EditorSession::select_in_rect(render::ForwardPlusRenderer& renderer,
                                                    rhi::RhiDevice& device, uint32_t x, uint32_t y,
                                                    uint32_t width, uint32_t height) noexcept {
    auto ids = pick_entities_rect(renderer, device, x, y, width, height);
    selected_ = ids.empty() ? EntityId::null() : ids.front();
    return ids;
}

EntityId EditorSession::create_entity(std::string_view name, const Transform& initial) noexcept {
    const EntityId id = world_.spawn();
    if (id.is_null()) return id;
    Transform t = initial;
    t.dirty = 1;
    (void)world_.add_component<Transform>(id, t);
    (void)world_.add_component<WorldTransform>(id, WorldTransform{});
    names_[entity_key(id)] = std::string(name.empty() ? ("Entity_" + std::to_string(id.index)) : name);
    world_.flush_commands();
    return id;
}

bool EditorSession::destroy_entity(EntityId id) noexcept {
    if (!world_.is_alive(id)) return false;
    if (gizmo_dragging_ && gizmo_target_ == id) cancel_gizmo_drag();
    if (selected_ == id) selected_ = EntityId::null();
    names_.erase(entity_key(id));
    const bool ok = world_.destroy(id);
    world_.flush_commands();
    return ok;
}

bool EditorSession::set_parent(EntityId child, EntityId parent) noexcept {
    if (!world_.is_alive(child)) return false;
    if (parent.is_null()) {
        (void)world_.remove_component<Parent>(child);
        return true;
    }
    if (!world_.is_alive(parent) || child == parent) return false;
    // Reject cycles.
    EntityId walk = parent;
    int guard = 0;
    while (!walk.is_null() && guard++ < 1024) {
        if (walk == child) return false;
        const auto* p = world_.try_get<Parent>(walk);
        walk = p ? p->entity : EntityId::null();
    }
    (void)world_.add_component<Parent>(child, Parent{parent, 1, 0});
    return true;
}

bool EditorSession::set_entity_name(EntityId id, std::string_view name) noexcept {
    if (!world_.is_alive(id)) return false;
    names_[entity_key(id)] = std::string(name);
    return true;
}

std::string EditorSession::entity_name(EntityId id) const {
    const auto it = names_.find(entity_key(id));
    if (it != names_.end()) return it->second;
    return "Entity_" + std::to_string(id.index);
}

std::vector<EditorEntityRow> EditorSession::hierarchy() const {
    std::vector<EditorEntityRow> rows;
    auto& world = const_cast<EcsWorld&>(world_);
    world.each<Transform>([&](EntityId id, Transform&) {
        EditorEntityRow row{};
        row.id = id;
        row.name = entity_name(id);
        row.selected = (id == selected_);
        if (const auto* p = world.try_get<Parent>(id)) {
            row.parent = p->entity;
            int depth = 1;
            EntityId walk = p->entity;
            int guard = 0;
            while (!walk.is_null() && guard++ < 1024) {
                const auto* pp = world.try_get<Parent>(walk);
                if (!pp) break;
                ++depth;
                walk = pp->entity;
            }
            row.depth = depth;
        }
        row.has_mesh = world.try_get<MeshRenderer>(id) != nullptr;
        row.has_material = world.try_get<RenderMaterial>(id) != nullptr;
        row.has_light = world.try_get<LightComponent>(id) != nullptr;
        row.has_script = world.try_get<ScriptComponent>(id) != nullptr;
        rows.push_back(std::move(row));
    });
    std::sort(rows.begin(), rows.end(), [](const EditorEntityRow& a, const EditorEntityRow& b) {
        if (a.depth != b.depth) return a.depth < b.depth;
        return a.id.index < b.id.index;
    });
    return rows;
}

void EditorSession::select(EntityId id) noexcept {
    if (id.is_null() || world_.is_alive(id)) selected_ = id;
    else selected_ = EntityId::null();
}

bool EditorSession::begin_gizmo_drag(EntityId target, GizmoMode mode, GizmoAxis axis,
                                     const Ray& ray) noexcept {
    if (!world_.is_alive(target) || axis == GizmoAxis::None) return false;
    const auto* transform = world_.try_get<Transform>(target);
    if (!transform) return false;
    gizmo_target_ = target;
    gizmo_active_mode_ = mode;
    gizmo_axis_ = axis;
    gizmo_original_ = *transform;
    gizmo_preview_ = *transform;
    gizmo_origin_ = transform->position;
    const Vec3 a = axis_vector(axis);
    gizmo_start_param_ = ray_axis_param(ray, gizmo_origin_, a);
    if (mode == GizmoMode::Rotate) {
        Vec3 hit{};
        if (!ray_plane(ray, gizmo_origin_, a, hit)) return false;
        gizmo_start_vec_ = hit - gizmo_origin_;
        if (Vec3::dot(gizmo_start_vec_, gizmo_start_vec_) < 1e-8f) return false;
    }
    gizmo_dragging_ = true;
    selected_ = target;
    return true;
}

bool EditorSession::update_gizmo_drag(const Ray& ray, bool snap, float snap_step) noexcept {
    if (!gizmo_dragging_ || !world_.is_alive(gizmo_target_)) return false;
    auto* transform = world_.try_get_mut<Transform>(gizmo_target_);
    if (!transform) return false;
    const Vec3 axis = axis_vector(gizmo_axis_);
    if (gizmo_active_mode_ == GizmoMode::Translate) {
        float delta = ray_axis_param(ray, gizmo_origin_, axis) - gizmo_start_param_;
        if (snap && snap_step > 0.0f) delta = std::round(delta / snap_step) * snap_step;
        gizmo_preview_ = gizmo_original_;
        gizmo_preview_.position = gizmo_original_.position + axis * delta;
    } else if (gizmo_active_mode_ == GizmoMode::Rotate) {
        Vec3 hit{};
        if (!ray_plane(ray, gizmo_origin_, axis, hit)) return false;
        const Vec3 cur = hit - gizmo_origin_;
        if (Vec3::dot(cur, cur) < 1e-8f) return false;
        const float angle = std::atan2(Vec3::dot(Vec3::cross(gizmo_start_vec_, cur), axis),
                                       Vec3::dot(gizmo_start_vec_, cur));
        float snapped_angle = angle;
        if (snap) {
            const float step = snap_step > 0.0f ? snap_step : 0.2617994f; // 15 degrees
            snapped_angle = std::round(angle / step) * step;
        }
        const Quat delta_q = Quat::from_axis_angle(axis, snapped_angle);
        gizmo_preview_ = gizmo_original_;
        gizmo_preview_.rotation = (delta_q * gizmo_original_.rotation).normalized();
    } else { // Scale
        const float delta = ray_axis_param(ray, gizmo_origin_, axis) - gizmo_start_param_;
        float factor = 1.0f + delta;
        if (snap && snap_step > 0.0f) factor = std::round(factor / snap_step) * snap_step;
        factor = std::max(0.01f, factor);
        gizmo_preview_ = gizmo_original_;
        if (gizmo_axis_ == GizmoAxis::X) gizmo_preview_.scale.x *= factor;
        else if (gizmo_axis_ == GizmoAxis::Y) gizmo_preview_.scale.y *= factor;
        else gizmo_preview_.scale.z *= factor;
    }
    gizmo_preview_.dirty = 1;
    *transform = gizmo_preview_;
    return true;
}

bool EditorSession::end_gizmo_drag() noexcept {
    if (!gizmo_dragging_) return false;
    gizmo_dragging_ = false;
    if (world_.is_alive(gizmo_target_)) {
        if (auto* t = world_.try_get_mut<Transform>(gizmo_target_)) {
            const Transform final_t = *t;
            if (std::fabs(final_t.position.x - gizmo_original_.position.x) > 1e-6f ||
                std::fabs(final_t.position.y - gizmo_original_.position.y) > 1e-6f ||
                std::fabs(final_t.position.z - gizmo_original_.position.z) > 1e-6f ||
                std::fabs(final_t.scale.x - gizmo_original_.scale.x) > 1e-6f ||
                std::fabs(final_t.scale.y - gizmo_original_.scale.y) > 1e-6f ||
                std::fabs(final_t.scale.z - gizmo_original_.scale.z) > 1e-6f ||
                std::fabs(final_t.rotation.x - gizmo_original_.rotation.x) > 1e-6f ||
                std::fabs(final_t.rotation.y - gizmo_original_.rotation.y) > 1e-6f ||
                std::fabs(final_t.rotation.z - gizmo_original_.rotation.z) > 1e-6f ||
                std::fabs(final_t.rotation.w - gizmo_original_.rotation.w) > 1e-6f) {
                record_transform(gizmo_target_, gizmo_original_, final_t);
            }
        }
    }
    gizmo_axis_ = GizmoAxis::None;
    return true;
}

void EditorSession::cancel_gizmo_drag() noexcept {
    if (!gizmo_dragging_) return;
    if (world_.is_alive(gizmo_target_)) {
        if (auto* t = world_.try_get_mut<Transform>(gizmo_target_)) *t = gizmo_original_;
    }
    gizmo_dragging_ = false;
    gizmo_axis_ = GizmoAxis::None;
}

void EditorSession::record_transform(EntityId id, const Transform& old_t, const Transform& new_t) noexcept {
    undo_.push_and_execute(std::make_unique<SetTransformCommand>(world_, id, old_t, new_t));
}

InspectorSnapshot EditorSession::inspect_selected() const noexcept {
    InspectorSnapshot snap{};
    (void)inspect_entity(selected_, snap);
    return snap;
}

bool EditorSession::inspect_entity(EntityId id, InspectorSnapshot& out) const noexcept {
    out = InspectorSnapshot{};
    if (id.is_null() || !world_.is_alive(id)) return false;
    const auto* t = world_.try_get<Transform>(id);
    if (!t) return false;
    out.id = id;
    out.valid = true;
    out.name = entity_name(id);
    out.transform = *t;
    if (const auto* m = world_.try_get<MeshRenderer>(id)) {
        out.has_mesh = true;
        out.mesh = *m;
    }
    if (const auto* rm = world_.try_get<RenderMaterial>(id)) {
        out.has_material = true;
        out.material = *rm;
    }
    if (const auto* l = world_.try_get<LightComponent>(id)) {
        out.has_light = true;
        out.light = *l;
    }
    if (const auto* sc = world_.try_get<ScriptComponent>(id)) {
        out.has_script = true;
        std::memcpy(out.script_module, sc->module, sizeof(out.script_module));
    }
    return true;
}

bool EditorSession::set_transform(EntityId id, const Transform& t, bool record_undo) noexcept {
    auto* cur = world_.try_get_mut<Transform>(id);
    if (!cur) return false;
    Transform next = t;
    next.dirty = 1;
    if (record_undo) {
        record_transform(id, *cur, next);
    } else {
        *cur = next;
    }
    return true;
}

bool EditorSession::set_material(EntityId id, const RenderMaterial& mat, bool record_undo) noexcept {
    if (!world_.is_alive(id)) return false;
    const auto* existing = world_.try_get<RenderMaterial>(id);
    if (record_undo) {
        undo_.push_and_execute(std::make_unique<SetMaterialCommand>(
            world_, id, existing ? *existing : RenderMaterial{}, mat, existing != nullptr));
    } else if (auto* m = world_.try_get_mut<RenderMaterial>(id)) {
        *m = mat;
    } else {
        (void)world_.add_component<RenderMaterial>(id, mat);
    }
    return true;
}

bool EditorSession::set_light(EntityId id, const LightComponent& light, bool record_undo) noexcept {
    if (!world_.is_alive(id)) return false;
    const auto* existing = world_.try_get<LightComponent>(id);
    if (record_undo) {
        undo_.push_and_execute(std::make_unique<SetLightCommand>(
            world_, id, existing ? *existing : LightComponent{}, light, existing != nullptr));
    } else if (auto* l = world_.try_get_mut<LightComponent>(id)) {
        *l = light;
    } else {
        (void)world_.add_component<LightComponent>(id, light);
    }
    return true;
}

bool EditorSession::attach_mesh(EntityId id, uint32_t mesh_id, uint32_t material_id) noexcept {
    if (!world_.is_alive(id)) return false;
    return world_.add_component<MeshRenderer>(id, MeshRenderer{mesh_id, material_id, 1u});
}

bool EditorSession::attach_script(EntityId id, std::string_view module) noexcept {
    if (!world_.is_alive(id)) return false;
    ScriptComponent sc{};
    const size_t n = std::min(module.size(), sizeof(sc.module) - 1);
    std::memcpy(sc.module, module.data(), n);
    sc.module[n] = '\0';
    return world_.add_component<ScriptComponent>(id, sc);
}

bool EditorSession::enter_play() noexcept {
    if (play_.is_playing()) return false;
    pre_play_names_.clear();
    world_.each<Transform>([&](EntityId id, Transform&) { pre_play_names_.push_back(entity_name(id)); });
    pre_play_selection_index_ = selected_scene_index();
    const bool ok = play_.enter_play(world_);
    if (ok) {
        gizmo_dragging_ = false;
        undo_.clear();
    }
    return ok;
}

bool EditorSession::exit_play_rollback() noexcept {
    if (!play_.is_playing()) return false;
    std::vector<EntityId> ids;
    const bool ok = play_.exit_play_rollback_with_ids(world_, ids);
    selected_ = EntityId::null();
    gizmo_dragging_ = false;
    undo_.clear();
    names_.clear();
    if (ok) {
        // Snapshot restoration returns spawned IDs in document order; reattach display names.
        for (size_t i = 0; i < ids.size() && i < pre_play_names_.size(); ++i) {
            names_[entity_key(ids[i])] = pre_play_names_[i];
        }
        if (pre_play_selection_index_ >= 0 &&
            static_cast<size_t>(pre_play_selection_index_) < ids.size()) {
            selected_ = ids[static_cast<size_t>(pre_play_selection_index_)];
        }
    }
    pre_play_names_.clear();
    pre_play_selection_index_ = -1;
    return ok;
}

SceneDocument EditorSession::capture_scene(std::string_view name) const noexcept {
    SceneDocument doc;
    doc.name = std::string(name);
    doc.kind = scene_kind_;
    std::vector<EntityId> ids;
    auto& world = const_cast<EcsWorld&>(world_);
    world.each<Transform>([&](EntityId id, Transform&) { ids.push_back(id); });
    std::sort(ids.begin(), ids.end(), [](EntityId a, EntityId b) { return a.index < b.index; });
    std::unordered_map<uint32_t, int32_t> index_of;
    index_of.reserve(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) index_of[entity_key(ids[i])] = static_cast<int32_t>(i);
    doc.entities.reserve(ids.size());
    for (EntityId id : ids) {
        SceneEntityTemplate t;
        t.name = entity_name(id);
        if (const auto* tr = world.try_get<Transform>(id)) t.transform = *tr;
        if (const auto* mr = world.try_get<MeshRenderer>(id)) {
            t.has_mesh = true;
            t.mesh = *mr;
        }
        if (const auto* rm = world.try_get<RenderMaterial>(id)) {
            t.has_material = true;
            t.material = *rm;
        }
        if (const auto* vel = world.try_get<Velocity>(id)) {
            t.has_velocity = true;
            t.velocity = *vel;
        }
        if (const auto* rb = world.try_get<RigidBodyComponent>(id)) {
            t.has_physics_body = true;
            t.physics_body.shape = static_cast<uint8_t>(rb->shape_type);
            t.physics_body.motion = rb->motion <= 2 ? rb->motion : static_cast<uint8_t>(rb->is_kinematic ? 2 : 1);
            t.physics_body.is_sensor = rb->is_sensor;
            t.physics_body.half_extents = rb->half_extents;
            t.physics_body.mass = rb->mass;
            t.physics_body.restitution = rb->restitution;
        }
        if (const auto* emitter = world.try_get<AudioEmitterComponent>(id)) {
            t.has_audio_emitter = true;
            t.audio_emitter.gain = emitter->gain;
            t.audio_emitter.frequency_hz = emitter->frequency_hz;
            t.audio_emitter.min_distance = emitter->min_distance;
            t.audio_emitter.max_distance = emitter->max_distance;
            t.audio_emitter.loop = static_cast<uint8_t>(emitter->loop != 0 ? 1 : 0);
        }
        if (const auto* refs = world.try_get<AssetRefComponent>(id)) {
            if (refs->mesh_guid[0] || refs->mesh_path[0] || refs->mesh_runtime_id != 0) {
                t.mesh_ref.guid = refs->mesh_guid;
                t.mesh_ref.path = refs->mesh_path;
                t.mesh_ref.runtime_id = refs->mesh_runtime_id;
            }
            if (refs->material_guid[0] || refs->material_path[0] || refs->material_runtime_id != 0) {
                t.material_ref.guid = refs->material_guid;
                t.material_ref.path = refs->material_path;
                t.material_ref.runtime_id = refs->material_runtime_id;
            }
        }
        if (const auto* light = world.try_get<LightComponent>(id)) {
            t.has_light = true;
            t.light.color = light->color;
            t.light.intensity = light->intensity;
            t.light.radius = light->radius;
            t.light.enabled = (light->flags & 1u) != 0 ? 1 : 0;
        }
        if (const auto* animator = world.try_get<AnimatorComponent>(id)) {
            t.has_animator = true;
            t.animator.animator_id = animator->animator_id;
            t.animator.speed = animator->speed;
        }
        if (const auto* script = world.try_get<ScriptComponent>(id)) {
            t.has_script = true;
            t.script.module = script->module;
        }
        if (const auto* parent = world.try_get<Parent>(id)) {
            const auto it = index_of.find(entity_key(parent->entity));
            if (it != index_of.end()) t.parent_index = it->second;
        }
        doc.entities.push_back(std::move(t));
    }
    return doc;
}

bool EditorSession::load_scene(const SceneDocument& doc) noexcept {
    const auto ids = doc.restore_to_world_ids(world_);
    names_.clear();
    selected_ = EntityId::null();
    undo_.clear();
    gizmo_dragging_ = false;
    play_ = PlayModeSession{};
    scene_kind_ = doc.kind;
    for (size_t i = 0; i < ids.size() && i < doc.entities.size(); ++i) {
        names_[entity_key(ids[i])] = doc.entities[i].name.empty()
                                         ? ("Entity_" + std::to_string(ids[i].index))
                                         : doc.entities[i].name;
    }
    return true;
}

int32_t EditorSession::selected_scene_index() const noexcept {
    if (selected_.is_null() || !world_.is_alive(selected_)) return -1;
    if (!world_.try_get<Transform>(selected_)) return -1;
    int32_t index = 0;
    auto& world = const_cast<EcsWorld&>(world_);
    world.each<Transform>([&](EntityId id, Transform&) {
        if (id.index < selected_.index) ++index;
    });
    return index;
}

std::vector<EntityId> EditorSession::scene_entity_ids() const noexcept {
    std::vector<EntityId> ids;
    auto& world = const_cast<EcsWorld&>(world_);
    world.each<Transform>([&](EntityId id, Transform&) { ids.push_back(id); });
    std::sort(ids.begin(), ids.end(), [](EntityId a, EntityId b) { return a.index < b.index; });
    return ids;
}

void EditorSession::restore_history_snapshot(const SceneDocument& doc,
                                             const std::vector<EntityId>& entity_ids,
                                             int32_t selected_index) noexcept {
    std::vector<EntityId> spawned;
    spawned.reserve(doc.entities.size());
    for (size_t i = 0; i < doc.entities.size(); ++i) {
        const EntityId preferred = i < entity_ids.size() ? entity_ids[i] : EntityId::null();
        EntityId id = world_.is_alive(preferred) ? preferred : world_.spawn();
        if (id.is_null()) break;
        spawned.push_back(id);
        // Strip known components so this becomes an exact restore while preserving the EntityId.
        (void)world_.remove_component<Transform>(id);
        (void)world_.remove_component<WorldTransform>(id);
        (void)world_.remove_component<MeshRenderer>(id);
        (void)world_.remove_component<RenderMaterial>(id);
        (void)world_.remove_component<Velocity>(id);
        (void)world_.remove_component<LightComponent>(id);
        (void)world_.remove_component<AnimatorComponent>(id);
        (void)world_.remove_component<ScriptComponent>(id);
        (void)world_.remove_component<AudioEmitterComponent>(id);
        (void)world_.remove_component<RigidBodyComponent>(id);
        (void)world_.remove_component<AssetRefComponent>(id);
        (void)world_.remove_component<Parent>(id);
        const auto& ed = doc.entities[i];
        Transform tr = ed.transform;
        tr.dirty = 1;
        (void)world_.add_component<Transform>(id, tr);
        (void)world_.add_component<WorldTransform>(id, WorldTransform{});
        if (ed.has_mesh) (void)world_.add_component<MeshRenderer>(id, ed.mesh);
        if (ed.has_material) (void)world_.add_component<RenderMaterial>(id, ed.material);
        if (ed.has_velocity) (void)world_.add_component<Velocity>(id, ed.velocity);
        if (ed.has_physics_body) {
            (void)world_.add_component<RigidBodyComponent>(id, RigidBodyComponent{
                0u, ed.physics_body.shape, ed.physics_body.mass,
                static_cast<uint8_t>(ed.physics_body.motion == 2u ? 1 : 0),
                ed.physics_body.is_sensor, ed.physics_body.motion, 0,
                ed.physics_body.half_extents, ed.physics_body.restitution});
        }
        if (ed.has_audio_emitter) {
            (void)world_.add_component<AudioEmitterComponent>(id, AudioEmitterComponent{
                0u, ed.audio_emitter.gain, ed.audio_emitter.frequency_hz,
                ed.audio_emitter.min_distance, ed.audio_emitter.max_distance,
                static_cast<uint32_t>(ed.audio_emitter.loop != 0 ? 1 : 0)});
        }
        if (!ed.mesh_ref.empty() || !ed.material_ref.empty()) {
            AssetRefComponent refs{};
            copy_ref_string(refs.mesh_guid, ed.mesh_ref.guid);
            copy_ref_string(refs.mesh_path, ed.mesh_ref.path);
            refs.mesh_runtime_id = ed.mesh_ref.runtime_id;
            copy_ref_string(refs.material_guid, ed.material_ref.guid);
            copy_ref_string(refs.material_path, ed.material_ref.path);
            refs.material_runtime_id = ed.material_ref.runtime_id;
            (void)world_.add_component<AssetRefComponent>(id, refs);
        }
        if (ed.has_light) {
            (void)world_.add_component<LightComponent>(id, LightComponent{
                ed.light.color, ed.light.intensity, ed.light.radius, ed.light.enabled ? 1u : 0u});
        }
        if (ed.has_animator) {
            (void)world_.add_component<AnimatorComponent>(id, AnimatorComponent{
                ed.animator.animator_id, ed.animator.speed, 1u});
        }
        if (ed.has_script) {
            ScriptComponent sc{};
            const size_t n = std::min(ed.script.module.size(), sizeof(sc.module) - 1);
            std::memcpy(sc.module, ed.script.module.data(), n);
            sc.module[n] = '\0';
            (void)world_.add_component<ScriptComponent>(id, sc);
        }
    }

    // Remove entities that did not exist in the snapshot (e.g. undo of EntityCreate).
    std::vector<EntityId> to_remove;
    world_.each<Transform>([&](EntityId id, Transform&) {
        bool keep = false;
        for (EntityId k : spawned) {
            if (k == id) { keep = true; break; }
        }
        if (!keep) to_remove.push_back(id);
    });
    for (EntityId id : to_remove) {
        (void)world_.destroy(id);
    }

    // Wire parent relations in a second pass.
    for (size_t i = 0; i < spawned.size() && i < doc.entities.size(); ++i) {
        const int32_t pidx = doc.entities[i].parent_index;
        if (pidx >= 0 && static_cast<size_t>(pidx) < spawned.size()) {
            (void)world_.add_component<Parent>(spawned[i], Parent{spawned[static_cast<size_t>(pidx)], 1, 0});
        }
    }

    names_.clear();
    undo_.clear();
    gizmo_dragging_ = false;
    play_ = PlayModeSession{};
    scene_kind_ = doc.kind;
    selected_ = EntityId::null();
    for (size_t i = 0; i < spawned.size() && i < doc.entities.size(); ++i) {
        names_[entity_key(spawned[i])] = doc.entities[i].name.empty()
                                             ? ("Entity_" + std::to_string(spawned[i].index))
                                             : doc.entities[i].name;
    }
    if (selected_index >= 0 && static_cast<size_t>(selected_index) < spawned.size()) {
        selected_ = spawned[static_cast<size_t>(selected_index)];
    }
    world_.flush_commands();
}

bool EditorSession::undo_last() noexcept {
    if (!undo_.undo()) return false;
    return true;
}

bool EditorSession::redo_last() noexcept {
    if (!undo_.redo()) return false;
    return true;
}

} // namespace moonlite::editor
