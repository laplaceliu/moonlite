#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/profiler.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/script/buffer_protocol.hpp"
#include "moonlite/script/resource_handle.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct lua_State;
struct lua_Debug;

namespace moonlite::script {

void on_luau_debugstep(lua_State* L, lua_Debug* ar) noexcept;

struct IScriptEngineBridge {
    virtual ~IScriptEngineBridge() = default;

    virtual uint32_t bridge_raycast_batch(std::span<const RaycastReqPacket> reqs,
                                          std::span<RaycastHitPacket> hits) noexcept {
        (void)reqs;
        (void)hits;
        return 0;
    }
    virtual uint32_t bridge_overlap_sphere(float x, float y, float z, float radius,
                                           std::span<uint32_t> out_ids) noexcept {
        (void)x;
        (void)y;
        (void)z;
        (void)radius;
        (void)out_ids;
        return 0;
    }
    virtual uint32_t bridge_create_mesh(std::string_view vfs_path) noexcept {
        (void)vfs_path;
        return 0;
    }
    virtual uint32_t bridge_create_audio_emitter(float x, float y, float z, float freq_hz) noexcept {
        (void)x;
        (void)y;
        (void)z;
        (void)freq_hz;
        return 0;
    }
    virtual void bridge_set_camera(float px, float py, float pz, float tx, float ty, float tz) noexcept {
        (void)px;
        (void)py;
        (void)pz;
        (void)tx;
        (void)ty;
        (void)tz;
    }
    virtual void bridge_set_listener(float px, float py, float pz, float fx, float fy, float fz) noexcept {
        (void)px;
        (void)py;
        (void)pz;
        (void)fx;
        (void)fy;
        (void)fz;
    }
    virtual bool bridge_read_input(InputPacket& out) noexcept {
        (void)out;
        return false;
    }
    virtual void bridge_draw_ui_rect(float x, float y, float w, float h,
                                     float r, float g, float b, float a) noexcept {
        (void)x;
        (void)y;
        (void)w;
        (void)h;
        (void)r;
        (void)g;
        (void)b;
        (void)a;
    }
    virtual void bridge_draw_ui_text(float x, float y, float scale, std::string_view text,
                                     float r, float g, float b, float a) noexcept {
        (void)x;
        (void)y;
        (void)scale;
        (void)text;
        (void)r;
        (void)g;
        (void)b;
        (void)a;
    }
    virtual void bridge_play_animation(EntityId entity, std::string_view clip_name, float time_sec) noexcept {
        (void)entity;
        (void)clip_name;
        (void)time_sec;
    }
    virtual bool bridge_cloud_write(std::string_view key, std::span<const std::byte> data) noexcept {
        (void)key;
        (void)data;
        return false;
    }
    virtual bool bridge_cloud_read(std::string_view key, std::vector<std::byte>& out) noexcept {
        (void)key;
        (void)out;
        return false;
    }
    virtual bool bridge_leaderboard_submit(std::string_view board, int64_t score) noexcept {
        (void)board;
        (void)score;
        return false;
    }
    virtual bool bridge_iap_purchase(std::string_view sku) noexcept {
        (void)sku;
        return false;
    }
    virtual bool bridge_net_send(std::string_view channel, std::span<const std::byte> data) noexcept {
        (void)channel;
        (void)data;
        return false;
    }
    virtual uint32_t bridge_add_rigidbody(EntityId entity, uint8_t shape_type, uint8_t motion_type,
                                          float hx, float hy, float hz, float mass, bool is_sensor) noexcept {
        (void)entity;
        (void)shape_type;
        (void)motion_type;
        (void)hx;
        (void)hy;
        (void)hz;
        (void)mass;
        (void)is_sensor;
        return 0;
    }
    virtual void bridge_apply_impulse(uint32_t body_id, float ix, float iy, float iz) noexcept {
        (void)body_id;
        (void)ix;
        (void)iy;
        (void)iz;
    }
    virtual void bridge_set_velocity(uint32_t body_id, float vx, float vy, float vz) noexcept {
        (void)body_id;
        (void)vx;
        (void)vy;
        (void)vz;
    }
    virtual uint32_t bridge_poll_collisions(std::span<CollisionPacket> out_events) noexcept {
        (void)out_events;
        return 0;
    }

    // ---- M1 Luau-First bindings (GPU particles, lights, audio triggers, scene switching, input) ----
    virtual void bridge_emit_particles(float x, float y, float z, uint32_t count,
                                       float r, float g, float b,
                                       float speed_min, float speed_max, float size, float life) noexcept {
        (void)x; (void)y; (void)z; (void)count; (void)r; (void)g; (void)b;
        (void)speed_min; (void)speed_max; (void)size; (void)life;
    }
    virtual void bridge_particle_shockwave(float x, float y, float z, float radius, float strength) noexcept {
        (void)x; (void)y; (void)z; (void)radius; (void)strength;
    }
    virtual uint32_t bridge_particle_count() noexcept { return 0; }
    virtual void bridge_submit_light(float x, float y, float z, float radius,
                                     float r, float g, float b, float intensity) noexcept {
        (void)x; (void)y; (void)z; (void)radius; (void)r; (void)g; (void)b; (void)intensity;
    }
    virtual void bridge_set_dir_light(float dx, float dy, float dz, float r, float g, float b, float intensity) noexcept {
        (void)dx; (void)dy; (void)dz; (void)r; (void)g; (void)b; (void)intensity;
    }
    virtual void bridge_set_post_fx(float exposure, float bloom, float ssr, float ibl) noexcept {
        (void)exposure; (void)bloom; (void)ssr; (void)ibl;
    }
    virtual void bridge_set_shockwave_fx(float uv_x, float uv_y, float radius, float strength) noexcept {
        (void)uv_x; (void)uv_y; (void)radius; (void)strength;
    }
    virtual void bridge_set_chromatic(float amount) noexcept { (void)amount; }
    virtual void bridge_set_clear_color(float r, float g, float b, float a) noexcept {
        (void)r; (void)g; (void)b; (void)a;
    }
    virtual void bridge_set_debug_view(uint32_t mode) noexcept { (void)mode; }
    virtual void bridge_set_time_scale(float scale) noexcept { (void)scale; }
    virtual double bridge_time() noexcept { return 0.0; }
    virtual uint32_t bridge_play_sound(std::string_view vfs_path, float x, float y, float z, float gain) noexcept {
        (void)vfs_path; (void)x; (void)y; (void)z; (void)gain;
        return 0;
    }
    virtual uint32_t bridge_play_tone(float x, float y, float z, float freq_hz, float duration_sec, float gain) noexcept {
        (void)x; (void)y; (void)z; (void)freq_hz; (void)duration_sec; (void)gain;
        return 0;
    }
    virtual void bridge_set_bus_volume(uint32_t bus, float volume) noexcept {
        (void)bus; (void)volume;
    }
    virtual bool bridge_load_scene(std::string_view vfs_path, bool switch_scene) noexcept {
        (void)vfs_path; (void)switch_scene;
        return false;
    }
    virtual bool bridge_unload_scene(std::string_view scene_name) noexcept {
        (void)scene_name;
        return false;
    }
    virtual uint32_t bridge_instantiate_prefab(std::string_view vfs_path, float x, float y, float z) noexcept {
        (void)vfs_path; (void)x; (void)y; (void)z;
        return 0;
    }
    virtual bool bridge_read_input_state(InputStatePacket& out) noexcept {
        (void)out;
        return false;
    }
    virtual bool bridge_action_state(std::string_view action, float& axis, bool& down, bool& pressed) noexcept {
        (void)action; (void)axis; (void)down; (void)pressed;
        return false;
    }
    virtual void bridge_viewport(uint32_t& width, uint32_t& height) noexcept {
        (void)width; (void)height;
    }
    virtual void bridge_set_mouse_capture(bool enabled) noexcept { (void)enabled; }
    virtual bool bridge_dev_flag(std::string_view name, std::string& out) noexcept {
        (void)name; (void)out;
        return false;
    }
    // ---- Localization / i18n bindings ----
    virtual bool bridge_set_locale(std::string_view locale) noexcept {
        (void)locale;
        return false;
    }
    virtual bool bridge_get_locale(std::string& out) noexcept {
        (void)out;
        return false;
    }
    virtual void bridge_register_locale(std::string_view code, std::string_view name) noexcept {
        (void)code; (void)name;
    }
    virtual uint32_t bridge_locales(std::vector<std::string>& codes,
                                    std::vector<std::string>& names) noexcept {
        (void)codes; (void)names;
        return 0;
    }
    virtual uint32_t bridge_add_catalog_entry(std::string_view locale, std::string_view key,
                                              std::string_view text) noexcept {
        (void)locale; (void)key; (void)text;
        return 0;
    }
    virtual bool bridge_translate(std::string_view key, std::string& out) noexcept {
        (void)key; (void)out;
        return false;
    }
    // Width in pixels of `text` at UI scale using the active UI font (0 = unavailable).
    virtual float bridge_measure_text(std::string_view text, float scale) noexcept {
        (void)text; (void)scale;
        return 0.0f;
    }
    virtual uint32_t bridge_material(std::string_view name) noexcept {
        (void)name;
        return 0;
    }
    virtual uint32_t bridge_animator_create() noexcept { return 0; }
    virtual bool bridge_animator_add_state(uint32_t id, std::string_view state,
                                           std::string_view clip_vfs_path, float speed, bool loop) noexcept {
        (void)id; (void)state; (void)clip_vfs_path; (void)speed; (void)loop;
        return false;
    }
    virtual bool bridge_animator_play(uint32_t id, std::string_view state, float blend_sec) noexcept {
        (void)id; (void)state; (void)blend_sec;
        return false;
    }

    // ---- M4 NavMesh runtime bindings ----
    virtual bool bridge_navmesh_build(uint32_t width, uint32_t depth, float cell_size,
                                      float origin_x, float origin_z,
                                      std::string_view blocked_chars) noexcept {
        (void)width; (void)depth; (void)cell_size; (void)origin_x; (void)origin_z;
        (void)blocked_chars;
        return false;
    }
    virtual void bridge_navmesh_clear() noexcept {}
    virtual bool bridge_navmesh_has() noexcept { return false; }
    virtual bool bridge_navmesh_walkable(float world_x, float world_z) noexcept {
        (void)world_x; (void)world_z;
        return false;
    }
    virtual uint32_t bridge_navmesh_find_path(float sx, float sy, float sz,
                                              float tx, float ty, float tz,
                                              std::span<float> out_xyz, uint32_t max_points) noexcept {
        (void)sx; (void)sy; (void)sz; (void)tx; (void)ty; (void)tz; (void)out_xyz; (void)max_points;
        return 0;
    }

    // ---- M5 multiplayer runtime bindings ----
    virtual uint16_t bridge_net_host(uint16_t port) noexcept {
        (void)port;
        return 0;
    }
    virtual uint16_t bridge_net_host_ws(uint16_t port) noexcept {
        (void)port;
        return 0;
    }
    virtual bool bridge_net_join(std::string_view url) noexcept {
        (void)url;
        return false;
    }
    virtual void bridge_net_disconnect() noexcept {}
    virtual bool bridge_net_send_input(float move_x, float move_z) noexcept {
        (void)move_x; (void)move_z;
        return false;
    }
    virtual bool bridge_net_connected() noexcept { return false; }
    virtual uint64_t bridge_net_local_id() noexcept { return 0; }
    virtual uint32_t bridge_net_players(std::span<NetPlayerPacket> out) noexcept {
        (void)out;
        return 0;
    }
};

struct LuauSandboxConfig {
    size_t global_memory_limit_bytes{256ULL * 1024ULL * 1024ULL}; // 256 MB hard limit
    double default_cpu_deadline_ms{4.0};
    uint32_t interrupt_sample_interval{1024};
    bool allow_loadstring{false};
    bool strict_vfs_require{true};
    bool require_signed_bytecode{false};
    Hash256 bytecode_hmac_key{};
    size_t max_string_rep_bytes{4ULL * 1024ULL * 1024ULL};
    int max_table_sort_len{262144};
};

struct LuauAllocStats {
    size_t live_bytes{0};
    size_t peak_bytes{0};
    size_t frame_alloc_bytes{0};
    size_t frame_alloc_count{0};
    size_t global_limit_bytes{0};
};

struct LuauWatchdogState {
    uint64_t interrupt_ticks{0};
    uint32_t sample_interval{1024};
    std::chrono::steady_clock::time_point deadline{};
    bool deadline_active{false};
    bool sticky_cpu_tripped{false};
    bool sticky_mem_tripped{false};
    uint8_t active_memcat{0};
    std::array<size_t, 256> memcat_limits{}; // 0 = unlimited (bounded by global cap)
    std::array<size_t, 256> memcat_peaks{};
};

enum class DebugPauseReason : uint8_t {
    None = 0,
    Breakpoint = 1,
    Step = 2,
    Pause = 3,
};

struct DebugBreakpoint {
    uint32_t id{0};
    std::string chunk;
    uint32_t line{0};
    bool enabled{true};
};

struct DebugStackFrame {
    std::string chunk;
    uint32_t line{0};
    std::string function;
};

struct DebugVariable {
    std::string name;
    std::string value;
};

struct DebugPauseState {
    bool paused{false};
    DebugPauseReason reason{DebugPauseReason::None};
    uint32_t breakpoint_id{0};
    std::string chunk;
    uint32_t line{0};
    int32_t stack_depth{0};
    std::vector<DebugStackFrame> stack;
    std::vector<DebugVariable> locals;
};

struct ScriptProfileSnapshot {
    double total_ms{0.0};
    std::vector<core::FlameNode> roots;
    std::vector<core::ScriptTimeStat> scripts;
};

// Luau VM Host Context with:
// - Custom lua_Alloc (global cap + per-frame GC allocation telemetry)
// - Sticky interrupt watchdog (prevents `while true do pcall(busy) end` bypass)
// - Per-memcat quota enforcement inside interrupt
// - Sandboxed global env + VFS-only require + hot reload
// - Segmented deferred ECS command execution
// - Luau debug-hook single-step breakpoints/stepping + per-script flame graph profiling
class LuauVm {
public:
    explicit LuauVm(EcsWorld& world, Vfs& vfs, LuauSandboxConfig config = {}) noexcept;
    ~LuauVm() noexcept;

    LuauVm(const LuauVm&) = delete;
    LuauVm& operator=(const LuauVm&) = delete;

    VoidResult initialize() noexcept;

    // Compile Luau source to bytecode (available when MOONLITE_ENABLE_LUAU_COMPILER=1)
    static Result<std::vector<std::byte>> compile_source(std::string_view source, int opt_level = 1) noexcept;

    // Run bytecode or source in a sandboxed thread with memcat & CPU deadline
    VoidResult exec_bytecode(std::span<const std::byte> bytecode,
                             std::string_view chunk_name,
                             uint8_t memcat = 0,
                             double deadline_ms = -1.0) noexcept;

    VoidResult exec_source(std::string_view source,
                           std::string_view chunk_name,
                           uint8_t memcat = 0,
                           double deadline_ms = -1.0) noexcept;

    // Call global or loaded module function with command-queue segment atomicity & deadline
    VoidResult call_module_function(std::string_view module_name,
                                    std::string_view fn_name,
                                    double arg_dt = 0.0,
                                    uint8_t memcat = 0,
                                    double deadline_ms = -1.0) noexcept;

    // Hot reload module from VFS (invalidates require cache, preserves @persistent table)
    VoidResult hot_reload_module(std::string_view module_name, uint8_t memcat = 0) noexcept;

    // Advances the moonlite.task/wait coroutine scheduler installed by the embedded prelude
    VoidResult step_scheduler(double dt, uint8_t memcat = 0, double deadline_ms = -1.0) noexcept;

    // Calls module.fn(entity, dt) for entities carrying a ScriptComponent
    VoidResult call_entity_script(std::string_view module_name, std::string_view fn_name,
                                  EntityId entity, double dt,
                                  uint8_t memcat = 0, double deadline_ms = -1.0) noexcept;

    // Memcat quota configuration (must be < global_memory_limit_bytes for Mod isolation)
    void set_memcat_limit(uint8_t cat, size_t max_bytes) noexcept;
    size_t memcat_bytes(uint8_t cat) const noexcept;

    // Frame telemetry
    void reset_frame_alloc_stats() noexcept;
    const LuauAllocStats& alloc_stats() const noexcept { return alloc_stats_; }
    const LuauWatchdogState& watchdog_state() const noexcept { return watchdog_; }

    // Capability object injection (ecs_luau_binding.md §3.3)
    void grant_capability(std::string_view name, bool enabled) noexcept;
    bool has_capability(std::string_view name) const noexcept;

    // ---- M4 Luau debug hook: breakpoints, stepping, DAP state ----
    void set_debugger_enabled(bool enabled) noexcept;
    bool debugger_enabled() const noexcept { return debugger_enabled_; }
    void set_debug_hook_callback(std::function<void(const DebugPauseState&)> cb) noexcept {
        debug_callback_ = std::move(cb);
    }
    uint32_t add_breakpoint(std::string_view chunk, uint32_t line) noexcept;
    std::vector<uint32_t> set_breakpoints(std::string_view chunk,
                                          std::span<const uint32_t> lines) noexcept;
    void remove_breakpoint(uint32_t id) noexcept;
    void clear_breakpoints() noexcept { breakpoints_.clear(); }
    const std::vector<DebugBreakpoint>& breakpoints() const noexcept { return breakpoints_; }

    bool debug_paused() const noexcept { return debug_paused_; }
    const DebugPauseState& debug_state() const noexcept { return debug_state_; }
    VoidResult debug_continue(double deadline_ms = -1.0) noexcept;
    VoidResult debug_step_in(double deadline_ms = -1.0) noexcept;
    VoidResult debug_step_over(double deadline_ms = -1.0) noexcept;
    VoidResult debug_step_out(double deadline_ms = -1.0) noexcept;
    void debug_request_pause() noexcept { debug_pause_requested_ = true; }
    void debug_abort() noexcept;

    // ---- M4 per-script flame-graph profiler (sampled by the debug hook) ----
    void set_profiling_enabled(bool enabled) noexcept;
    bool profiling_enabled() const noexcept { return profiling_enabled_; }
    void reset_script_profile() noexcept;
    void reset_script_profile_frame() noexcept { reset_script_profile(); }
    ScriptProfileSnapshot script_profile_snapshot() const noexcept;
    std::vector<core::FlameNode> script_flame_graph() const noexcept;

    // Push resource handle userdata onto Lua stack (for tests/subsystems)
    int push_resource_handle(lua_State* thread, ResourceHandleTarget* pool, uint32_t resource_id, UserdataTag tag) noexcept;

    // Register custom resource pool & engine bridge for handle/subsystem APIs
    void set_mesh_pool(ResourceHandleTarget* pool) noexcept { mesh_pool_ = pool; }
    void set_audio_pool(ResourceHandleTarget* pool) noexcept { audio_pool_ = pool; }
    void set_engine_bridge(IScriptEngineBridge* bridge) noexcept { bridge_ = bridge; }
    IScriptEngineBridge* engine_bridge() const noexcept { return bridge_; }

    // Cryptographic signed bytecode helpers (BLAKE3-256 keyed MAC envelope "MLSG")
    static std::vector<std::byte> sign_bytecode(const Hash256& key, std::span<const std::byte> bytecode) noexcept;
    static Result<std::span<const std::byte>> verify_signed_bytecode(const Hash256& key,
                                                                     std::span<const std::byte> packet) noexcept;

    EcsWorld& world() noexcept { return world_; }
    Vfs& vfs() noexcept { return vfs_; }
    lua_State* raw_state() noexcept { return L_; }
    const LuauSandboxConfig& config() const noexcept { return config_; }

    // Generate --!strict .d.luau declaration file for luau-lsp from API registry
    static std::string generate_d_luau() noexcept;

    // Public for static interrupt/alloc callbacks
    LuauAllocStats& mutable_alloc_stats() noexcept { return alloc_stats_; }
    LuauWatchdogState& mutable_watchdog() noexcept { return watchdog_; }
    ResourceHandleTarget* mesh_pool() const noexcept { return mesh_pool_; }
    ResourceHandleTarget* audio_pool() const noexcept { return audio_pool_; }

private:
    friend void on_luau_debugstep(lua_State* L, lua_Debug* ar) noexcept;
    struct DebugProfileNode {
        std::string name;
        double self_ms{0.0};
        uint32_t calls{0};
        std::vector<uint32_t> children;
    };
    enum class DebugStepMode : uint8_t {
        Continue = 0,
        StepIn = 1,
        StepOver = 2,
        StepOut = 3,
    };

    void begin_budget(uint8_t memcat, double deadline_ms) noexcept;
    void end_budget() noexcept;
    VoidResult run_protected_thread(lua_State* thread, int nargs, uint8_t memcat, double deadline_ms) noexcept;
    void refresh_capability_objects() noexcept;
    bool needs_vm_hook() const noexcept { return debugger_enabled_ || profiling_enabled_; }
    void store_paused_thread(lua_State* thread) noexcept;
    VoidResult resume_debug_run(double deadline_ms) noexcept;
    VoidResult request_debug_step(DebugStepMode mode, double deadline_ms) noexcept;
    void capture_debug_pause(lua_State* thread, int depth, const std::string& chunk,
                             uint32_t line, DebugPauseReason reason, uint32_t bp_id) noexcept;
    void update_debug_profile(const std::string& chunk, int depth) noexcept;

    EcsWorld& world_;
    Vfs& vfs_;
    LuauSandboxConfig config_;
    lua_State* L_{nullptr};
    LuauAllocStats alloc_stats_{};
    LuauWatchdogState watchdog_{};
    std::unordered_map<std::string, bool> capabilities_;
    ResourceHandleTarget* mesh_pool_{nullptr};
    ResourceHandleTarget* audio_pool_{nullptr};
    IScriptEngineBridge* bridge_{nullptr};

    bool debugger_enabled_{false};
    bool profiling_enabled_{false};
    bool debug_paused_{false};
    DebugPauseState debug_state_{};
    std::vector<DebugBreakpoint> breakpoints_;
    uint32_t next_breakpoint_id_{1};
    lua_State* debug_root_thread_{nullptr};
    lua_State* paused_thread_{nullptr};
    uint8_t debug_memcat_{0};
    double debug_deadline_ms_{-1.0};
    DebugStepMode debug_step_mode_{DebugStepMode::Continue};
    int32_t debug_step_depth_{0};
    std::string debug_step_chunk_;
    uint32_t debug_step_line_{0};
    bool resume_skip_active_{false};
    std::string resume_skip_chunk_;
    uint32_t resume_skip_line_{0};
    int32_t resume_skip_depth_{0};
    bool debug_pause_requested_{false};
    std::function<void(const DebugPauseState&)> debug_callback_{};

    std::chrono::steady_clock::time_point profile_last_tick_{};
    std::vector<DebugProfileNode> profile_nodes_;
    std::vector<uint32_t> profile_stack_;
    std::vector<uint32_t> profile_roots_;
    int32_t profile_base_depth_{-1};
    int32_t profile_last_depth_{0};
};

// Luau module embedded into the runtime as source + precompiled bytecode (see forge embed-luau)
struct EmbeddedLuauModule {
    std::string_view source;
    std::span<const std::byte> bytecode;
};

// Coroutine scheduler prelude providing moonlite.task / wait / cancel_task / task_count
EmbeddedLuauModule scheduler_prelude() noexcept;

// Isolated UGC / Mod VM pool: each mod runs in its own lua_State without platform capabilities
struct ModLimits {
    size_t memory_cap_bytes{8ULL * 1024ULL * 1024ULL};
    double cpu_deadline_ms{2.0};
};

enum class ModStatus : uint8_t {
    Unloaded = 0,
    Loaded,
    FusedMemory,
    FusedCpu,
    RuntimeError,
    SignatureRejected,
};

struct ModTickResult {
    ModStatus status{ModStatus::Unloaded};
    bool executed{false};
    ErrorCode error_code{ErrorCode::Ok};
    size_t memory_live_bytes{0};
};

class ModVmPool {
public:
    explicit ModVmPool(EcsWorld& world, Vfs& vfs, LuauSandboxConfig base_config = {}) noexcept
        : world_(world), vfs_(vfs), base_config_(base_config) {}

    Result<LuauVm*> get_or_create_mod(std::string_view mod_id,
                                      size_t memory_cap_bytes = 16ULL * 1024ULL * 1024ULL,
                                      IScriptEngineBridge* bridge = nullptr) noexcept;
    LuauVm* find_mod(std::string_view mod_id) noexcept;
    void unload_mod(std::string_view mod_id) noexcept;
    size_t active_mod_count() const noexcept;

    // ---- M5 UGC sandbox: signed MLSG mods + memory/CPU circuit breaker ----
    Result<uint32_t> load_signed_mod(std::string_view mod_id,
                                     std::span<const std::byte> signed_packet,
                                     const ModLimits& limits = {},
                                     const Hash256& signing_key = {}) noexcept;
    ModTickResult tick_mod(std::string_view mod_id, double dt = 0.0,
                           double budget_ms = -1.0) noexcept;
    ModStatus mod_status(std::string_view mod_id) const noexcept;
    bool fuse_mod(std::string_view mod_id, ModStatus reason) noexcept;
    // Advances every loaded mod by dt; fuses any mod that exceeds its memory/CPU budget.
    size_t tick_all_mods(double dt = 0.0, double budget_ms = -1.0) noexcept;
    size_t loaded_mod_count() const noexcept { return active_mod_count(); }

private:
    struct ModEntry {
        std::unique_ptr<LuauVm> vm;
        ModStatus status{ModStatus::Unloaded};
        ModLimits limits{};
        std::string signed_path;
    };

    EcsWorld& world_;
    Vfs& vfs_;
    LuauSandboxConfig base_config_;
    std::unordered_map<std::string, ModEntry> mods_;
};

} // namespace moonlite::script
