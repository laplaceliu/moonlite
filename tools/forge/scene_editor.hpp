#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/rhi_device.hpp"
#include "moonlite/runtime/material_asset.hpp"
#include "moonlite/runtime/scene_manager.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::forge {

struct CdcChunkInfo {
    uint64_t offset{0};
    uint64_t size{0};
    Hash256 blake3{};
};

struct PublishBundleResult {
    std::string gpak_path;
    std::string manifest_path;
    uint32_t gpak_chunks{0};
    uint32_t fastcdc_chunks{0};
    uint64_t total_bytes{0};
    Hash256 gpak_blake3{};
};

// FastCDC content-defined chunking (4KB min, 16KB avg, 64KB max)
std::vector<CdcChunkInfo> fastcdc_split(std::span<const std::byte> data,
                                        uint32_t min_sz = 4096,
                                        uint32_t avg_sz = 16384,
                                        uint32_t max_sz = 65536) noexcept;

// Pack & publish a project directory into a Zstd .gpak + FastCDC delta chunks + publish_manifest.json (with SRI hash)
Result<PublishBundleResult> publish_gpak_bundle(std::string_view project_dir,
                                                std::string_view out_dir,
                                                std::string_view entry_module = "main") noexcept;

// Scene & Material document serialization (for .scene / .mat IDE persistence & Play-mode ECS snapshot).
// SceneDocument is a thin editor-side view over the runtime SceneAsset model so that the editor
// and the runtime always agree on a single ".scene" binary format (MLSC v2) and one ".mat" model.
using MaterialAssetDoc = moonlite::MaterialAssetDoc;

struct SceneDocument {
    std::string name{"MainScene"};
    std::vector<SceneEntityTemplate> entities;

    SceneAsset to_scene_asset() const noexcept;
    static SceneDocument from_scene_asset(const SceneAsset& asset) noexcept;

    static SceneDocument capture_from_world(EcsWorld& world, std::string scene_name = "Scene") noexcept;
    void restore_to_world(EcsWorld& world) const noexcept;
    std::vector<EntityId> restore_to_world_ids(EcsWorld& world) const noexcept;
    Result<std::vector<std::byte>> serialize() const noexcept;
    static Result<SceneDocument> deserialize(std::span<const std::byte> data) noexcept;
};

// IDE Play-Mode snapshot & rollback controller (engine_design.md Part II §4)
class PlayModeSession {
public:
    bool enter_play(EcsWorld& world) noexcept;
    bool exit_play_rollback(EcsWorld& world) noexcept;
    bool exit_play_rollback_with_ids(EcsWorld& world, std::vector<EntityId>& out_ids) noexcept;
    bool is_playing() const noexcept { return playing_; }

private:
    bool playing_{false};
    SceneDocument pre_play_snapshot_;
};

// Reversible command history stack for Inspector / Gizmo undo & redo
class UndoCommand {
public:
    virtual ~UndoCommand() noexcept = default;
    virtual std::string_view label() const noexcept = 0;
    virtual void execute() noexcept = 0;
    virtual void undo() noexcept = 0;
};

class SetTransformCommand final : public UndoCommand {
public:
    SetTransformCommand(EcsWorld& world, EntityId id, Transform old_t, Transform new_t) noexcept
        : world_(world), id_(id), old_t_(old_t), new_t_(new_t) {}

    std::string_view label() const noexcept override { return "SetTransform"; }
    void execute() noexcept override {
        if (auto* t = world_.try_get_mut<Transform>(id_)) *t = new_t_;
    }
    void undo() noexcept override {
        if (auto* t = world_.try_get_mut<Transform>(id_)) *t = old_t_;
    }

private:
    EcsWorld& world_;
    EntityId id_;
    Transform old_t_;
    Transform new_t_;
};

class UndoHistory {
public:
    void push_and_execute(std::unique_ptr<UndoCommand> cmd) noexcept;
    bool can_undo() const noexcept { return cursor_ > 0; }
    bool can_redo() const noexcept { return cursor_ < stack_.size(); }
    bool undo() noexcept;
    bool redo() noexcept;
    void clear() noexcept { stack_.clear(); cursor_ = 0; }

private:
    std::vector<std::unique_ptr<UndoCommand>> stack_;
    size_t cursor_{0};
};

class SetMaterialCommand final : public UndoCommand {
public:
    SetMaterialCommand(EcsWorld& world, EntityId id, RenderMaterial old_m, RenderMaterial new_m,
                       bool had_component) noexcept
        : world_(world), id_(id), old_m_(old_m), new_m_(new_m), had_component_(had_component) {}

    std::string_view label() const noexcept override { return "SetMaterial"; }
    void execute() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (world_.try_get_mut<RenderMaterial>(id_)) {
            *world_.try_get_mut<RenderMaterial>(id_) = new_m_;
        } else {
            (void)world_.add_component<RenderMaterial>(id_, new_m_);
        }
    }
    void undo() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (had_component_) {
            if (auto* m = world_.try_get_mut<RenderMaterial>(id_)) *m = old_m_;
            else (void)world_.add_component<RenderMaterial>(id_, old_m_);
        } else {
            (void)world_.remove_component<RenderMaterial>(id_);
        }
    }

private:
    EcsWorld& world_;
    EntityId id_;
    RenderMaterial old_m_{};
    RenderMaterial new_m_{};
    bool had_component_{false};
};

class SetLightCommand final : public UndoCommand {
public:
    SetLightCommand(EcsWorld& world, EntityId id, LightComponent old_l, LightComponent new_l,
                    bool had_component) noexcept
        : world_(world), id_(id), old_l_(old_l), new_l_(new_l), had_component_(had_component) {}

    std::string_view label() const noexcept override { return "SetLight"; }
    void execute() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (world_.try_get_mut<LightComponent>(id_)) {
            *world_.try_get_mut<LightComponent>(id_) = new_l_;
        } else {
            (void)world_.add_component<LightComponent>(id_, new_l_);
        }
    }
    void undo() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (had_component_) {
            if (auto* l = world_.try_get_mut<LightComponent>(id_)) *l = old_l_;
            else (void)world_.add_component<LightComponent>(id_, old_l_);
        } else {
            (void)world_.remove_component<LightComponent>(id_);
        }
    }

private:
    EcsWorld& world_;
    EntityId id_;
    LightComponent old_l_{};
    LightComponent new_l_{};
    bool had_component_{false};
};

enum class GizmoMode : uint8_t {
    Translate = 0,
    Rotate = 1,
    Scale = 2,
};

enum class GizmoAxis : uint8_t {
    None = 0,
    X = 1,
    Y = 2,
    Z = 3,
};

struct EditorEntityRow {
    EntityId id{EntityId::null()};
    std::string name;
    EntityId parent{EntityId::null()};
    int32_t depth{0};
    bool selected{false};
    bool has_mesh{false};
    bool has_material{false};
    bool has_light{false};
    bool has_script{false};
};

struct InspectorSnapshot {
    EntityId id{EntityId::null()};
    bool valid{false};
    std::string name;
    Transform transform{};
    bool has_mesh{false};
    MeshRenderer mesh{};
    bool has_material{false};
    RenderMaterial material{};
    bool has_light{false};
    LightComponent light{};
    bool has_script{false};
    char script_module[48]{};
};

// Lightweight Forge visual editor session: hierarchy tree, CPU/GPU viewport picking,
// 3D transform gizmo (translate/rotate/scale with undo coalescing), live material/light
// inspector, Play-Mode rollback and scene persistence.
class EditorSession {
public:
    explicit EditorSession(EcsWorld& world) noexcept : world_(world) {}

    // Hierarchy / scene setup
    EntityId create_entity(std::string_view name, const Transform& initial = {}) noexcept;
    bool destroy_entity(EntityId id) noexcept;
    bool set_parent(EntityId child, EntityId parent) noexcept;
    bool set_entity_name(EntityId id, std::string_view name) noexcept;
    std::string entity_name(EntityId id) const;
    std::vector<EditorEntityRow> hierarchy() const;
    void select(EntityId id) noexcept;
    void clear_selection() noexcept { selected_ = EntityId::null(); }
    EntityId selected() const noexcept { return selected_; }
    bool selected_valid() const noexcept { return world_.is_alive(selected_); }

    // Viewport picking
    Ray screen_ray(const render::CameraState& cam, float px, float py,
                   float width, float height) const noexcept;
    bool world_to_screen(const render::CameraState& cam, const Vec3& world,
                         float width, float height, float& out_px, float& out_py) const noexcept;
    EntityId pick_entity(const render::CameraState& cam, float px, float py,
                         float width, float height) const noexcept;
    // Uses the GPU object-id pick pass (object_id_pick.slang) and updates selection.
    EntityId pick_entity_gpu(render::ForwardPlusRenderer& renderer, rhi::RhiDevice& device,
                             uint32_t px, uint32_t py) noexcept;

    // 3D transform gizmo
    void set_gizmo_mode(GizmoMode mode) noexcept { gizmo_mode_ = mode; }
    GizmoMode gizmo_mode() const noexcept { return gizmo_mode_; }
    bool gizmo_dragging() const noexcept { return gizmo_dragging_; }
    GizmoAxis active_gizmo_axis() const noexcept { return gizmo_axis_; }
    bool begin_gizmo_drag(EntityId target, GizmoMode mode, GizmoAxis axis, const Ray& ray) noexcept;
    bool update_gizmo_drag(const Ray& ray, bool snap = false, float snap_step = 0.25f) noexcept;
    bool end_gizmo_drag() noexcept;
    void cancel_gizmo_drag() noexcept;

    // Inspector (live material/light + transform)
    InspectorSnapshot inspect_selected() const noexcept;
    bool inspect_entity(EntityId id, InspectorSnapshot& out) const noexcept;
    bool set_transform(EntityId id, const Transform& t, bool record_undo = true) noexcept;
    bool set_material(EntityId id, const RenderMaterial& mat, bool record_undo = true) noexcept;
    bool set_light(EntityId id, const LightComponent& light, bool record_undo = true) noexcept;
    bool attach_mesh(EntityId id, uint32_t mesh_id, uint32_t material_id) noexcept;
    bool attach_script(EntityId id, std::string_view module) noexcept;

    // Play-in-Editor with one-click rollback
    bool enter_play() noexcept;
    bool exit_play_rollback() noexcept;
    bool is_playing() const noexcept { return play_.is_playing(); }

    // Scene persistence
    SceneDocument capture_scene(std::string_view name = "Scene") const noexcept;
    bool load_scene(const SceneDocument& doc) noexcept;

    UndoHistory& undo() noexcept { return undo_; }
    bool undo_last() noexcept;
    bool redo_last() noexcept;

private:
    void record_transform(EntityId id, const Transform& old_t, const Transform& new_t) noexcept;

    EcsWorld& world_;
    std::unordered_map<uint32_t, std::string> names_;
    EntityId selected_{EntityId::null()};
    UndoHistory undo_;
    PlayModeSession play_;
    std::vector<std::string> pre_play_names_;

    GizmoMode gizmo_mode_{GizmoMode::Translate};
    bool gizmo_dragging_{false};
    EntityId gizmo_target_{EntityId::null()};
    GizmoMode gizmo_active_mode_{GizmoMode::Translate};
    GizmoAxis gizmo_axis_{GizmoAxis::None};
    Transform gizmo_original_{};
    Transform gizmo_preview_{};
    float gizmo_start_param_{0.0f};
    Vec3 gizmo_start_vec_{0.0f, 0.0f, 0.0f};
    Vec3 gizmo_origin_{0.0f, 0.0f, 0.0f};
};

} // namespace moonlite::forge
