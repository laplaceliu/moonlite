#include "moonlite/editor/studio_runtime.hpp"

#include "moonlite/core/log.hpp"
#include "moonlite/ecs/reflection.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/render/mesh_asset.hpp"
#include "moonlite/runtime/material_asset.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace moonlite::editor {

namespace {

void append_snapshot_string(std::string& out, std::string_view text) {
    out.push_back('"');
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    out.push_back('"');
}

void append_snapshot_float(std::string& out, double v) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    out += buf;
}

} // namespace

StudioRuntime::StudioRuntime(StudioRuntimeConfig cfg) noexcept
    : cfg_(cfg),
      luau_(cfg.enable_scripting
                ? std::make_unique<script::LuauVm>(world_, vfs_, cfg.script_config)
                : nullptr),
      editor_(std::make_unique<EditorSession>(world_)),
      commands_(std::make_unique<EditorCommandBus>(world_, *editor_)),
      materials_(vfs_, renderer_, rhi_),
      physics_(nullptr),
      width_(cfg.width ? cfg.width : 1280u),
      height_(cfg.height ? cfg.height : 720u) {
    if (commands_) {
        commands_->set_command_hook([this](CommandType type, const EditorCommand& cmd) {
            return handle_external_command(type, cmd);
        });
    }
    assets_.set_mesh_loader([this](std::string_view path, std::string_view guid) {
        auto res = load_mesh_asset(path);
        if (!res) track_pending_asset(path, guid, AssetType::Mesh);
        return res;
    });
    assets_.set_material_loader([this](std::string_view path, std::string_view guid) {
        auto res = load_material_asset(path);
        if (!res) track_pending_asset(path, guid, AssetType::Material);
        return res;
    });
    assets_.set_texture_loader([this](std::string_view path, std::string_view guid) {
        auto res = load_texture_asset(path);
        if (!res) track_pending_asset(path, guid, AssetType::Texture);
        return res;
    });
    if (luau_ && editor_) {
        debug_ = std::make_unique<DebugSessionController>(*luau_, editor_->play_mode());
        debug_->set_play_callbacks([this] { return play_control(1); },
                                   [this] { return play_control(0); });
    }
}

StudioRuntime::~StudioRuntime() noexcept {
    shutdown();
}

VoidResult StudioRuntime::initialize(platform::PlatformHost& host) noexcept {
    if (initialized_) return {};
    host_ = &host;
    profiler_.set_enabled(cfg_.enable_profiler);

    const auto vp = host.viewport();
    if (vp.width) width_ = vp.width;
    if (vp.height) height_ = vp.height;

    const auto surface = host.native_surface();
    use_surface_ = surface.kind != platform::NativeSurfaceDesc::Kind::None;

    rhi_.set_on_graphics_reset([this](uint32_t generation) {
        if (host_) host_->on_graphics_reset(generation);
    });

#if defined(__EMSCRIPTEN__) && MOONLITE_HAS_WEBGPU
    // Dawn/Emscripten callbacks resolve via JS promises; keep the TaskGraph state machine
    // so the worker never blocks its message loop waiting for the adapter/device.
    rhi_.register_async_init(tasks_, surface);
#else
    if (auto r = rhi_.initialize_webgpu(surface); !r) {
        log_message(LogLevel::Warn, "StudioRuntime", r.error().message);
    }
#endif

    camera_.position = {0.0f, 2.0f, 6.0f};
    camera_.target = {0.0f, 0.0f, 0.0f};
    camera_.aspect = static_cast<float>(width_) / static_cast<float>(height_ > 0 ? height_ : 1u);
    camera_yaw_ = 0.0f;
    camera_pitch_ = -0.32f;

    initialized_ = true;

#if !defined(__EMSCRIPTEN__) || !MOONLITE_HAS_WEBGPU
    ensure_renderer();
#endif

    if (luau_) {
        if (auto r = luau_->initialize(); !r) {
            log_message(LogLevel::Warn, "StudioRuntime", r.error().message);
        }
    }
    return {};
}

void StudioRuntime::ensure_renderer() noexcept {
    if (renderer_ready_) return;
    use_surface_ = host_ && host_->native_surface().kind != platform::NativeSurfaceDesc::Kind::None;

    if (use_surface_ && rhi_.has_webgpu_device()) {
        (void)rhi_.configure_surface(width_, height_);
    }
    if (auto r = renderer_.initialize(rhi_, use_surface_); !r) {
        log_message(LogLevel::Warn, "StudioRuntime", r.error().message);
        return;
    }
    renderer_ready_ = true;
}

void StudioRuntime::update_camera(const platform::InputSnapshot& input, float dt) noexcept {
    constexpr float kLookSensitivity = 0.0025f;
    constexpr float kMoveSpeed = 5.0f;
    constexpr float kPitchLimit = 1.45f;

    camera_yaw_ -= input.look_dx * kLookSensitivity;
    camera_pitch_ -= input.look_dy * kLookSensitivity;
    camera_pitch_ = std::clamp(camera_pitch_, -kPitchLimit, kPitchLimit);

    const Vec3 forward{
        std::sin(camera_yaw_) * std::cos(camera_pitch_),
        std::sin(camera_pitch_),
        -std::cos(camera_yaw_) * std::cos(camera_pitch_)};
    Vec3 right = Vec3::cross(forward, Vec3{0.0f, 1.0f, 0.0f});
    if (right.length_sq() > 1e-6f) right = right.normalized();
    else right = {1.0f, 0.0f, 0.0f};

    const float move_fwd = input.move_y;
    const float move_right = input.move_x;
    if (std::fabs(move_fwd) > 1e-4f || std::fabs(move_right) > 1e-4f) {
        camera_.position += forward * (move_fwd * kMoveSpeed * dt);
        camera_.position += right * (move_right * kMoveSpeed * dt);
    }
    // Keep the camera target coherent even when only look deltas were supplied.
    camera_.target = camera_.position + forward;
}

void StudioRuntime::collect_lights() noexcept {
    render_lights_.clear();
    world_.each<Transform, LightComponent>([&](EntityId, Transform& transform, LightComponent& light) {
        if ((light.flags & 1u) == 0u || render_lights_.size() >= 255) return;
        render_lights_.push_back(render::PointLight{
            transform.position, light.radius, light.color, light.intensity,
            {0.0f, -1.0f, 0.0f}, 0.0f, 0.0f, false});
    });
}

void StudioRuntime::tick_scripts(double dt) noexcept {
    if (!luau_ || !editor_ || !editor_->is_playing()) return;
    if (luau_->debug_paused()) return;
    if (auto r = luau_->step_scheduler(dt); !r) {
        // Script errors are reported through the sandboxed VM; keep the editor alive.
    }
    if (luau_->debug_paused()) return;
    world_.each<ScriptComponent>([&](EntityId id, ScriptComponent& sc) {
        if (luau_->debug_paused()) return;
        if ((sc.flags & 1u) == 0u || sc.module[0] == '\0') return;
        (void)luau_->call_entity_script(sc.module, "on_update", id, dt);
    });
    world_.flush_commands();
}

void StudioRuntime::reset_luau() noexcept {
    if (!cfg_.enable_scripting) return;
    if (debug_) debug_->reset();
    luau_.reset();
    luau_ = std::make_unique<script::LuauVm>(world_, vfs_, cfg_.script_config);
    if (luau_) {
        if (auto r = luau_->initialize(); !r) {
            log_message(LogLevel::Warn, "StudioRuntime", r.error().message);
        }
        if (debug_) debug_->attach_vm(*luau_);
    }
}

void StudioRuntime::rebuild_physics_from_world() noexcept {
    physics_.clear();
    if (!cfg_.enable_jolt) return;
    world_.each<Transform, RigidBodyComponent>([&](EntityId id, Transform& tr, RigidBodyComponent& rb) {
        physics::BodyDesc desc{};
        desc.entity = id;
        desc.shape = rb.shape_type <= 4u ? static_cast<physics::ShapeType>(rb.shape_type)
                                          : physics::ShapeType::Box;
        desc.motion = rb.motion <= 2u ? static_cast<physics::MotionType>(rb.motion)
                                      : (rb.is_kinematic ? physics::MotionType::Kinematic
                                                         : physics::MotionType::Dynamic);
        desc.position = tr.position;
        desc.rotation = tr.rotation;
        desc.half_extents = rb.half_extents;
        desc.mass = rb.mass;
        desc.restitution = rb.restitution;
        desc.is_sensor = rb.is_sensor != 0;
        rb.body_id = physics_.create_body(desc);
    });
}

void StudioRuntime::start_play_scripts() noexcept {
    if (!luau_ || !editor_ || !editor_->is_playing()) return;
    world_.each<ScriptComponent>([&](EntityId id, ScriptComponent& sc) {
        if (luau_->debug_paused()) return;
        if ((sc.flags & 1u) == 0u || sc.module[0] == '\0') return;
        // on_init is optional; pure update scripts simply return NotFound.
        (void)luau_->call_entity_script(sc.module, "on_init", id, 0.0);
    });
    world_.flush_commands();
}

Result<uint32_t> StudioRuntime::load_mesh_asset(std::string_view path) noexcept {
    auto bytes = vfs_.read_file(path);
    if (!bytes) {
        if (bytes.error().code == ErrorCode::NotFound) vfs_.request_async_file(path);
        return make_error(ErrorCode::NotFound, "mesh asset not found in VFS");
    }
    auto mesh = render::MeshAsset::deserialize(*bytes);
    if (!mesh) return std::unexpected(mesh.error());
    const uint32_t id = renderer_.register_mesh(rhi_, *mesh);
    if (id == 0) return make_error(ErrorCode::InternalError, "failed to register mesh");
    return id;
}

Result<uint32_t> StudioRuntime::load_material_asset(std::string_view path) noexcept {
    if (!vfs_.exists(path)) {
        vfs_.request_async_file(path);
        return make_error(ErrorCode::NotFound, "material asset not found in VFS");
    }
    const uint32_t id = materials_.resolve_path(path);
    if (id == 0) return make_error(ErrorCode::InternalError, "failed to resolve material");
    return id;
}

Result<uint32_t> StudioRuntime::load_texture_asset(std::string_view path) noexcept {
    auto bytes = vfs_.read_file(path);
    if (!bytes) {
        if (bytes.error().code == ErrorCode::NotFound) vfs_.request_async_file(path);
        return make_error(ErrorCode::NotFound, "texture asset not found in VFS");
    }
    auto ktx = render::Ktx2Texture::parse(*bytes);
    if (!ktx) return std::unexpected(ktx.error());
    const uint32_t id = renderer_.register_ktx2_texture(rhi_, *ktx);
    if (id == 0) return make_error(ErrorCode::InternalError, "failed to register texture");
    return id;
}

void StudioRuntime::resolve_scene_assets(SceneDocument& doc) noexcept {
    for (auto& ed : doc.entities) {
        if (!ed.mesh_ref.empty()) {
            uint32_t id = 0;
            if (!ed.mesh_ref.guid.empty()) {
                if (auto res = assets_.resolve_mesh(ed.mesh_ref.guid)) id = *res;
            }
            if (id == 0 && !ed.mesh_ref.path.empty()) {
                if (auto res = load_mesh_asset(ed.mesh_ref.path)) id = *res;
                else track_pending_asset(ed.mesh_ref.path, ed.mesh_ref.guid, AssetType::Mesh);
            }
            if (id == 0) id = ed.mesh_ref.runtime_id;
            if (id != 0) {
                ed.mesh_ref.runtime_id = id;
                ed.has_mesh = true;
                ed.mesh.mesh_id = id;
            }
        }
        if (!ed.material_ref.empty()) {
            uint32_t id = 0;
            if (!ed.material_ref.guid.empty()) {
                if (auto res = assets_.resolve_material(ed.material_ref.guid)) id = *res;
            }
            if (id == 0 && !ed.material_ref.path.empty()) {
                if (auto res = load_material_asset(ed.material_ref.path)) id = *res;
                else track_pending_asset(ed.material_ref.path, ed.material_ref.guid, AssetType::Material);
            }
            if (id == 0) id = ed.material_ref.runtime_id;
            if (id != 0) {
                ed.material_ref.runtime_id = id;
                if (ed.has_mesh) {
                    ed.mesh.material_id = id;
                } else if (!ed.material_ref.path.empty()) {
                    if (auto bytes = vfs_.read_file(ed.material_ref.path)) {
                        if (auto mat = MaterialAssetDoc::deserialize(*bytes)) {
                            ed.has_material = true;
                            ed.material.base_color = {mat->base_color[0], mat->base_color[1], mat->base_color[2]};
                            ed.material.alpha = mat->base_color[3];
                            ed.material.roughness = mat->roughness;
                            ed.material.metallic = mat->metallic;
                        }
                    }
                }
            }
        }
        if (ed.has_mesh && !ed.material_name.empty()) {
            ed.mesh.material_id = materials_.resolve(ed.material_name);
        }
    }
}

bool StudioRuntime::poll_vfs_request(std::string& out_path) noexcept {
    return vfs_.pop_async_request(out_path);
}

void StudioRuntime::request_vfs_file(std::string_view path) noexcept {
    vfs_.request_async_file(path);
}

void StudioRuntime::track_pending_asset(std::string_view path, std::string_view guid,
                                        AssetType type) noexcept {
    if (path.empty()) return;
    vfs_.request_async_file(path);
    for (const auto& pending : pending_assets_) {
        if (pending.path == path && pending.guid == guid && pending.type == type) return;
    }
    pending_assets_.push_back(PendingAssetRequest{std::string(path), std::string(guid), type});
}

void StudioRuntime::apply_resolved_asset(const PendingAssetRequest& request,
                                         uint32_t runtime_id) noexcept {
    if (runtime_id == 0) return;
    if (request.type != AssetType::Mesh && request.type != AssetType::Material) return;

    std::vector<EntityId> matches;
    world_.each<AssetRefComponent>([&](EntityId id, AssetRefComponent& refs) {
        if (request.type == AssetType::Mesh) {
            const bool guid_match = !request.guid.empty() &&
                std::strncmp(refs.mesh_guid, request.guid.c_str(), sizeof(refs.mesh_guid) - 1) == 0;
            const bool path_match = !request.path.empty() &&
                std::strncmp(refs.mesh_path, request.path.c_str(), sizeof(refs.mesh_path) - 1) == 0;
            if (guid_match || path_match) matches.push_back(id);
        } else {
            const bool guid_match = !request.guid.empty() &&
                std::strncmp(refs.material_guid, request.guid.c_str(), sizeof(refs.material_guid) - 1) == 0;
            const bool path_match = !request.path.empty() &&
                std::strncmp(refs.material_path, request.path.c_str(), sizeof(refs.material_path) - 1) == 0;
            if (guid_match || path_match) matches.push_back(id);
        }
    });

    for (EntityId id : matches) {
        auto* refs = world_.try_get_mut<AssetRefComponent>(id);
        if (!refs) continue;
        if (request.type == AssetType::Mesh) {
            refs->mesh_runtime_id = runtime_id;
            if (auto* mr = world_.try_get_mut<MeshRenderer>(id)) {
                mr->mesh_id = runtime_id;
                mr->flags |= 1u;
            } else {
                MeshRenderer added{};
                added.mesh_id = runtime_id;
                added.flags = 1u;
                (void)world_.add_component<MeshRenderer>(id, added);
            }
        } else {
            refs->material_runtime_id = runtime_id;
            if (auto* mr = world_.try_get_mut<MeshRenderer>(id)) {
                mr->material_id = runtime_id;
            }
        }
    }
    if (!matches.empty()) {
        world_.flush_commands();
    }
}

void StudioRuntime::process_pending_assets() noexcept {
    if (pending_assets_.empty()) return;
    std::vector<PendingAssetRequest> still_pending;
    for (const auto& request : pending_assets_) {
        if (!vfs_.exists(request.path)) {
            vfs_.request_async_file(request.path);
            still_pending.push_back(request);
            continue;
        }
        Result<uint32_t> loaded = make_error(ErrorCode::InvalidArgument, "unsupported asset type");
        switch (request.type) {
            case AssetType::Mesh: loaded = load_mesh_asset(request.path); break;
            case AssetType::Material: loaded = load_material_asset(request.path); break;
            case AssetType::Texture: loaded = load_texture_asset(request.path); break;
            default: break;
        }
        if (!loaded) {
            if (loaded.error().code == ErrorCode::NotFound) {
                vfs_.request_async_file(request.path);
                still_pending.push_back(request);
            }
            continue;
        }
        if (!request.guid.empty()) {
            assets_.set_runtime_id(request.guid, *loaded);
        }
        apply_resolved_asset(request, *loaded);
    }
    pending_assets_ = std::move(still_pending);
}

bool StudioRuntime::handle_external_command(CommandType type, const EditorCommand& cmd) noexcept {
    switch (type) {
        case CommandType::PlayEnter: return play_control(1);
        case CommandType::PlayExit: return play_control(0);
        case CommandType::PlayPause: return play_control(2);
        case CommandType::PlayStep: return play_control(3);
        case CommandType::ScriptReload: {
            if (!luau_) return false;
            if (!cmd.module.empty()) {
                return luau_->hot_reload_module(cmd.module).has_value();
            }
            std::vector<std::string> modules;
            world_.each<ScriptComponent>([&](EntityId, ScriptComponent& sc) {
                if (sc.module[0] == '\0') return;
                std::string name(sc.module);
                if (std::find(modules.begin(), modules.end(), name) == modules.end()) {
                    modules.push_back(std::move(name));
                }
            });
            bool ok = true;
            for (const auto& module : modules) {
                if (!luau_->hot_reload_module(module).has_value()) ok = false;
            }
            return ok;
        }
        default:
            return false;
    }
}

int StudioRuntime::tick(double dt_seconds) noexcept {
    if (!initialized_) return 0;
    const double dt = (dt_seconds > 0.0 && std::isfinite(dt_seconds)) ? dt_seconds : (1.0 / 60.0);

    tasks_.tick();

    if (!renderer_ready_) {
        rhi_.poll_async_pipelines();
        if (!rhi_.has_webgpu_device()) {
            return 0;
        }
        ensure_renderer();
        if (!renderer_ready_) return 0;
    } else {
        rhi_.poll_async_pipelines();
    }

    process_pending_assets();

    if (host_) {
        const auto input = host_->input_state();
        update_camera(input, static_cast<float>(dt));
        if (!host_->poll_events()) {
            // Worker host never requests quit via DOM; kept for interface completeness.
        }
    }

    const bool playing = editor_ && editor_->is_playing();
    const bool debug_paused = luau_ && luau_->debug_paused();
    const bool simulate = playing && (!paused_ || step_once_) && !debug_paused;
    if (simulate) {
        if (cfg_.enable_jolt) {
            physics_.step(static_cast<float>(dt), nullptr);
            physics_.sync_to_ecs(world_);
        }
        tick_scripts(dt);
        step_once_ = false;
    }

    transforms_.update(world_);
    collect_lights();
    if (debug_) debug_->tick(dt);

    if (renderer_ready_) {
        render::EditorGizmoState gizmo{};
        gizmo.enabled = true;
        gizmo.grid_enabled = true;
        gizmo.outline_enabled = true;
        gizmo.mode = static_cast<uint8_t>(editor_->gizmo_mode());
        gizmo.active_axis = static_cast<uint8_t>(editor_->active_gizmo_axis());
        if (editor_->selected_valid()) {
            const EntityId selected = editor_->selected();
            if (const auto* t = world_.try_get<Transform>(selected)) {
                gizmo.has_selection = true;
                gizmo.selected_entity_bits = static_cast<uint32_t>(selected.to_bits());
                gizmo.selected_origin = t->position;
                gizmo.selected_scale = t->scale;
            }
        }
        renderer_.set_editor_gizmo_state(gizmo);
        profiler_.begin_frame(frames_, dt);
        {
            core::ScopedProfile scope(&profiler_, "Render");
            renderer_.build_and_render(rhi_, render_graph_, world_, transforms_, camera_, render_lights_,
                                       width_, height_);
            const auto& stats = renderer_.last_stats();
            profiler_.set_render_counters(stats.visible_instances, stats.active_lights, stats.executed_passes);
            profiler_.set_physics_bodies(static_cast<uint32_t>(physics_.body_count()));
        }
        profiler_.end_frame();
        if (use_surface_ && rhi_.has_webgpu_device()) {
            (void)rhi_.present_surface();
        }
    }
    ++frames_;
    elapsed_ += dt;
    last_dt_ = dt;
    return 1;
}

void StudioRuntime::resize(uint32_t width, uint32_t height) noexcept {
    if (width == 0 || height == 0) return;
    width_ = width;
    height_ = height;
    camera_.aspect = static_cast<float>(width_) / static_cast<float>(height_);
    if (renderer_ready_ && use_surface_ && rhi_.has_webgpu_device()) {
        (void)rhi_.configure_surface(width_, height_);
    }
}

void StudioRuntime::shutdown() noexcept {
    pending_assets_.clear();
    vfs_.clear_async_requests();
    if (!initialized_) {
        debug_.reset();
        luau_.reset();
        commands_.reset();
        editor_.reset();
        return;
    }
    // Destroy script VM and editor session before ECS world/VFS/storage members.
    debug_.reset();
    luau_.reset();
    commands_.reset();
    editor_.reset();
    rhi_.shutdown_webgpu();
    initialized_ = false;
    renderer_ready_ = false;
    frames_ = 0;
    elapsed_ = 0.0;
    host_ = nullptr;
}

StudioSnapshot StudioRuntime::build_snapshot() noexcept {
    StudioSnapshot snapshot;
    if (!editor_) return snapshot;

    // Entity hierarchy + reflected component presence
    snapshot.entities_json = "{\"entities\":[";
    const auto rows = editor_->hierarchy();
    const auto schemas = ecs::all_component_schemas();
    for (size_t i = 0; i < rows.size(); ++i) {
        if (i > 0) snapshot.entities_json.push_back(',');
        const auto& row = rows[i];
        const uint32_t bits = static_cast<uint32_t>(row.id.to_bits());
        snapshot.entities_json += "{\"id\":" + std::to_string(bits);
        snapshot.entities_json += ",\"index\":" + std::to_string(row.id.index);
        snapshot.entities_json += ",\"generation\":" + std::to_string(row.id.gen);
        snapshot.entities_json += ",\"name\":";
        append_snapshot_string(snapshot.entities_json, row.name);
        snapshot.entities_json += ",\"parent\":" + std::to_string(row.parent.is_null() ? 0u : static_cast<uint32_t>(row.parent.to_bits()));
        snapshot.entities_json += ",\"depth\":" + std::to_string(row.depth);
        snapshot.entities_json += ",\"selected\":";
        snapshot.entities_json += row.selected ? "true" : "false";
        snapshot.entities_json += ",\"hasMesh\":";
        snapshot.entities_json += row.has_mesh ? "true" : "false";
        snapshot.entities_json += ",\"hasMaterial\":";
        snapshot.entities_json += row.has_material ? "true" : "false";
        snapshot.entities_json += ",\"hasLight\":";
        snapshot.entities_json += row.has_light ? "true" : "false";
        snapshot.entities_json += ",\"hasScript\":";
        snapshot.entities_json += row.has_script ? "true" : "false";
        snapshot.entities_json += ",\"components\":[";
        bool first_component = true;
        for (const auto& schema : schemas) {
            if (!world_.try_get_raw(row.id, schema.id)) continue;
            if (!first_component) snapshot.entities_json.push_back(',');
            first_component = false;
            append_snapshot_string(snapshot.entities_json, schema.name);
        }
        snapshot.entities_json += "]}";
    }
    snapshot.entities_json += "]}";

    // Selection snapshot
    const EntityId selected = editor_->selected_valid() ? editor_->selected() : EntityId::null();
    snapshot.selection_json = "{\"primary\":" +
                              std::to_string(selected.is_null() ? 0u : static_cast<uint32_t>(selected.to_bits())) +
                              ",\"selected\":[";
    if (!selected.is_null()) {
        snapshot.selection_json += std::to_string(static_cast<uint32_t>(selected.to_bits()));
    }
    snapshot.selection_json += "]}";

    // Profiler + scene statistics
    const auto& frame = profiler_.last_frame();
    snapshot.profiler_json = "{\"frame\":" + std::to_string(frames_);
    snapshot.profiler_json += ",\"dtMs\":";
    append_snapshot_float(snapshot.profiler_json, frame.dt_ms > 0.0 ? frame.dt_ms : last_dt_ * 1000.0);
    snapshot.profiler_json += ",\"entities\":" + std::to_string(world_.alive_count());
    snapshot.profiler_json += ",\"archetypeCount\":" + std::to_string(world_.archetype_count());
    snapshot.profiler_json += ",\"archetypes\":[";
    const auto archetypes = world_.archetype_stats();
    const auto& registry = ComponentRegistry::instance();
    for (size_t i = 0; i < archetypes.size(); ++i) {
        if (i > 0) snapshot.profiler_json.push_back(',');
        std::string name;
        for (size_t c = 0; c < archetypes[i].components.size(); ++c) {
            if (c > 0) name.push_back('+');
            const ComponentTypeInfo* info = registry.find(archetypes[i].components[c]);
            if (info && info->name && info->name[0] != '\0') name += info->name;
            else name += "Component";
        }
        snapshot.profiler_json += "{\"name\":";
        append_snapshot_string(snapshot.profiler_json, name);
        snapshot.profiler_json += ",\"count\":" + std::to_string(archetypes[i].entity_count) + "}";
    }
    snapshot.profiler_json += "]";
    snapshot.profiler_json += ",\"visibleInstances\":" + std::to_string(renderer_.last_stats().visible_instances);
    snapshot.profiler_json += ",\"executedPasses\":" + std::to_string(renderer_.last_stats().executed_passes);
    snapshot.profiler_json += ",\"passes\":[";
    const auto& pass_timings = render_graph_.last_pass_timings();
    for (size_t i = 0; i < pass_timings.size(); ++i) {
        if (i > 0) snapshot.profiler_json.push_back(',');
        snapshot.profiler_json += "{\"name\":";
        append_snapshot_string(snapshot.profiler_json, pass_timings[i].name);
        snapshot.profiler_json += ",\"cpuMs\":";
        append_snapshot_float(snapshot.profiler_json, pass_timings[i].cpu_ms);
        snapshot.profiler_json += ",\"gpuMs\":0}";
    }
    snapshot.profiler_json += "]";
    snapshot.profiler_json += ",\"scripts\":[";
    for (size_t i = 0; i < frame.scripts.size(); ++i) {
        if (i > 0) snapshot.profiler_json.push_back(',');
        snapshot.profiler_json += "{\"module\":";
        append_snapshot_string(snapshot.profiler_json, frame.scripts[i].module);
        snapshot.profiler_json += ",\"selfMs\":";
        append_snapshot_float(snapshot.profiler_json, frame.scripts[i].self_ms);
        snapshot.profiler_json += ",\"totalMs\":";
        append_snapshot_float(snapshot.profiler_json, frame.scripts[i].total_ms);
        snapshot.profiler_json.push_back('}');
    }
    snapshot.profiler_json += "]";
    snapshot.profiler_json += ",\"scopes\":[";
    for (size_t i = 0; i < frame.scopes.size(); ++i) {
        if (i > 0) snapshot.profiler_json.push_back(',');
        snapshot.profiler_json += "{\"name\":";
        append_snapshot_string(snapshot.profiler_json, frame.scopes[i].name);
        snapshot.profiler_json += ",\"ms\":";
        append_snapshot_float(snapshot.profiler_json, frame.scopes[i].ms);
        snapshot.profiler_json.push_back('}');
    }
    snapshot.profiler_json += "]}";
    return snapshot;
}

bool StudioRuntime::publish_snapshot(std::span<uint8_t> ring_buffer) noexcept {
    if (ring_buffer.size() < kSnapshotRingHeaderSize + 16) return false;
    SnapshotRingWriter writer(ring_buffer);
    if (!writer.valid()) {
        if (!SnapshotRingWriter::initialize(ring_buffer)) return false;
        writer = SnapshotRingWriter(ring_buffer);
        if (!writer.valid()) return false;
    }
    StudioSnapshot snapshot = build_snapshot();
    if (!writer.write_record(SnapshotRecordType::EntitySnapshot, snapshot.entities_json)) return false;
    if (!writer.write_record(SnapshotRecordType::SelectionSnapshot, snapshot.selection_json)) return false;
    if (!writer.write_record(SnapshotRecordType::ProfilerFrame, snapshot.profiler_json)) return false;
    return true;
}

bool StudioRuntime::open_scene(std::span<const std::byte> data) noexcept {
    if (!editor_) return false;
    auto doc = SceneDocument::deserialize(data);
    if (!doc) return false;
    resolve_scene_assets(*doc);
    const bool ok = editor_->load_scene(*doc);
    if (ok) {
        rebuild_physics_from_world();
        reset_luau();
        if (commands_) commands_->clear_history();
    }
    return ok;
}

Result<std::vector<std::byte>> StudioRuntime::save_scene(std::string_view name) const noexcept {
    if (!editor_) return make_error(ErrorCode::InternalError, "studio editor not initialized");
    return editor_->capture_scene(name).serialize();
}

bool StudioRuntime::play_control(uint32_t op) noexcept {
    if (!editor_) return false;
    switch (op) {
        case 0: { // Eject -> rollback
            paused_ = false;
            step_once_ = false;
            const bool ok = editor_->exit_play_rollback();
            if (ok) {
                rebuild_physics_from_world();
                reset_luau();
                if (commands_) commands_->clear_history();
            }
            return ok;
        }
        case 1: { // Play
            paused_ = false;
            step_once_ = false;
            if (editor_->is_playing()) return true;
            rebuild_physics_from_world();
            const bool ok = editor_->enter_play();
            if (ok) {
                start_play_scripts();
                if (commands_) commands_->clear_history();
            }
            return ok;
        }
        case 2: // Pause
            if (!editor_->is_playing()) return false;
            paused_ = true;
            return true;
        case 3: // Step
            if (!editor_->is_playing()) return false;
            paused_ = true;
            step_once_ = true;
            return true;
        default:
            return false;
    }
}

} // namespace moonlite::editor
