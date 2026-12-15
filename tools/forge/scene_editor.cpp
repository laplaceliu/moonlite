#include "scene_editor.hpp"

#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <unordered_map>

namespace moonlite::forge {

namespace {

// Deterministic Gear table for FastCDC rolling hash
constexpr std::array<uint64_t, 256> make_gear_table() noexcept {
    std::array<uint64_t, 256> tbl{};
    uint64_t s = 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0; i < 256; ++i) {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        tbl[i] = s * 0x2545F4914F6CDD1DULL;
    }
    return tbl;
}

constexpr auto kGearTable = make_gear_table();

bool read_bytes_file(const std::filesystem::path& p, std::vector<std::byte>& out) noexcept {
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::rewind(f);
    if (sz < 0) {
        std::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    const bool ok = (sz == 0) || std::fread(out.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz);
    std::fclose(f);
    return ok;
}

bool write_bytes_file(const std::filesystem::path& p, std::span<const std::byte> data) noexcept {
    std::FILE* f = std::fopen(p.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

std::string b64_encode(std::span<const std::byte> data) noexcept {
    static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const uint32_t b0 = static_cast<uint8_t>(data[i]);
        const uint32_t b1 = (i + 1 < data.size()) ? static_cast<uint8_t>(data[i + 1]) : 0u;
        const uint32_t b2 = (i + 2 < data.size()) ? static_cast<uint8_t>(data[i + 2]) : 0u;
        const uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(t >> 18) & 0x3F]);
        out.push_back(kTbl[(t >> 12) & 0x3F]);
        out.push_back((i + 1 < data.size()) ? kTbl[(t >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < data.size()) ? kTbl[t & 0x3F] : '=');
    }
    return out;
}

} // namespace

std::vector<CdcChunkInfo> fastcdc_split(std::span<const std::byte> data,
                                        uint32_t min_sz,
                                        uint32_t avg_sz,
                                        uint32_t max_sz) noexcept {
    std::vector<CdcChunkInfo> chunks;
    if (data.empty()) return chunks;
    min_sz = std::max<uint32_t>(256, min_sz);
    avg_sz = std::max(min_sz, avg_sz);
    max_sz = std::max(avg_sz, max_sz);

    const uint64_t mask_s = (uint64_t(avg_sz) * 2ULL) - 1ULL;
    const uint64_t mask_l = std::max<uint64_t>(1ULL, (uint64_t(avg_sz) / 2ULL) - 1ULL);

    size_t offset = 0;
    while (offset < data.size()) {
        const size_t rem = data.size() - offset;
        if (rem <= min_sz) {
            const auto sl = data.subspan(offset, rem);
            chunks.push_back(CdcChunkInfo{offset, rem, blake3_256(sl)});
            break;
        }
        const size_t normal_end = std::min(rem, size_t(avg_sz));
        const size_t max_end = std::min(rem, size_t(max_sz));
        size_t cut = max_end;
        uint64_t fp = 0;

        size_t i = min_sz;
        for (; i < normal_end; ++i) {
            fp = (fp << 1) + kGearTable[static_cast<uint8_t>(data[offset + i])];
            if ((fp & mask_s) == 0) {
                cut = i + 1;
                break;
            }
        }
        if (cut == max_end && i < max_end) {
            for (; i < max_end; ++i) {
                fp = (fp << 1) + kGearTable[static_cast<uint8_t>(data[offset + i])];
                if ((fp & mask_l) == 0) {
                    cut = i + 1;
                    break;
                }
            }
        }
        const auto sl = data.subspan(offset, cut);
        chunks.push_back(CdcChunkInfo{offset, cut, blake3_256(sl)});
        offset += cut;
    }
    return chunks;
}

Result<PublishBundleResult> publish_gpak_bundle(std::string_view project_dir,
                                                std::string_view out_dir,
                                                std::string_view entry_module) noexcept {
    const std::filesystem::path in_root(project_dir);
    const std::filesystem::path out_root(out_dir);
    std::error_code ec;
    if (!std::filesystem::exists(in_root, ec)) {
        return make_error(ErrorCode::NotFound, "publish input directory missing");
    }
    std::filesystem::create_directories(out_root / "chunks", ec);

    GpakBuildInput input;
    input.manifest.engine_major = 0;
    input.manifest.engine_minor = 1;
    input.manifest.api_version = 1;
    input.manifest.bytecode_version = 6;
    input.manifest.entry_module = std::string(entry_module);
    input.manifest.title = in_root.filename().empty() ? "MoonLite Game" : in_root.filename().string();
    input.enable_zstd = true;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(in_root, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::vector<std::byte> bytes;
        if (!read_bytes_file(entry.path(), bytes)) continue;
        std::string vpath = std::filesystem::relative(entry.path(), in_root, ec).generic_string();
        ChunkPriority prio = ChunkPriority::Essential;
        if (entry.path().extension() == ".luau") {
            auto bc = script::LuauVm::compile_source(
                std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), 2);
            if (!bc) return std::unexpected(bc.error());
            bytes = std::move(*bc);
            vpath += "c";
            prio = ChunkPriority::Bytecode;
        } else if (entry.path().extension() == ".ktx2" || entry.path().extension() == ".mesh") {
            prio = ChunkPriority::Streaming;
        }
        input.chunks.push_back(GpakInputChunk{std::move(vpath), prio, std::move(bytes)});
    }

    auto packed = GpakPackage::pack(input);
    if (!packed) return std::unexpected(packed.error());

    const auto gpak_path = out_root / "game.gpak";
    if (!write_bytes_file(gpak_path, *packed)) {
        return make_error(ErrorCode::IoError, "failed to write published .gpak");
    }

    const Hash256 gpak_hash = blake3_256(*packed);
    const std::string sri = "blake3-" + b64_encode(std::as_bytes(std::span{gpak_hash}));
    const auto cdc = fastcdc_split(*packed);

    for (const auto& c : cdc) {
        const std::string cname = hash_to_hex(c.blake3) + ".cdc";
        (void)write_bytes_file(out_root / "chunks" / cname,
                               std::span<const std::byte>(packed->data() + c.offset, c.size));
    }

    std::string manifest_json = "{\n";
    manifest_json += "  \"title\": \"" + input.manifest.title + "\",\n";
    manifest_json += "  \"engine\": \"0.1\",\n";
    manifest_json += "  \"entry_module\": \"" + input.manifest.entry_module + "\",\n";
    manifest_json += "  \"gpak\": \"game.gpak\",\n";
    manifest_json += "  \"size\": " + std::to_string(packed->size()) + ",\n";
    manifest_json += "  \"integrity\": \"" + sri + "\",\n";
    manifest_json += "  \"fastcdc_chunks\": [\n";
    for (size_t i = 0; i < cdc.size(); ++i) {
        manifest_json += "    {\"offset\": " + std::to_string(cdc[i].offset) +
                         ", \"size\": " + std::to_string(cdc[i].size) +
                         ", \"blake3\": \"" + hash_to_hex(cdc[i].blake3) + "\"}";
        manifest_json += (i + 1 < cdc.size()) ? ",\n" : "\n";
    }
    manifest_json += "  ]\n}\n";

    const auto man_path = out_root / "publish_manifest.json";
    if (!write_bytes_file(man_path, std::as_bytes(std::span{manifest_json.data(), manifest_json.size()}))) {
        return make_error(ErrorCode::IoError, "failed to write publish_manifest.json");
    }

    return PublishBundleResult{
        gpak_path.string(),
        man_path.string(),
        static_cast<uint32_t>(input.chunks.size()),
        static_cast<uint32_t>(cdc.size()),
        packed->size(),
        gpak_hash,
    };
}

SceneAsset SceneDocument::to_scene_asset() const noexcept {
    SceneAsset asset;
    asset.name = name;
    asset.entities = entities;
    return asset;
}

SceneDocument SceneDocument::from_scene_asset(const SceneAsset& asset) noexcept {
    SceneDocument doc;
    doc.name = asset.name;
    doc.entities = asset.entities;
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
        if (const auto* p = world_.try_get<Parent>(id)) {
            row.parent = p->entity;
            int depth = 1;
            EntityId walk = p->entity;
            int guard = 0;
            while (!walk.is_null() && guard++ < 1024) {
                const auto* pp = world_.try_get<Parent>(walk);
                if (!pp) break;
                ++depth;
                walk = pp->entity;
            }
            row.depth = depth;
        }
        row.has_mesh = world_.try_get<MeshRenderer>(id) != nullptr;
        row.has_material = world_.try_get<RenderMaterial>(id) != nullptr;
        row.has_light = world_.try_get<LightComponent>(id) != nullptr;
        row.has_script = world_.try_get<ScriptComponent>(id) != nullptr;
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
    }
    pre_play_names_.clear();
    return ok;
}

SceneDocument EditorSession::capture_scene(std::string_view name) const noexcept {
    SceneDocument doc;
    doc.name = std::string(name);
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
    for (size_t i = 0; i < ids.size() && i < doc.entities.size(); ++i) {
        names_[entity_key(ids[i])] = doc.entities[i].name.empty()
                                         ? ("Entity_" + std::to_string(ids[i].index))
                                         : doc.entities[i].name;
    }
    return true;
}

bool EditorSession::undo_last() noexcept {
    if (!undo_.undo()) return false;
    return true;
}

bool EditorSession::redo_last() noexcept {
    if (!undo_.redo()) return false;
    return true;
}

} // namespace moonlite::forge
