#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/editor/play_mode_session.hpp"
#include "moonlite/editor/scene_document.hpp"
#include "moonlite/editor/undo_history.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/rhi_device.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite::editor {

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

// Editor session: hierarchy tree, CPU/GPU viewport picking, 3D transform gizmo
// (translate/rotate/scale with undo coalescing), live material/light inspector,
// Play-Mode rollback and scene persistence.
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
    // GPU rectangle picking; returns alive entities in row-major first-seen order.
    std::vector<EntityId> pick_entities_rect(render::ForwardPlusRenderer& renderer,
                                             rhi::RhiDevice& device, uint32_t x, uint32_t y,
                                             uint32_t width, uint32_t height) noexcept;
    // Box-select entry point: updates selection to the first hit (or clears it).
    std::vector<EntityId> select_in_rect(render::ForwardPlusRenderer& renderer,
                                         rhi::RhiDevice& device, uint32_t x, uint32_t y,
                                         uint32_t width, uint32_t height) noexcept;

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
    PlayModeSession& play_mode() noexcept { return play_; }
    const PlayModeSession& play_mode() const noexcept { return play_; }

    // Scene persistence
    SceneDocument capture_scene(std::string_view name = "Scene") const noexcept;
    bool load_scene(const SceneDocument& doc) noexcept;
    // Position of the selected entity inside capture_scene()'s entity ordering, or -1.
    int32_t selected_scene_index() const noexcept;
    // EntityIds aligned with capture_scene()'s entity ordering (for ID-preserving undo).
    std::vector<EntityId> scene_entity_ids() const noexcept;
    // Restores a history snapshot without touching the external EditorCommandBus stack;
    // alive EntityIds are reused where possible so external references stay stable.
    void restore_history_snapshot(const SceneDocument& doc,
                                  const std::vector<EntityId>& entity_ids,
                                  int32_t selected_index) noexcept;

    UndoHistory& undo() noexcept { return undo_; }
    bool undo_last() noexcept;
    bool redo_last() noexcept;

    EcsWorld& world() noexcept { return world_; }
    const EcsWorld& world() const noexcept { return world_; }

private:
    void record_transform(EntityId id, const Transform& old_t, const Transform& new_t) noexcept;

    EcsWorld& world_;
    std::unordered_map<uint32_t, std::string> names_;
    EntityId selected_{EntityId::null()};
    SceneDocKind scene_kind_{SceneDocKind::Scene};
    UndoHistory undo_;
    PlayModeSession play_;
    std::vector<std::string> pre_play_names_;
    int32_t pre_play_selection_index_{-1};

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

} // namespace moonlite::editor
