#include "moonlite/runtime/engine.hpp"
#include "moonlite/core/log.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite {

struct MoonLiteEngine::ScriptBridge final : script::IScriptEngineBridge, script::ResourceHandleTarget {
    explicit ScriptBridge(MoonLiteEngine* engine) noexcept : self(engine) {}

    uint32_t bridge_raycast_batch(std::span<const script::RaycastReqPacket> reqs,
                                  std::span<script::RaycastHitPacket> hits) noexcept override {
        const size_t n = std::min(reqs.size(), hits.size());
        if (n == 0) return 0;

        constexpr size_t kStackCap = 64;
        physics::RayQuery stack_q[kStackCap];
        physics::RaycastHit stack_h[kStackCap];
        std::vector<physics::RayQuery> heap_q;
        std::vector<physics::RaycastHit> heap_h;
        std::span<physics::RayQuery> q_span;
        std::span<physics::RaycastHit> h_span;
        if (n <= kStackCap) {
            q_span = std::span<physics::RayQuery>(stack_q, n);
            h_span = std::span<physics::RaycastHit>(stack_h, n);
        } else {
            heap_q.resize(n);
            heap_h.resize(n);
            q_span = heap_q;
            h_span = heap_h;
        }
        for (size_t i = 0; i < n; ++i) {
            q_span[i].ray.origin = {reqs[i].origin[0], reqs[i].origin[1], reqs[i].origin[2]};
            q_span[i].ray.direction = Vec3{reqs[i].dir[0], reqs[i].dir[1], reqs[i].dir[2]}.normalized();
            q_span[i].max_distance = reqs[i].max_distance;
        }
        self->physics_.raycast_batch(q_span, h_span, &self->jobs_);

        uint32_t hit_count = 0;
        for (size_t i = 0; i < n; ++i) {
            hits[i].hit = h_span[i].hit ? 1u : 0u;
            hits[i].body_id = h_span[i].body_id;
            hits[i].distance = h_span[i].distance;
            hits[i].position[0] = h_span[i].point.x;
            hits[i].position[1] = h_span[i].point.y;
            hits[i].position[2] = h_span[i].point.z;
            if (h_span[i].hit) ++hit_count;
        }
        return hit_count;
    }

    uint32_t bridge_overlap_sphere(float x, float y, float z, float radius,
                                   std::span<uint32_t> out_ids) noexcept override {
        return self->physics_.overlap_sphere(physics::OverlapQuery{{x, y, z}, radius}, out_ids);
    }

    uint32_t bridge_create_mesh(std::string_view vfs_path) noexcept override {
        uint32_t id = 0;
        if (auto data = self->vfs_.read_file(vfs_path)) {
            if (auto asset = render::MeshAsset::deserialize(*data)) {
                id = self->renderer_.register_mesh(self->rhi_, *asset);
            }
        }
        if (id == 0) {
            id = self->renderer_.register_mesh(self->rhi_, render::MeshAsset::make_unit_cube());
        }
        if (id > 0) {
            if (id >= mesh_alive_.size()) {
                mesh_alive_.resize(id + 1, false);
                mesh_refs_.resize(id + 1, 0);
            }
            mesh_alive_[id] = true;
        }
        return id;
    }

    uint32_t bridge_create_audio_emitter(float x, float y, float z, float freq_hz) noexcept override {
        audio::SoundEmitterDesc desc{};
        desc.position = {x, y, z};
        desc.frequency_hz = freq_hz;
        return self->audio_.create_emitter(desc);
    }

    void bridge_set_camera(float px, float py, float pz, float tx, float ty, float tz) noexcept override {
        self->camera_.position = {px, py, pz};
        self->camera_.target = {tx, ty, tz};
    }

    void bridge_set_listener(float px, float py, float pz, float fx, float fy, float fz) noexcept override {
        const Vec3 fwd = Vec3{fx, fy, fz}.normalized();
        Vec3 right = Vec3::cross(fwd, Vec3{0.0f, 1.0f, 0.0f});
        if (right.length_sq() < 1e-6f) right = Vec3{1.0f, 0.0f, 0.0f};
        self->audio_.set_listener(audio::SpatialListener{{px, py, pz}, fwd, right.normalized()});
    }

    bool bridge_read_input(script::InputPacket& out) noexcept override {
        const auto in = self->host_.input_state();
        out.move_x = in.move_x;
        out.move_y = in.move_y;
        out.look_dx = in.look_dx;
        out.look_dy = in.look_dy;
        out.buttons = in.buttons_mask;
        return true;
    }

    void bridge_draw_ui_rect(float x, float y, float w, float h,
                             float r, float g, float b, float a) noexcept override {
        self->renderer_.queue_ui_rect(x, y, w, h, r, g, b, a);
    }

    void bridge_draw_ui_text(float x, float y, float scale, std::string_view text,
                             float r, float g, float b, float a) noexcept override {
        self->renderer_.queue_ui_text(x, y, scale, text, r, g, b, a);
    }

    void bridge_play_animation(EntityId /*entity*/, std::string_view /*clip*/, float time_sec) noexcept override {
        Mat4 bone0 = Mat4::from_trs({0.0f, 0.05f * std::sin(time_sec), 0.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f});
        self->renderer_.set_bone_matrices(std::span<const Mat4>(&bone0, 1));
    }

    bool bridge_cloud_write(std::string_view key, std::span<const std::byte> data) noexcept override {
        return static_cast<bool>(self->host_.write_cloud_save(key, data));
    }

    bool bridge_cloud_read(std::string_view key, std::vector<std::byte>& out) noexcept override {
        auto r = self->host_.read_cloud_save(key);
        if (!r) return false;
        out = std::move(*r);
        return true;
    }

    bool bridge_leaderboard_submit(std::string_view board, int64_t score) noexcept override {
        return static_cast<bool>(self->host_.submit_leaderboard(board, score));
    }

    bool bridge_iap_purchase(std::string_view sku) noexcept override {
        auto r = self->host_.purchase_iap(sku);
        return r && *r;
    }

    bool bridge_net_send(std::string_view channel, std::span<const std::byte> data) noexcept override {
        return static_cast<bool>(self->host_.send_multiplayer_message(channel, data));
    }

    uint32_t bridge_add_rigidbody(EntityId entity, uint8_t shape_type, uint8_t motion_type,
                                  float hx, float hy, float hz, float mass, bool is_sensor) noexcept override {
        physics::BodyDesc desc{};
        desc.entity = entity;
        desc.shape = shape_type <= 4 ? static_cast<physics::ShapeType>(shape_type) : physics::ShapeType::Box;
        desc.motion = motion_type <= 2 ? static_cast<physics::MotionType>(motion_type) : physics::MotionType::Dynamic;
        desc.half_extents = {hx, hy, hz};
        desc.mass = mass;
        desc.is_sensor = is_sensor;
        if (const Transform* tr = self->world_.try_get<Transform>(entity)) {
            desc.position = tr->position;
            desc.rotation = tr->rotation;
        }
        return self->physics_.create_body(desc);
    }

    void bridge_apply_impulse(uint32_t body_id, float ix, float iy, float iz) noexcept override {
        self->physics_.add_impulse(body_id, {ix, iy, iz});
    }

    void bridge_set_velocity(uint32_t body_id, float vx, float vy, float vz) noexcept override {
        self->physics_.set_linear_velocity(body_id, {vx, vy, vz});
    }

    uint32_t bridge_poll_collisions(std::span<script::CollisionPacket> out_events) noexcept override {
        const size_t n = std::min(out_events.size(), self->pending_script_collisions_.size());
        for (size_t i = 0; i < n; ++i) {
            const auto& ev = self->pending_script_collisions_[i];
            out_events[i].entity_a_bits = static_cast<uint32_t>(ev.entity_a.to_bits());
            out_events[i].entity_b_bits = static_cast<uint32_t>(ev.entity_b.to_bits());
            out_events[i].body_a = ev.body_a;
            out_events[i].body_b = ev.body_b;
            out_events[i].point[0] = ev.point.x;
            out_events[i].point[1] = ev.point.y;
            out_events[i].point[2] = ev.point.z;
            out_events[i].event_flags = static_cast<uint32_t>(ev.type) | (ev.is_sensor ? 4u : 0u);
        }
        self->pending_script_collisions_.clear();
        return static_cast<uint32_t>(n);
    }

    // ResourceHandleTarget for script mesh handles
    void add_script_ref(uint32_t resource_id) noexcept override {
        if (resource_id < mesh_refs_.size()) ++mesh_refs_[resource_id];
    }
    void release_script_ref(uint32_t resource_id) noexcept override {
        if (resource_id < mesh_refs_.size() && mesh_refs_[resource_id] > 0) --mesh_refs_[resource_id];
    }
    void explicit_destroy(uint32_t resource_id) noexcept override {
        if (resource_id < mesh_alive_.size()) mesh_alive_[resource_id] = false;
    }
    bool is_alive(uint32_t resource_id) const noexcept override {
        return resource_id < mesh_alive_.size() && mesh_alive_[resource_id];
    }

    MoonLiteEngine* self{nullptr};
    std::vector<bool> mesh_alive_{false};
    std::vector<uint32_t> mesh_refs_{0};
};

MoonLiteEngine::MoonLiteEngine(platform::PlatformHost& host, EngineConfig cfg) noexcept
    : host_(host),
      config_(cfg),
      jobs_(0, cfg.single_threaded),
      loop_(cfg.loop_config),
      assets_(vfs_, task_graph_),
      world_(&memory_.slab()),
      rhi_(cfg.adapter_caps),
      physics_(&jobs_),
      script_bridge_(std::make_unique<ScriptBridge>(this)),
      luau_(std::make_unique<script::LuauVm>(world_, vfs_, cfg.script_config)) {}

MoonLiteEngine::~MoonLiteEngine() noexcept {
    // Explicitly close Luau VM before ScriptBridge/ECS/RHI/Audio/Memory subsystems are destroyed (ecs_luau_binding.md §1.2)
    luau_.reset();
    script_bridge_.reset();
}

VoidResult MoonLiteEngine::initialize() noexcept {
    rhi_.set_on_graphics_reset([this](uint32_t gen) {
        host_.on_graphics_reset(gen);
    });

    (void)vfs_.opfs_cache().register_browser_opfs_warmup(task_graph_);
    (void)audio_.register_web_audioworklet();

    if (config_.enable_webgpu) {
        const auto surf = host_.native_surface();
        if (auto r = rhi_.initialize_webgpu(surf); !r) {
            log_message(LogLevel::Warn, "WebGPU", r.error().message);
        } else if (config_.render_to_surface && surf.kind != platform::NativeSurfaceDesc::Kind::None) {
            const auto vp = host_.viewport();
            (void)rhi_.configure_surface(vp.width, vp.height);
        }
    }

    if (auto r = renderer_.initialize(rhi_, config_.render_to_surface); !r) {
        return r;
    }

    luau_->set_mesh_pool(script_bridge_.get());
    luau_->set_audio_pool(&audio_);
    luau_->set_engine_bridge(script_bridge_.get());
    if (auto r = luau_->initialize(); !r) {
        return r;
    }

    input_actions_.register_default_actions();
    log_message(LogLevel::Info, "MoonLite", "Engine initialized");
    return {};
}

VoidResult MoonLiteEngine::boot_gpak(GpakPackage pkg) noexcept {
    const auto& manifest = pkg.manifest();
    if (!pkg.is_engine_compatible(EngineVersion::kMajor, EngineVersion::kMinor,
                                  EngineVersion::kMinBytecodeVersion, EngineVersion::kMaxBytecodeVersion)) {
        return make_error(ErrorCode::UnsupportedVersion, "gpak engine or bytecode version incompatible");
    }

    // Grant capabilities declared in manifest (injects live Capability Objects into `moonlite.*`)
    const uint64_t caps = manifest.capabilities_mask;
    luau_->grant_capability("cloud_save", (caps & static_cast<uint64_t>(CapabilityFlag::CloudSave)) != 0);
    luau_->grant_capability("leaderboard", (caps & static_cast<uint64_t>(CapabilityFlag::Leaderboard)) != 0);
    luau_->grant_capability("iap", (caps & static_cast<uint64_t>(CapabilityFlag::IAP)) != 0);
    luau_->grant_capability("multiplayer", (caps & static_cast<uint64_t>(CapabilityFlag::Multiplayer)) != 0);

    entry_module_ = manifest.entry_module;
    if (auto r = vfs_.mount_gpak(std::move(pkg)); !r) {
        return r;
    }

    if (!entry_module_.empty()) {
        has_entry_module_ = true;
        auto init_res = luau_->call_module_function(entry_module_, "on_init", 0.0);
        world_.flush_commands();
        if (!init_res && init_res.error().code != ErrorCode::NotFound) {
            return init_res;
        }
    }
    return {};
}

FrameTiming MoonLiteEngine::tick(double dt_seconds) noexcept {
    memory_.frame().reset();
    luau_->reset_frame_alloc_stats();
    rhi_.reset_frame_counters();
    task_graph_.tick();
    input_actions_.update(host_.input_state());

    const auto vp = host_.viewport();
    const uint32_t width = vp.width > 0 ? vp.width : 1280;
    const uint32_t height = vp.height > 0 ? vp.height : 720;
    const double scaled_dt = dt_seconds * static_cast<double>(time_scale_);

    return loop_.step(
        scaled_dt,
        [&](double fixed_dt) {
            // Synchronization point: PreUpdate
            if (phase_cb_) phase_cb_(SystemPhase::PreUpdate, fixed_dt);
            event_bus_.dispatch_all();
            world_.flush_commands();

            if (has_entry_module_) {
                (void)luau_->call_module_function(entry_module_, "on_update", fixed_dt);
            }
            // Synchronization point: PostUpdate
            world_.flush_commands();
            if (phase_cb_) phase_cb_(SystemPhase::PostUpdate, fixed_dt);

            // C++ hot MovementSystem + Physics simulation + ECS sync
            (void)MovementSystem::integrate_velocities(world_, static_cast<float>(fixed_dt));
            physics_.step(static_cast<float>(fixed_dt), &jobs_);
            physics_.sync_to_ecs(world_);

            // Drain Jolt ContactListener events into EventBus and script buffer queue
            auto collisions = physics_.drain_collision_events();
            for (const auto& ev : collisions) {
                event_bus_.publish(ev);
                if (pending_script_collisions_.size() < 256) {
                    pending_script_collisions_.push_back(ev);
                }
            }

            // Synchronization point: PostPhysics
            event_bus_.dispatch_all();
            if (phase_cb_) phase_cb_(SystemPhase::PostPhysics, fixed_dt);
            world_.flush_commands();
        },
        [&](double alpha) {
            // Synchronization point: PreRender
            if (phase_cb_) phase_cb_(SystemPhase::PreRender, alpha);
            world_.flush_commands();

            transforms_.update(world_);
            renderer_.build_and_render(rhi_, render_graph_, world_, transforms_, camera_, frame_lights_, width, height);
            if (config_.render_to_surface) {
                (void)rhi_.present_surface();
            }
            float stereo_mix[512];
            audio_.mix_and_submit(stereo_mix);
        });
}

VoidResult MoonLiteEngine::hot_reload_script(std::string_view module_name, std::vector<std::byte> new_data) noexcept {
    std::string vpath = "scripts/" + std::string(module_name);
    if (new_data.size() > 0 && static_cast<uint8_t>(new_data[0]) < 16) {
        vpath += ".luauc";
    } else {
        vpath += ".luau";
    }
    vfs_.put_overlay_file(std::move(vpath), std::move(new_data));
    auto res = luau_->hot_reload_module(module_name);
    world_.flush_commands();
    return res;
}

VoidResult MoonLiteEngine::simulate_device_lost() noexcept {
    return rhi_.handle_device_lost();
}

} // namespace moonlite
