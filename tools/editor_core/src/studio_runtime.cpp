#include "moonlite/editor/studio_runtime.hpp"

#include "moonlite/core/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace moonlite::editor {

StudioRuntime::StudioRuntime(StudioRuntimeConfig cfg) noexcept
    : cfg_(cfg),
      luau_(cfg.enable_scripting
                ? std::make_unique<script::LuauVm>(world_, vfs_, cfg.script_config)
                : nullptr),
      editor_(std::make_unique<EditorSession>(world_)),
      physics_(nullptr),
      width_(cfg.width ? cfg.width : 1280u),
      height_(cfg.height ? cfg.height : 720u) {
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
    if (auto r = luau_->step_scheduler(dt); !r) {
        // Script errors are reported through the sandboxed VM; keep the editor alive.
    }
    world_.each<ScriptComponent>([&](EntityId id, ScriptComponent& sc) {
        if ((sc.flags & 1u) == 0u || sc.module[0] == '\0') return;
        (void)luau_->call_entity_script(sc.module, "on_update", id, dt);
    });
    world_.flush_commands();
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

    if (host_) {
        const auto input = host_->input_state();
        update_camera(input, static_cast<float>(dt));
        if (!host_->poll_events()) {
            // Worker host never requests quit via DOM; kept for interface completeness.
        }
    }

    const bool playing = editor_ && editor_->is_playing();
    const bool simulate = playing && (!paused_ || step_once_);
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

    if (renderer_ready_) {
        renderer_.build_and_render(rhi_, render_graph_, world_, transforms_, camera_, render_lights_,
                                   width_, height_);
        if (use_surface_ && rhi_.has_webgpu_device()) {
            (void)rhi_.present_surface();
        }
    }
    ++frames_;
    elapsed_ += dt;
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
    if (!initialized_) {
        luau_.reset();
        editor_.reset();
        return;
    }
    // Destroy script VM and editor session before ECS world/VFS/storage members.
    luau_.reset();
    editor_.reset();
    rhi_.shutdown_webgpu();
    initialized_ = false;
    renderer_ready_ = false;
    frames_ = 0;
    elapsed_ = 0.0;
    host_ = nullptr;
}

bool StudioRuntime::open_scene(std::span<const std::byte> data) noexcept {
    if (!editor_) return false;
    auto doc = SceneDocument::deserialize(data);
    if (!doc) return false;
    return editor_->load_scene(*doc);
}

Result<std::vector<std::byte>> StudioRuntime::save_scene(std::string_view name) const noexcept {
    if (!editor_) return make_error(ErrorCode::InternalError, "studio editor not initialized");
    return editor_->capture_scene(name).serialize();
}

bool StudioRuntime::play_control(uint32_t op) noexcept {
    if (!editor_) return false;
    switch (op) {
        case 0: // Eject -> rollback
            paused_ = false;
            step_once_ = false;
            return editor_->exit_play_rollback();
        case 1: // Play
            paused_ = false;
            step_once_ = false;
            return editor_->is_playing() ? true : editor_->enter_play();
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
