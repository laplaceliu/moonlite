#include "moonlite/runtime/engine.hpp"
#include "moonlite/core/log.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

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

    bool bridge_navmesh_build(uint32_t width, uint32_t depth, float cell_size,
                              float origin_x, float origin_z,
                              std::string_view blocked_chars) noexcept override {
        if (width == 0 || depth == 0 || width > 512 || depth > 512) return false;
        const size_t cells = static_cast<size_t>(width) * static_cast<size_t>(depth);
        if (blocked_chars.size() != cells) return false;
        std::vector<uint8_t> blocked(cells, 0);
        for (size_t i = 0; i < cells; ++i) {
            blocked[i] = (blocked_chars[i] != '0' && blocked_chars[i] != ' ') ? 1u : 0u;
        }
        return self->build_navmesh_from_grid(width, depth, cell_size, blocked, origin_x, origin_z);
    }
    void bridge_navmesh_clear() noexcept override { self->clear_navmesh(); }
    bool bridge_navmesh_has() noexcept override { return self->has_navmesh(); }
    bool bridge_navmesh_walkable(float world_x, float world_z) noexcept override {
        return self->navmesh_walkable(Vec3{world_x, 0.0f, world_z});
    }
    uint32_t bridge_navmesh_find_path(float sx, float sy, float sz,
                                      float tx, float ty, float tz,
                                      std::span<float> out_xyz, uint32_t max_points) noexcept override {
        if (!self->has_navmesh() || max_points == 0 || out_xyz.size() < static_cast<size_t>(max_points) * 3u) {
            return 0;
        }
        navmesh::NavPath path;
        if (!self->navmesh_find_path({sx, sy, sz}, {tx, ty, tz}, path) || !path.valid) return 0;
        const uint32_t count = static_cast<uint32_t>(std::min<size_t>(path.points.size(), max_points));
        for (uint32_t i = 0; i < count; ++i) {
            out_xyz[i * 3u + 0u] = path.points[i].position.x;
            out_xyz[i * 3u + 1u] = path.points[i].position.y;
            out_xyz[i * 3u + 2u] = path.points[i].position.z;
        }
        return count;
    }

    uint16_t bridge_net_host(uint16_t port) noexcept override { return self->net_host(port); }
    uint16_t bridge_net_host_ws(uint16_t port) noexcept override { return self->net_host_ws(port); }
    bool bridge_net_join(std::string_view url) noexcept override { return self->net_join(url); }
    void bridge_net_disconnect() noexcept override { self->net_disconnect(); }
    bool bridge_net_send_input(float move_x, float move_z) noexcept override {
        return self->net_send_input(move_x, move_z);
    }
    bool bridge_net_connected() noexcept override { return self->net_connected(); }
    uint64_t bridge_net_local_id() noexcept override { return self->net_local_id(); }
    uint32_t bridge_net_players(std::span<script::NetPlayerPacket> out) noexcept override {
        return static_cast<uint32_t>(self->net_poll_players(out));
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

    // ---- M1 Luau-First bindings ----
    void bridge_emit_particles(float x, float y, float z, uint32_t count, float r, float g, float b,
                               float speed_min, float speed_max, float size, float life) noexcept override {
        self->renderer_.particles().emit_burst({x, y, z}, count, {r, g, b}, speed_min, speed_max, size, life);
    }
    void bridge_particle_shockwave(float x, float y, float z, float radius, float strength) noexcept override {
        self->script_shockwave_ = render::ParticleShockwave{{x, y, z}, radius, strength};
    }
    uint32_t bridge_particle_count() noexcept override {
        return self->renderer_.particles().active_estimate();
    }
    void bridge_submit_light(float x, float y, float z, float radius,
                             float r, float g, float b, float intensity) noexcept override {
        if (self->frame_lights_.size() < 256) {
            self->frame_lights_.push_back(render::PointLight{{x, y, z}, radius, {r, g, b}, intensity,
                                                              {0.0f, -1.0f, 0.0f}, 0.0f, 0.0f, false});
        }
    }
    void bridge_set_dir_light(float dx, float dy, float dz, float r, float g, float b, float intensity) noexcept override {
        self->script_fx_.dir_light_dir = Vec3{dx, dy, dz};
        self->script_fx_.dir_light_color = Vec3{r, g, b};
        self->script_fx_.dir_light_intensity = intensity;
        self->script_fx_active_ = true;
    }
    void bridge_set_post_fx(float exposure, float bloom, float ssr, float ibl) noexcept override {
        self->script_fx_.exposure = exposure;
        self->script_fx_.bloom_intensity = bloom;
        self->script_fx_.ssr_strength = ssr;
        self->script_fx_.ibl_strength = ibl;
        self->script_fx_active_ = true;
    }
    void bridge_set_shockwave_fx(float uv_x, float uv_y, float radius, float strength) noexcept override {
        self->script_fx_.shockwave_uv[0] = uv_x;
        self->script_fx_.shockwave_uv[1] = uv_y;
        self->script_fx_.shockwave_radius = radius;
        self->script_fx_.shockwave_strength = strength;
        self->script_fx_active_ = true;
    }
    void bridge_set_chromatic(float amount) noexcept override {
        self->script_fx_.chromatic_aberration = amount;
        self->script_fx_active_ = true;
    }
    void bridge_set_clear_color(float r, float g, float b, float a) noexcept override {
        self->script_fx_.clear_rgba[0] = r;
        self->script_fx_.clear_rgba[1] = g;
        self->script_fx_.clear_rgba[2] = b;
        self->script_fx_.clear_rgba[3] = a;
        self->script_fx_active_ = true;
    }
    void bridge_set_debug_view(uint32_t mode) noexcept override {
        self->script_fx_.debug_view = static_cast<render::RenderDebugView>(mode);
        self->script_fx_active_ = true;
    }
    void bridge_set_time_scale(float scale) noexcept override { self->set_time_scale(scale); }
    double bridge_time() noexcept override { return self->elapsed_time_; }

    uint32_t bridge_play_sound(std::string_view vfs_path, float x, float y, float z, float gain) noexcept override {
        const std::string key(vfs_path);
        uint32_t clip_id = 0;
        if (const auto it = self->sound_clip_ids_.find(key); it != self->sound_clip_ids_.end()) {
            clip_id = it->second;
        } else {
            auto bytes = self->vfs_.read_file(vfs_path);
            if (!bytes) return 0;
            const bool is_ogg = bytes->size() >= 4 &&
                                std::memcmp(bytes->data(), "OggS", 4) == 0;
            auto clip = is_ogg ? audio::AudioClipAsset::decode_ogg_opus(*bytes)
                               : audio::AudioClipAsset::decode_wav(*bytes);
            if (!clip) return 0;
            clip_id = self->audio_.register_clip(std::move(*clip));
            self->sound_clip_ids_.emplace(key, clip_id);
        }
        return self->audio_.play_one_shot(clip_id, {x, y, z}, gain, audio::AudioBus::Sfx);
    }
    uint32_t bridge_play_tone(float x, float y, float z, float freq_hz, float duration_sec, float gain) noexcept override {
        audio::SoundEmitterDesc desc{};
        desc.position = {x, y, z};
        desc.frequency_hz = freq_hz;
        desc.gain = gain;
        desc.min_distance = 2.0f;
        desc.max_distance = 60.0f;
        return self->audio_.create_timed_emitter(desc, duration_sec);
    }
    void bridge_set_bus_volume(uint32_t bus, float volume) noexcept override {
        if (bus < 4) self->audio_.set_bus_volume(static_cast<audio::AudioBus>(bus), volume);
    }

    bool bridge_load_scene(std::string_view vfs_path, bool switch_scene) noexcept override {
        return self->load_scene_from_vfs(vfs_path, switch_scene);
    }
    bool bridge_unload_scene(std::string_view scene_name) noexcept override {
        self->scenes_.unload_scene(self->world_, scene_name, self->scene_context());
        return true;
    }
    uint32_t bridge_instantiate_prefab(std::string_view vfs_path, float x, float y, float z) noexcept override {
        auto bytes = self->vfs_.read_file(vfs_path);
        if (!bytes) return 0;
        auto asset = SceneAsset::deserialize_binary(*bytes);
        if (!asset) return 0;
        const Prefab prefab{asset->name, asset->entities};
        const auto spawned = self->scenes_.instantiate_prefab(self->world_, prefab, {x, y, z},
                                                              EntityId::null(), self->scene_context());
        self->dispatch_script_spawns(spawned);
        return static_cast<uint32_t>(spawned.size());
    }

    bool bridge_read_input_state(script::InputStatePacket& out) noexcept override {
        const auto in = self->host_.input_state();
        out.move_x = in.move_x;
        out.move_y = in.move_y;
        out.look_dx = in.look_dx;
        out.look_dy = in.look_dy;
        out.mouse_x = in.mouse_x;
        out.mouse_y = in.mouse_y;
        out.buttons = in.buttons_mask;
        out.pressed = in.pressed_mask;
        out.viz_mode_key = in.viz_mode_key;
        return true;
    }
    bool bridge_action_state(std::string_view action, float& axis, bool& down, bool& pressed) noexcept override {
        axis = self->input_actions_.axis(action);
        down = self->input_actions_.down(action);
        pressed = self->input_actions_.pressed(action);
        return true;
    }
    void bridge_viewport(uint32_t& width, uint32_t& height) noexcept override {
        const auto vp = self->host_.viewport();
        width = vp.width;
        height = vp.height;
    }
    void bridge_set_mouse_capture(bool enabled) noexcept override {
        self->host_.set_mouse_capture(enabled);
    }
    bool bridge_dev_flag(std::string_view name, std::string& out) noexcept override {
        const auto it = self->dev_flags_.find(std::string(name));
        if (it == self->dev_flags_.end()) return false;
        out = it->second;
        return true;
    }

    bool bridge_set_locale(std::string_view locale) noexcept override {
        return self->localization_.set_locale(locale);
    }
    bool bridge_get_locale(std::string& out) noexcept override {
        out = self->localization_.locale();
        return true;
    }
    void bridge_register_locale(std::string_view code, std::string_view name) noexcept override {
        self->localization_.register_locale(code, name);
    }
    uint32_t bridge_locales(std::vector<std::string>& codes,
                            std::vector<std::string>& names) noexcept override {
        const auto list = self->localization_.locales();
        codes.clear();
        names.clear();
        codes.reserve(list.size());
        names.reserve(list.size());
        for (const auto& entry : list) {
            codes.push_back(entry.code);
            names.push_back(entry.name);
        }
        return static_cast<uint32_t>(list.size());
    }
    uint32_t bridge_add_catalog_entry(std::string_view locale, std::string_view key,
                                      std::string_view text) noexcept override {
        self->localization_.add_catalog_entry(locale, key, text);
        return 1;
    }
    bool bridge_translate(std::string_view key, std::string& out) noexcept override {
        return self->localization_.lookup(key, out);
    }
    float bridge_measure_text(std::string_view text, float scale) noexcept override {
        return self->renderer_.measure_ui_text(text, scale);
    }

    uint32_t bridge_material(std::string_view name) noexcept override {
        return self->materials_->resolve(name);
    }
    uint32_t bridge_animator_create() noexcept override { return self->animators_.create(); }
    bool bridge_animator_add_state(uint32_t id, std::string_view state,
                                   std::string_view clip_vfs_path, float speed, bool loop) noexcept override {
        auto bytes = self->vfs_.read_file(clip_vfs_path);
        if (!bytes) return false;
        auto clip = anim::AnimationClip::deserialize(*bytes);
        if (!clip) return false;
        anim::AnimState st;
        st.name = std::string(state);
        st.clip = std::move(*clip);
        st.speed = speed;
        st.looping = loop;
        return self->animators_.add_state(id, std::move(st));
    }
    bool bridge_animator_play(uint32_t id, std::string_view state, float blend_sec) noexcept override {
        return self->animators_.play(id, state, blend_sec);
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
      localization_(cfg.default_locale),
      jobs_(0, cfg.single_threaded),
      loop_(cfg.loop_config),
      assets_(vfs_, task_graph_),
      world_(&memory_.slab()),
      rhi_(cfg.adapter_caps),
      physics_(&jobs_),
      script_bridge_(std::make_unique<ScriptBridge>(this)),
      luau_(std::make_unique<script::LuauVm>(world_, vfs_, cfg.script_config)) {
    for (const auto& [name, value] : cfg.dev_flags) {
        if (name == "locale" || name == "lang") {
            (void)localization_.set_locale(value);
            break;
        }
    }
}

MoonLiteEngine::~MoonLiteEngine() noexcept {
    // Explicitly close net endpoints, mod VMs and Luau VM before ScriptBridge/ECS/RHI/Audio/Memory subsystems are destroyed.
    net_client_.reset();
    net_server_.reset();
    net_transport_.reset();
    mod_pool_.reset();
    luau_.reset();
    script_bridge_.reset();
}

VoidResult MoonLiteEngine::initialize() noexcept {
    rhi_.set_on_graphics_reset([this](uint32_t gen) {
        host_.on_graphics_reset(gen);
    });

    (void)vfs_.opfs_cache().register_browser_opfs_warmup(task_graph_);
    (void)audio_.register_web_audioworklet();
    if (config_.enable_native_audio && host_.supports_native_audio()) {
        if (auto r = native_audio_.open(audio_); !r) {
            log_message(LogLevel::Warn, "Audio", r.error().message);
        }
    }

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
    if (config_.render_to_surface || rhi_.has_graphics_device()) {
        (void)renderer_.load_ui_font_system(rhi_, 14.0f);
    }
    (void)renderer_.register_pipeline_prewarm(task_graph_, rhi_);

    luau_->set_mesh_pool(script_bridge_.get());
    luau_->set_audio_pool(&audio_);
    luau_->set_engine_bridge(script_bridge_.get());
    if (auto r = luau_->initialize(); !r) {
        return r;
    }
    mod_pool_ = std::make_unique<script::ModVmPool>(world_, vfs_, config_.script_config);

    materials_ = std::make_unique<MaterialRegistry>(vfs_, renderer_, rhi_);
    for (const auto& [flag_name, flag_value] : config_.dev_flags) {
        dev_flags_[flag_name] = flag_value;
    }

    // Default HDR overlay steps the GPU particle system so scripts can emit particles with no C++.
    // Hosts that drive the swarm / bullet systems install their own overlay via set_hdr_overlay_callback().
    renderer_.set_hdr_overlay_callback([this](rhi::RhiDevice& dev,
                                              rhi::RhiTextureHandle hdr_tex,
                                              rhi::RhiTextureHandle depth_tex,
                                              const Mat4& view_proj,
                                              const Vec3& cam_right,
                                              const Vec3& cam_up) {
        if (user_hdr_overlay_cb_) {
            user_hdr_overlay_cb_(dev, hdr_tex, depth_tex, view_proj, cam_right, cam_up);
            return;
        }
        const float sim_dt = static_cast<float>(last_tick_dt_) * time_scale_;
        renderer_.particles().set_shockwave(script_shockwave_);
        renderer_.particles().step_and_render(dev, hdr_tex, depth_tex, view_proj, cam_right, cam_up, sim_dt);
    });

    input_actions_.register_default_actions();
    profiler_.set_enabled(config_.enable_profiler);
    if (config_.enable_script_profiling) {
        luau_->set_profiling_enabled(true);
    }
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
    if (!config_.ui_font_vfs_path.empty()) {
        (void)load_ui_font_from_vfs(config_.ui_font_vfs_path);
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

VoidResult MoonLiteEngine::boot_project_dir(std::string_view project_dir,
                                             std::string_view entry_module) noexcept {
    if (project_dir.empty()) {
        return make_error(ErrorCode::InvalidArgument, "project dir required");
    }
    vfs_.mount_host_root(std::string(project_dir));
    if (!config_.ui_font_vfs_path.empty()) {
        (void)load_ui_font_from_vfs(config_.ui_font_vfs_path);
    }
    entry_module_ = std::string(entry_module);
    if (entry_module_.empty()) return {};

    has_entry_module_ = true;
    auto init_res = luau_->call_module_function(entry_module_, "on_init", 0.0);
    world_.flush_commands();
    if (!init_res && init_res.error().code != ErrorCode::NotFound) return init_res;
    return {};
}
FrameTiming MoonLiteEngine::tick(double dt_seconds) noexcept {
    memory_.frame().reset();
    luau_->reset_frame_alloc_stats();
    rhi_.reset_frame_counters();
    profiler_.set_enabled(config_.enable_profiler);
    profiler_.begin_frame(profiler_frame_index_++, dt_seconds);
    if (luau_->profiling_enabled()) luau_->reset_script_profile();
    {
        core::ScopedProfile profile(&profiler_, "TaskGraph");
        task_graph_.tick();
    }
    input_actions_.update(host_.input_state(), host_.gamepad_state());
    last_tick_dt_ = dt_seconds;

    const auto vp = host_.viewport();
    const uint32_t width = vp.width > 0 ? vp.width : 1280;
    const uint32_t height = vp.height > 0 ? vp.height : 720;
    const double scaled_dt = dt_seconds * static_cast<double>(time_scale_);

    FrameTiming timing = loop_.step(
        scaled_dt,
        [&](double fixed_dt) {
            // Synchronization point: PreUpdate
            if (phase_cb_) phase_cb_(SystemPhase::PreUpdate, fixed_dt);
            event_bus_.dispatch_all();
            world_.flush_commands();

            {
                core::ScopedProfile profile(&profiler_, "Script");
                if (has_entry_module_) {
                    (void)luau_->call_module_function(entry_module_, "on_update", fixed_dt);
                }
                // Coroutine scheduler + ScriptComponent behaviours advance with game time
                (void)luau_->step_scheduler(fixed_dt);
                update_script_components(fixed_dt);
                if (mod_pool_) (void)mod_pool_->tick_all_mods(fixed_dt);
                net_tick_dt_ = static_cast<float>(fixed_dt);
                if (net_server_) net_server_->tick(static_cast<float>(fixed_dt));
                if (net_client_) net_client_->poll();
            }
            elapsed_time_ += fixed_dt;
            // Synchronization point: PostUpdate
            world_.flush_commands();
            if (phase_cb_) phase_cb_(SystemPhase::PostUpdate, fixed_dt);

            {
                core::ScopedProfile profile(&profiler_, "Physics");
                // C++ hot MovementSystem + Physics simulation + ECS sync
                (void)MovementSystem::integrate_velocities(world_, static_cast<float>(fixed_dt));
                physics_.step(static_cast<float>(fixed_dt), &jobs_);
                physics_.sync_to_ecs(world_);
            }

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
            camera_.aspect = static_cast<float>(width) / static_cast<float>(height);

            // Script-driven environment takes over once any script setter has been used
            if (script_fx_active_) {
                script_fx_.time_sec = static_cast<float>(elapsed_time_);
                renderer_.set_scene_fx(script_fx_);
            }

            // Entity LightComponents + per-frame lights submitted by scripts / C++ hosts
            render_lights_.clear();
            world_.each<Transform, LightComponent>([&](EntityId, Transform& t, LightComponent& light) {
                if ((light.flags & 1u) == 0u || render_lights_.size() >= 255) return;
                render_lights_.push_back(render::PointLight{t.position, light.radius, light.color, light.intensity,
                                                            {0.0f, -1.0f, 0.0f}, 0.0f, 0.0f, false});
            });
            for (const auto& light : frame_lights_) {
                if (render_lights_.size() >= 256) break;
                render_lights_.push_back(light);
            }

            {
                core::ScopedProfile profile(&profiler_, "Render");
                update_animators(static_cast<float>(scaled_dt));
                transforms_.update(world_);
                rhi_.begin_command_batch();
                renderer_.build_and_render(rhi_, render_graph_, world_, transforms_, camera_, render_lights_, width, height);
                rhi_.end_command_batch();
                if (config_.render_to_surface) {
                    (void)rhi_.present_surface();
                }
            }
            frame_lights_.clear();
            // Produce sample-rate accurate output for the elapsed tick (e.g. 800 stereo frames
            // per 1/60 s at 48 kHz) instead of a fixed 256-frame block.
            {
                core::ScopedProfile profile(&profiler_, "Audio");
                std::array<float, 2048> stereo_mix{};
                size_t frames_left = audio_.mix_buffer_frames(scaled_dt);
                while (frames_left > 0) {
                    const size_t n = std::min<size_t>(frames_left, 1024);
                    audio_.mix_and_submit(std::span<float>(stereo_mix.data(), n * 2));
                    frames_left -= n;
                }
            }
        });

    if (luau_->profiling_enabled()) {
        auto script_snapshot = luau_->script_profile_snapshot();
        for (const auto& script : script_snapshot.scripts) {
            profiler_.record_script(script.module, script.self_ms, script.total_ms, script.calls);
        }
        profiler_.set_flame_roots(std::move(script_snapshot.roots));
    }
    const auto& render_stats = renderer_.last_stats();
    profiler_.set_render_counters(render_stats.visible_instances, render_stats.active_lights,
                                  render_stats.executed_passes);
    profiler_.set_physics_bodies(static_cast<uint32_t>(physics_.body_count()));
    profiler_.set_audio_emitters(static_cast<uint32_t>(audio_.emitter_count()));
    const auto& alloc_stats = luau_->alloc_stats();
    profiler_.set_script_memory(alloc_stats.live_bytes, alloc_stats.peak_bytes, alloc_stats.frame_alloc_bytes);
    profiler_.end_frame();
    return timing;
}

SceneSpawnContext MoonLiteEngine::scene_context() noexcept {
    return SceneSpawnContext{&physics_, &audio_, &animators_, materials_.get()};
}

void MoonLiteEngine::dispatch_script_spawns(std::span<const EntityId> spawned) noexcept {
    world_.flush_commands();
    for (EntityId id : spawned) {
        const auto* sc = world_.try_get<ScriptComponent>(id);
        if (!sc || (sc->flags & 1u) == 0u || sc->module[0] == '\0') continue;
        (void)luau_->call_entity_script(sc->module, "on_spawn", id, 0.0);
    }
    world_.flush_commands();
}

std::vector<EntityId> MoonLiteEngine::instantiate_scene(const SceneAsset& scene, bool switch_scene) noexcept {
    const auto ctx = scene_context();
    auto spawned = switch_scene ? scenes_.switch_scene(world_, scene, ctx)
                                : scenes_.load_additive(world_, scene, ctx);
    dispatch_script_spawns(spawned);
    return spawned;
}

bool MoonLiteEngine::load_scene_from_vfs(std::string_view vfs_path, bool switch_scene) noexcept {
    auto bytes = vfs_.read_file(vfs_path);
    if (!bytes) return false;
    auto scene = SceneAsset::deserialize_binary(*bytes);
    if (!scene) return false;
    (void)instantiate_scene(*scene, switch_scene);
    return true;
}

bool MoonLiteEngine::load_ui_font_ttf(std::span<const std::byte> ttf_bytes, float pixel_height) noexcept {
    return renderer_.load_ui_font_ttf(rhi_, ttf_bytes, pixel_height);
}

bool MoonLiteEngine::load_ui_font_system(float pixel_height) noexcept {
    return renderer_.load_ui_font_system(rhi_, pixel_height);
}

bool MoonLiteEngine::load_ui_font_from_vfs(std::string_view vfs_path, float pixel_height) noexcept {
    auto bytes = vfs_.read_file(vfs_path);
    if (!bytes) return false;
    return renderer_.load_ui_font_ttf(rhi_, *bytes, pixel_height);
}

float MoonLiteEngine::measure_ui_text(std::string_view text, float scale) noexcept {
    return renderer_.measure_ui_text(text, scale);
}

bool MoonLiteEngine::build_navmesh_from_grid(uint32_t width, uint32_t depth, float cell_size,
                                             std::span<const uint8_t> blocked, float origin_x,
                                             float origin_z) noexcept {
    auto built = navmesh::NavMesh::build_from_grid(width, depth, cell_size, blocked, origin_x, origin_z);
    if (!built) {
        navmesh_valid_ = false;
        return false;
    }
    navmesh_ = std::move(*built);
    navmesh_valid_ = true;
    return true;
}

void MoonLiteEngine::clear_navmesh() noexcept {
    navmesh_ = navmesh::NavMesh{};
    navmesh_valid_ = false;
}

bool MoonLiteEngine::navmesh_find_path(const Vec3& start, const Vec3& end,
                                       navmesh::NavPath& out) const noexcept {
    if (!navmesh_valid_) return false;
    out = navmesh_.find_path(start, end);
    return out.valid;
}

bool MoonLiteEngine::navmesh_walkable(const Vec3& world) const noexcept {
    if (!navmesh_valid_) return false;
    uint32_t x = 0, z = 0;
    if (!navmesh_.world_to_cell(world, x, z)) return false;
    return navmesh_.is_walkable(x, z);
}

Result<uint32_t> MoonLiteEngine::load_signed_mod(std::string_view mod_id,
                                                 std::span<const std::byte> signed_packet,
                                                 const script::ModLimits& limits,
                                                 const Hash256& signing_key) noexcept {
    if (!mod_pool_) return make_error(ErrorCode::InternalError, "mod pool not initialized");
    return mod_pool_->load_signed_mod(mod_id, signed_packet, limits, signing_key);
}

void MoonLiteEngine::unload_mod(std::string_view mod_id) noexcept {
    if (mod_pool_) mod_pool_->unload_mod(mod_id);
}

script::ModStatus MoonLiteEngine::mod_status(std::string_view mod_id) const noexcept {
    return mod_pool_ ? mod_pool_->mod_status(mod_id) : script::ModStatus::Unloaded;
}

uint16_t MoonLiteEngine::net_host(uint16_t port) noexcept {
    net_disconnect();
    auto udp = std::make_unique<net::UdpTransport>(true, 0);
    if (!udp->start_server(port)) return 0;
    const uint16_t bound = udp->bound_port();
    net_transport_ = std::move(udp);
    net_server_ = std::make_unique<net::NetServer>(*net_transport_, net::kMaxPlayers);
    if (!net_server_->start(bound)) {
        net_server_.reset();
        net_transport_.reset();
        return 0;
    }
    net_bound_port_ = bound;
    return bound;
}

uint16_t MoonLiteEngine::net_host_ws(uint16_t port) noexcept {
    net_disconnect();
    auto ws = std::make_unique<net::WebSocketTransport>(true, 0);
    if (!ws->start_server(port)) return 0;
    const uint16_t bound = ws->bound_port();
    net_transport_ = std::move(ws);
    net_server_ = std::make_unique<net::NetServer>(*net_transport_, net::kMaxPlayers);
    if (!net_server_->start(bound)) {
        net_server_.reset();
        net_transport_.reset();
        return 0;
    }
    net_bound_port_ = bound;
    return bound;
}

bool MoonLiteEngine::net_join(std::string_view url) noexcept {
    net_disconnect();
    std::unique_ptr<net::NetTransport> transport;
    if (url.rfind("ws://", 0) == 0 || url.rfind("wss://", 0) == 0) {
        transport = std::make_unique<net::WebSocketTransport>(false, 0);
    }
#if defined(__EMSCRIPTEN__)
    else {
        transport = std::make_unique<net::WebTransportTransport>();
    }
#else
    else {
        transport = std::make_unique<net::UdpTransport>(false, 0);
    }
#endif
    if (!transport->connect(url)) return false;
    net_transport_ = std::move(transport);
    net_client_ = std::make_unique<net::NetClient>(*net_transport_);
    if (!net_client_->connect(0)) {
        net_client_.reset();
        net_transport_.reset();
        return false;
    }
    return true;
}

void MoonLiteEngine::net_disconnect() noexcept {
    if (net_client_) net_client_->disconnect();
    if (net_server_) net_server_->stop();
    net_client_.reset();
    net_server_.reset();
    net_transport_.reset();
    net_bound_port_ = 0;
}

bool MoonLiteEngine::net_send_input(float move_x, float move_z) noexcept {
    if (!net_client_) return false;
    net::NetInput in{};
    in.dt = net_tick_dt_;
    in.move_x = move_x;
    in.move_y = move_z;
    return net_client_->send_input(in);
}

bool MoonLiteEngine::net_connected() const noexcept {
    return (net_client_ && net_client_->is_connected()) || (net_server_ && net_server_->is_running());
}

uint64_t MoonLiteEngine::net_local_id() const noexcept {
    return net_client_ ? net_client_->local_peer_id() : 0;
}

size_t MoonLiteEngine::net_poll_players(std::span<script::NetPlayerPacket> out) noexcept {
    size_t count = 0;
    auto copy_player = [&](const net::PlayerState& p) {
        if (count >= out.size()) return;
        script::NetPlayerPacket& dst = out[count++];
        dst.peer_id = p.peer_id;
        dst.position[0] = p.position.x;
        dst.position[1] = p.position.y;
        dst.position[2] = p.position.z;
        dst.score = p.score;
        dst.last_input_seq = p.last_input_seq;
    };
    if (net_server_) {
        for (const auto& p : net_server_->players()) copy_player(p);
    } else if (net_client_) {
        if (const net::NetSnapshot* snap = net_client_->latest_snapshot()) {
            for (const auto& p : snap->players) copy_player(p);
        }
    }
    return count;
}

void MoonLiteEngine::update_script_components(double dt) noexcept {
    script_entity_scratch_.clear();
    world_.each<ScriptComponent>([&](EntityId id, ScriptComponent& sc) {
        if ((sc.flags & 1u) == 0u || sc.module[0] == '\0') return;
        ScriptEntityRef ref{};
        ref.id = id;
        std::memcpy(ref.module, sc.module, sizeof(ref.module));
        script_entity_scratch_.push_back(ref);
    });
    for (const auto& ref : script_entity_scratch_) {
        (void)luau_->call_entity_script(ref.module, "on_update", ref.id, dt);
    }
    world_.flush_commands();
}

void MoonLiteEngine::update_animators(float dt) noexcept {
    world_.each<AnimatorComponent>([&](EntityId id, AnimatorComponent& animator) {
        if ((animator.flags & 1u) == 0u) return;
        const auto* skel = animators_.skeleton(animator.animator_id);
        if (!skel || skel->joints.empty()) return;
        skin_scratch_.assign(skel->joints.size(), Mat4::identity());
        Vec3 root_delta{};
        if (!animators_.update(animator.animator_id, dt * animator.speed, skin_scratch_, root_delta)) return;
        renderer_.set_bone_matrices(skin_scratch_);
        if (Transform* t = world_.try_get_mut<Transform>(id)) {
            t->position += root_delta;
            t->dirty = 1;
        }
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


namespace {

std::string strip_dir_and_ext(std::string_view path) noexcept {
    const size_t slash = path.find_last_of('/');
    std::string_view file = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    if (dot != std::string_view::npos) file = file.substr(0, dot);
    return std::string(file);
}

// "scripts/game/player.luau" -> "game/player"; a bare module name is returned unchanged.
std::string module_name_from_path(std::string_view path) noexcept {
    std::string mod(path);
    if (mod.rfind("scripts/", 0) == 0) mod.erase(0, 8);
    const size_t dot = mod.find_last_of('.');
    if (dot != std::string::npos) {
        const std::string_view ext(mod.data() + dot, mod.size() - dot);
        if (ext == ".luau" || ext == ".luauc") mod.erase(dot);
    }
    return mod;
}

} // namespace

VoidResult MoonLiteEngine::hot_reload_asset(AssetKind kind, std::string_view path,
                                             std::span<const std::byte> payload) noexcept {
    if (path.empty()) return make_error(ErrorCode::InvalidArgument, "hot reload needs an asset path");

    switch (kind) {
    case AssetKind::Script:
        return hot_reload_script(module_name_from_path(path),
                                 std::vector<std::byte>(payload.begin(), payload.end()));

    case AssetKind::Scene: {
        auto scene = SceneAsset::deserialize_binary(payload);
        if (!scene) return std::unexpected(scene.error());
        vfs_.put_overlay_file(std::string(path), std::vector<std::byte>(payload.begin(), payload.end()));
        // Replace the live instance of this scene (if any) and re-run its ScriptComponent on_spawn hooks.
        const bool was_active = (scenes_.active_scene() == scene->name);
        if (scenes_.scene_entity_count(scene->name) > 0) {
            scenes_.unload_scene(world_, scene->name, scene_context());
        }
        (void)instantiate_scene(*scene, was_active);
        return {};
    }

    case AssetKind::Material: {
        auto doc = MaterialAssetDoc::deserialize(payload);
        if (!doc) return std::unexpected(doc.error());
        vfs_.put_overlay_file(std::string(path), std::vector<std::byte>(payload.begin(), payload.end()));
        if (!materials_->reload_path(path)) {
            return make_error(ErrorCode::InvalidFormat, "failed to apply hot-reloaded material");
        }
        return {};
    }

    case AssetKind::Shader: {
        const std::string stem = strip_dir_and_ext(path);
        const std::string_view wgsl(reinterpret_cast<const char*>(payload.data()), payload.size());
        if (!renderer_.reload_shader(rhi_, stem, wgsl)) {
            return make_error(ErrorCode::InvalidFormat, "unsupported or invalid hot-reloaded shader");
        }
        return {};
    }
    }
    return make_error(ErrorCode::InvalidArgument, "unknown asset kind");
}
VoidResult MoonLiteEngine::simulate_device_lost() noexcept {
    return rhi_.handle_device_lost();
}

} // namespace moonlite
