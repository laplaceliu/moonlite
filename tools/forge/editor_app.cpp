#include "editor_app.hpp"

#include "moonlite/render/mesh_asset.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace moonlite::forge {

namespace {

bool write_scene_file(const std::filesystem::path& path, std::span<const std::byte> bytes) noexcept {
    std::error_code ec;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (!f) return false;
    const bool ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    std::fclose(f);
    return ok;
}

float distance_point_segment_2d(float px, float py, float ax, float ay, float bx, float by) noexcept {
    const float dx = bx - ax;
    const float dy = by - ay;
    const float len2 = dx * dx + dy * dy;
    float t = 0.0f;
    if (len2 > 1e-6f) {
        t = std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0f, 1.0f);
    }
    const float cx = ax + dx * t;
    const float cy = ay + dy * t;
    return std::sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy));
}

} // namespace

EditorApp::EditorApp() noexcept = default;
EditorApp::~EditorApp() noexcept = default;

VoidResult EditorApp::initialize(EditorOptions opts) noexcept {
    if (opts.project_dir.empty()) {
        return make_error(ErrorCode::InvalidArgument, "project directory required");
    }
    opts_ = std::move(opts);
    const platform::ViewportConfig viewport{opts_.width, opts_.height, 1.0f, "MoonLite Forge Editor"};

#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
    if (opts_.use_sdl) {
        auto sdl = std::make_unique<platform::SdlPlatformHost>(viewport);
        if (auto wr = sdl->open_window(false); wr) {
            host_ = std::move(sdl);
        } else {
            std::fprintf(stderr, "Editor SDL window failed (%.*s); falling back to headless\n",
                         static_cast<int>(wr.error().message.size()), wr.error().message.data());
        }
    }
#endif
    if (!host_) {
        host_ = std::make_unique<platform::HeadlessPlatformHost>(viewport);
    }

    EngineConfig cfg{};
    cfg.enable_webgpu = opts_.enable_webgpu;
    cfg.enable_native_audio = false;
    cfg.enable_profiler = true;
    cfg.enable_script_profiling = true;
    cfg.render_to_surface =
        opts_.use_sdl && host_->native_surface().kind != platform::NativeSurfaceDesc::Kind::None;

    engine_ = std::make_unique<MoonLiteEngine>(*host_, cfg);
    if (auto init = engine_->initialize(); !init) return init;

    engine_->vfs().mount_host_root(opts_.project_dir);
    editor_ = std::make_unique<EditorSession>(engine_->world());

    scene_loaded_ = false;
    if (auto bytes = engine_->vfs().read_file(opts_.scene_path)) {
        if (auto asset = SceneAsset::deserialize_binary(*bytes)) {
            editor_->load_scene(SceneDocument::from_scene_asset(*asset));
            scene_loaded_ = true;
        }
    }
    if (!scene_loaded_) {
        // Empty project: seed a floor + lamp so the editor is immediately usable.
        const EntityId cube = editor_->create_entity("Cube", Transform{{0.0f, 1.0f, 0.0f}, Quat::identity(),
                                                                       {1.0f, 1.0f, 1.0f}, 1});
        if (!cube.is_null()) {
            (void)editor_->attach_mesh(cube, 1, 1);
            (void)editor_->set_material(cube, RenderMaterial{}, false);
        }
    }
    frame_camera_on_scene();
    ui_.set_font_atlas(const_cast<render::FontAtlas*>(engine_->renderer().ui_font_atlas()));
    set_profiler_visible(true);
    return {};
}

void EditorApp::frame_camera_on_scene() noexcept {
    if (!editor_ || !engine_) return;
    Vec3 min_p{1e30f, 1e30f, 1e30f};
    Vec3 max_p{-1e30f, -1e30f, -1e30f};
    bool any = false;
    engine_->world().each<Transform>([&](EntityId, Transform& t) {
        min_p.x = std::min(min_p.x, t.position.x);
        min_p.y = std::min(min_p.y, t.position.y);
        min_p.z = std::min(min_p.z, t.position.z);
        max_p.x = std::max(max_p.x, t.position.x);
        max_p.y = std::max(max_p.y, t.position.y);
        max_p.z = std::max(max_p.z, t.position.z);
        any = true;
    });
    if (!any) return;
    const Vec3 center{(min_p.x + max_p.x) * 0.5f, (min_p.y + max_p.y) * 0.5f,
                      (min_p.z + max_p.z) * 0.5f};
    const Vec3 extent{std::max(1.0f, max_p.x - min_p.x), std::max(1.0f, max_p.y - min_p.y),
                      std::max(1.0f, max_p.z - min_p.z)};
    const float radius = std::max({extent.x, extent.y, extent.z, 2.0f});
    render::CameraState cam = engine_->camera();
    cam.target = center;
    cam.position = center + Vec3{radius * 1.4f, radius * 1.0f, radius * 2.0f};
    engine_->set_camera(cam);
}

bool EditorApp::poll_events() noexcept {
    return host_ ? host_->poll_events() : false;
}

bool EditorApp::save_scene() noexcept {
    return save_scene_to(opts_.scene_path);
}

bool EditorApp::save_scene_to(std::string_view path) noexcept {
    if (!editor_) return false;
    const SceneDocument doc = editor_->capture_scene("MainScene");
    auto bytes = doc.serialize();
    if (!bytes) return false;
    const std::filesystem::path out = std::filesystem::path(opts_.project_dir) / std::string(path);
    return write_scene_file(out, *bytes);
}

bool EditorApp::pick_gizmo_axis(const platform::InputSnapshot& input, GizmoAxis& out_axis) const noexcept {
    if (!editor_ || !editor_->selected_valid() || editor_->is_playing()) return false;
    const auto* tr = engine_->world().try_get<Transform>(editor_->selected());
    if (!tr) return false;
    const auto vp = host_->viewport();
    const float w = static_cast<float>(vp.width > 0 ? vp.width : 1280);
    const float h = static_cast<float>(vp.height > 0 ? vp.height : 720);
    const float mx = input.mouse_x * w;
    const float my = input.mouse_y * h;
    const auto& cam = engine_->camera();
    const Vec3 origin = tr->position;
    float ox = 0.0f, oy = 0.0f;
    if (!editor_->world_to_screen(cam, origin, w, h, ox, oy)) return false;

    GizmoAxis best = GizmoAxis::None;
    float best_dist = 18.0f;
    const GizmoAxis axes[3] = {GizmoAxis::X, GizmoAxis::Y, GizmoAxis::Z};
    for (GizmoAxis axis : axes) {
        const Vec3 dir = axis == GizmoAxis::X ? Vec3{1.0f, 0.0f, 0.0f}
                       : axis == GizmoAxis::Y ? Vec3{0.0f, 1.0f, 0.0f}
                                              : Vec3{0.0f, 0.0f, 1.0f};
        const Vec3 tip = origin + dir * 0.9f;
        float tx = 0.0f, ty = 0.0f;
        if (!editor_->world_to_screen(cam, tip, w, h, tx, ty)) continue;
        const float d = distance_point_segment_2d(mx, my, ox, oy, tx, ty);
        if (d < best_dist) {
            best_dist = d;
            best = axis;
        }
    }
    if (best == GizmoAxis::None) return false;
    out_axis = best;
    return true;
}

void EditorApp::handle_viewport_input(const platform::InputSnapshot& input) noexcept {
    if (!editor_ || !engine_) return;
    const auto vp = host_->viewport();
    const float w = static_cast<float>(vp.width > 0 ? vp.width : 1280);
    const float h = static_cast<float>(vp.height > 0 ? vp.height : 720);
    const float mx = input.mouse_x * w;
    const float my = input.mouse_y * h;
    const bool mouse_down = (input.buttons_mask & platform::InputSnapshot::kBtnFire) != 0;
    const bool just_pressed =
        (input.pressed_mask & platform::InputSnapshot::kBtnFire) != 0;
    const Ray ray = editor_->screen_ray(engine_->camera(), mx, my, w, h);

    if (dragging_gizmo_) {
        if (mouse_down) {
            (void)editor_->update_gizmo_drag(ray, false);
        } else {
            (void)editor_->end_gizmo_drag();
            dragging_gizmo_ = false;
        }
        return;
    }

    if (just_pressed && !ui_.wants_mouse_capture() && !editor_->is_playing()) {
        GizmoAxis axis = GizmoAxis::None;
        if (pick_gizmo_axis(input, axis)) {
            if (editor_->begin_gizmo_drag(editor_->selected(), editor_->gizmo_mode(), axis, ray)) {
                dragging_gizmo_ = true;
                return;
            }
        }
        const EntityId picked = editor_->pick_entity(engine_->camera(), mx, my, w, h);
        if (!picked.is_null()) {
            editor_->select(picked);
        } else {
            editor_->clear_selection();
        }
    }
}

void EditorApp::draw_ui(const platform::InputSnapshot& input) noexcept {
    if (!engine_ || !editor_) return;
    const auto vp = host_->viewport();
    const float w = static_cast<float>(vp.width > 0 ? vp.width : 1280);
    const float h = static_cast<float>(vp.height > 0 ? vp.height : 720);
    const float mx = input.mouse_x * w;
    const float my = input.mouse_y * h;
    const bool mouse_down = (input.buttons_mask & platform::InputSnapshot::kBtnFire) != 0;
    ui_.begin_frame(w, h, mx, my, mouse_down);

    // ---- Hierarchy panel ----
    ui_.begin_panel("FORGE HIERARCHY", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 270.0f, 520.0f);
    {
        const bool playing = editor_->is_playing();
        if (ui_.button(playing ? "STOP PLAY (SPACE)" : "PLAY IN EDITOR (SPACE)")) {
            if (playing) (void)editor_->exit_play_rollback();
            else (void)editor_->enter_play();
        }
        if (ui_.button("SAVE SCENE")) {
            (void)save_scene();
        }
        if (ui_.button("NEW ENTITY")) {
            const EntityId id = editor_->create_entity("Entity", Transform{
                engine_->camera().target, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1});
            if (!id.is_null()) {
                (void)editor_->attach_mesh(id, 1, 1);
                (void)editor_->set_material(id, RenderMaterial{}, false);
                editor_->select(id);
            }
        }
        ui_.begin_scroll("hierarchy_scroll", 330.0f, hierarchy_scroll_);
        for (const auto& row : editor_->hierarchy()) {
            std::string label;
            label.append(static_cast<size_t>(row.depth) * 2u, ' ');
            if (row.selected) label += "[*] ";
            else label += "    ";
            label += row.name;
            if (row.has_light) label += " [L]";
            if (row.has_script) label += " [S]";
            if (ui_.button(label)) {
                editor_->select(row.id);
            }
        }
        ui_.end_scroll();
    }
    ui_.end_panel();

    // ---- Inspector panel ----
    ui_.begin_panel("INSPECTOR", ui::UiAnchor::TopRight, 10.0f, 10.0f, 300.0f, 430.0f);
    {
        InspectorSnapshot snap = editor_->inspect_selected();
        if (!snap.valid) {
            ui_.label("No selection - click an entity in hierarchy/viewport");
        } else {
            ui_.label(snap.name);
            Transform t = snap.transform;
            bool transform_changed = false;
            transform_changed |= ui_.slider("Pos X", t.position.x, -60.0f, 60.0f);
            transform_changed |= ui_.slider("Pos Y", t.position.y, -60.0f, 60.0f);
            transform_changed |= ui_.slider("Pos Z", t.position.z, -60.0f, 60.0f);
            transform_changed |= ui_.slider("Scale X", t.scale.x, 0.05f, 20.0f);
            transform_changed |= ui_.slider("Scale Y", t.scale.y, 0.05f, 20.0f);
            transform_changed |= ui_.slider("Scale Z", t.scale.z, 0.05f, 20.0f);
            float yaw = 2.0f * std::atan2(t.rotation.y, t.rotation.w);
            if (ui_.slider("Rotate Y", yaw, -3.14159f, 3.14159f)) {
                t.rotation = Quat::from_axis_angle({0.0f, 1.0f, 0.0f}, yaw).normalized();
                transform_changed = true;
            }
            if (transform_changed) {
                (void)editor_->set_transform(snap.id, t, false);
            }

            if (snap.has_material) {
                RenderMaterial mat = snap.material;
                bool mat_changed = false;
                mat_changed |= ui_.slider("Color R", mat.base_color.x, 0.0f, 1.0f);
                mat_changed |= ui_.slider("Color G", mat.base_color.y, 0.0f, 1.0f);
                mat_changed |= ui_.slider("Color B", mat.base_color.z, 0.0f, 1.0f);
                mat_changed |= ui_.slider("Roughness", mat.roughness, 0.0f, 1.0f);
                mat_changed |= ui_.slider("Metallic", mat.metallic, 0.0f, 1.0f);
                mat_changed |= ui_.slider("Alpha", mat.alpha, 0.0f, 1.0f);
                if (mat_changed) (void)editor_->set_material(snap.id, mat, false);
            }
            if (snap.has_light) {
                LightComponent light = snap.light;
                bool light_changed = false;
                light_changed |= ui_.slider("Light Intensity", light.intensity, 0.0f, 20.0f);
                light_changed |= ui_.slider("Light Radius", light.radius, 0.5f, 60.0f);
                if (light_changed) (void)editor_->set_light(snap.id, light, false);
            }
            if (ui_.button("DELETE ENTITY")) {
                (void)editor_->destroy_entity(snap.id);
            }
        }
        if (ui_.button("UNDO")) (void)editor_->undo_last();
        if (ui_.button("REDO")) (void)editor_->redo_last();
    }
    ui_.end_panel();

    // ---- Gizmo mode / hint strip ----
    ui_.begin_panel("GIZMO", ui::UiAnchor::BottomLeft, 10.0f, 10.0f, 270.0f, 150.0f);
    {
        char line[96]{};
        const char* mode_name = editor_->gizmo_mode() == GizmoMode::Translate ? "TRANSLATE"
                              : editor_->gizmo_mode() == GizmoMode::Rotate    ? "ROTATE"
                                                                              : "SCALE";
        std::snprintf(line, sizeof(line), "Mode: %s", mode_name);
        ui_.label(line);
        if (ui_.button("TRANSLATE [1]")) editor_->set_gizmo_mode(GizmoMode::Translate);
        if (ui_.button("ROTATE [2]")) editor_->set_gizmo_mode(GizmoMode::Rotate);
        if (ui_.button("SCALE [3]")) editor_->set_gizmo_mode(GizmoMode::Scale);
    }
    ui_.end_panel();

    // ---- Built-in runtime profiler overlay ----
    profiler_panel_.draw(ui_, engine_->profiler(), profiler_state_);
    ui_.flush(engine_->renderer());
}

void EditorApp::frame(double dt_seconds) noexcept {
    if (!engine_ || !editor_) return;
    const auto input = host_->input_state();
    const uint32_t newly = input.pressed_mask;

    if (newly & platform::InputSnapshot::kBtnToggleHud) {
        profiler_state_.visible = !profiler_state_.visible;
    }
    if (newly & platform::InputSnapshot::kBtnDash && !dragging_gizmo_) {
        if (editor_->is_playing()) (void)editor_->exit_play_rollback();
        else (void)editor_->enter_play();
    }
    if (input.viz_mode_key >= 0 && input.viz_mode_key <= 2) {
        editor_->set_gizmo_mode(static_cast<GizmoMode>(input.viz_mode_key));
    }

    draw_ui(input);
    handle_viewport_input(input);
    prev_buttons_ = input.buttons_mask;
    (void)engine_->tick(dt_seconds > 0.0 ? dt_seconds : 1.0 / 60.0);
    ++frames_rendered_;
}

} // namespace moonlite::forge
