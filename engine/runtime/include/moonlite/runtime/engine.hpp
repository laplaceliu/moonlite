#pragma once

#include "moonlite/anim/animation.hpp"
#include "moonlite/audio/audio_engine.hpp"
#include "moonlite/audio/audio_output.hpp"
#include "moonlite/core/error.hpp"
#include "moonlite/core/event_bus.hpp"
#include "moonlite/core/job_system.hpp"
#include "moonlite/core/main_loop.hpp"
#include "moonlite/core/memory.hpp"
#include "moonlite/core/profiler.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/localization/localization.hpp"
#include "moonlite/navmesh/navmesh.hpp"
#include "moonlite/net/net.hpp"
#include "moonlite/physics/physics_world.hpp"
#include "moonlite/platform/input_actions.hpp"
#include "moonlite/platform/platform_host.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/render_graph.hpp"
#include "moonlite/rhi/rhi_device.hpp"
#include "moonlite/runtime/asset_manager.hpp"
#include "moonlite/runtime/scene_manager.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace moonlite {

enum class SystemPhase : uint8_t {
    PreUpdate = 0,
    PostUpdate = 1,
    PostPhysics = 2,
    PreRender = 3,
};

// Asset kinds a live `forge watch` session can hot-reload into a running engine.
enum class AssetKind : uint8_t {
    Script = 0,   // .luau / .luauc module
    Scene = 1,    // .scene (MLSC v1/v2)
    Material = 2, // .mat (MMAT)
    Shader = 3,   // .slang compiled to WGSL by the watch server
};

struct EngineVersion {
    static constexpr uint16_t kMajor = 0;
    static constexpr uint16_t kMinor = 1;
    static constexpr uint16_t kPatch = 0;
    static constexpr uint32_t kApiVersion = 1;
    static constexpr uint32_t kMinBytecodeVersion = 3;
    static constexpr uint32_t kMaxBytecodeVersion = 10;
};

struct EngineConfig {
    MainLoopConfig loop_config{};
    script::LuauSandboxConfig script_config{};
    rhi::AdapterCapabilities adapter_caps{};
    rhi::BackendPreference backend_preference{rhi::BackendPreference::Auto};
    bool single_threaded{false};
    bool enable_webgpu{true};
    bool render_to_surface{false};
    bool enable_native_audio{true};
    bool enable_profiler{true};
    bool enable_script_profiling{false};
    // Generic key/value flags exposed to scripts through moonlite.dev_flag(name)
    std::vector<std::pair<std::string, std::string>> dev_flags{};
    // Optional project-bundled TTF/OTF path (VFS-relative) used for CJK-capable UI text.
    std::string ui_font_vfs_path{};
    // Active locale at startup (BCP-47 style, e.g. "en-US" / "zh-CN").
    // A dev flag named "locale" or "lang" overrides this in the engine constructor.
    std::string default_locale{"en-US"};
};

// MoonLite Engine Runtime Facade.
// Enforces deterministic initialization & destruction order (LuauVm closes BEFORE ECS/RHI/Audio).
class MoonLiteEngine {
public:
    using PhaseCallback = std::function<void(SystemPhase, double)>;

    explicit MoonLiteEngine(platform::PlatformHost& host, EngineConfig cfg = {}) noexcept;
    ~MoonLiteEngine() noexcept;

    MoonLiteEngine(const MoonLiteEngine&) = delete;
    MoonLiteEngine& operator=(const MoonLiteEngine&) = delete;

    VoidResult initialize() noexcept;
    VoidResult boot_gpak(GpakPackage pkg) noexcept;
    // Boots a loose project directory (host root) and drives <entry_module>.on_init / on_update
    // exactly like a packed .gpak bundle. Used by the generic app runner and by tests.
    VoidResult boot_project_dir(std::string_view project_dir, std::string_view entry_module) noexcept;
    FrameTiming tick(double dt_seconds) noexcept;

    VoidResult hot_reload_script(std::string_view module_name, std::vector<std::byte> new_data) noexcept;
    // Applies one hot-reloaded asset of any kind (script / scene / material / shader).
    VoidResult hot_reload_asset(AssetKind kind, std::string_view path,
                                std::span<const std::byte> payload) noexcept;
    VoidResult simulate_device_lost() noexcept;
    void set_phase_callback(PhaseCallback cb) noexcept { phase_cb_ = std::move(cb); }

    MemorySubsystem& memory() noexcept { return memory_; }
    JobSystem& jobs() noexcept { return jobs_; }
    TaskGraph& task_graph() noexcept { return task_graph_; }
    EventBus& event_bus() noexcept { return event_bus_; }
    platform::InputActionMap& input_actions() noexcept { return input_actions_; }
    Vfs& vfs() noexcept { return vfs_; }
    AssetManager& assets() noexcept { return assets_; }
    SceneManager& scenes() noexcept { return scenes_; }
    EcsWorld& world() noexcept { return world_; }
    TransformSystem& transforms() noexcept { return transforms_; }
    rhi::RhiDevice& rhi() noexcept { return rhi_; }
    rhi::RenderGraph& render_graph() noexcept { return render_graph_; }
    render::ForwardPlusRenderer& renderer() noexcept { return renderer_; }
    physics::PhysicsWorld& physics() noexcept { return physics_; }
    audio::AudioEngine& audio() noexcept { return audio_; }
    script::LuauVm& luau() noexcept { return *luau_; }
    localization::Localization& localization() noexcept { return localization_; }
    const localization::Localization& localization() const noexcept { return localization_; }
    core::FrameProfiler& profiler() noexcept { return profiler_; }
    const core::FrameProfiler& profiler() const noexcept { return profiler_; }
    void set_profiler_enabled(bool enabled) noexcept {
        profiler_.set_enabled(enabled);
        config_.enable_profiler = enabled;
    }
    void set_script_profiling(bool enabled) noexcept {
        config_.enable_script_profiling = enabled;
        if (luau_) luau_->set_profiling_enabled(enabled);
    }

    const render::CameraState& camera() const noexcept { return camera_; }
    void set_camera(const render::CameraState& cam) noexcept { camera_ = cam; }

    void submit_point_light(const render::PointLight& light) noexcept { frame_lights_.push_back(light); }
    void clear_point_lights() noexcept { frame_lights_.clear(); }

    SceneSpawnContext scene_context() noexcept;
    anim::AnimatorRegistry& animators() noexcept { return animators_; }
    MaterialRegistry& materials() noexcept { return *materials_; }
    double elapsed_time() const noexcept { return elapsed_time_; }

    // ---- M3 UI font / CJK glyph fallback ----
    bool load_ui_font_ttf(std::span<const std::byte> ttf_bytes, float pixel_height = 16.0f) noexcept;
    bool load_ui_font_system(float pixel_height = 16.0f) noexcept;
    bool load_ui_font_from_vfs(std::string_view vfs_path, float pixel_height = 16.0f) noexcept;
    // Pixel width of `text` (widest line) using the active UI font; 0 when no font is loaded.
    float measure_ui_text(std::string_view text, float scale = 1.0f) noexcept;

    // ---- M4 NavMesh runtime integration ----
    bool build_navmesh_from_grid(uint32_t width, uint32_t depth, float cell_size,
                                 std::span<const uint8_t> blocked, float origin_x = 0.0f,
                                 float origin_z = 0.0f) noexcept;
    void clear_navmesh() noexcept;
    bool has_navmesh() const noexcept { return navmesh_valid_; }
    const navmesh::NavMesh& navmesh() const noexcept { return navmesh_; }
    bool navmesh_find_path(const Vec3& start, const Vec3& end, navmesh::NavPath& out) const noexcept;
    bool navmesh_walkable(const Vec3& world) const noexcept;

    // ---- M5 signed UGC / Mod runtime lifecycle ----
    script::ModVmPool& mods() noexcept { return *mod_pool_; }
    Result<uint32_t> load_signed_mod(std::string_view mod_id, std::span<const std::byte> signed_packet,
                                     const script::ModLimits& limits,
                                     const Hash256& signing_key) noexcept;
    void unload_mod(std::string_view mod_id) noexcept;
    script::ModStatus mod_status(std::string_view mod_id) const noexcept;

    // ---- M5 multiplayer runtime lifecycle ----
    // Binds a UDP/WebTransport-authored server on `port` (0 = ephemeral) and returns the bound port.
    uint16_t net_host(uint16_t port) noexcept;
    uint16_t net_host_ws(uint16_t port) noexcept;
    bool net_join(std::string_view url) noexcept;
    void net_disconnect() noexcept;
    bool net_send_input(float move_x, float move_z) noexcept;
    bool net_connected() const noexcept;
    uint64_t net_local_id() const noexcept;
    uint16_t net_bound_port() const noexcept { return net_bound_port_; }
    size_t net_poll_players(std::span<script::NetPlayerPacket> out) noexcept;

    // Replaces the default HDR overlay (which steps the GPU particle system). C++ hosts that drive
    // the swarm / bullet systems themselves install their own overlay through this setter.
    void set_hdr_overlay_callback(render::ForwardPlusRenderer::HdrOverlayCallback cb) noexcept {
        user_hdr_overlay_cb_ = std::move(cb);
    }

    // Instantiates a scene with full subsystem context and dispatches ScriptComponent on_spawn hooks
    std::vector<EntityId> instantiate_scene(const SceneAsset& scene, bool switch_scene) noexcept;
    bool load_scene_from_vfs(std::string_view vfs_path, bool switch_scene) noexcept;
    void set_time_scale(float scale) noexcept { time_scale_ = scale > 0.0f ? scale : 0.0f; }
    float time_scale() const noexcept { return time_scale_; }

private:
    struct ScriptBridge;
    struct ScriptEntityRef {
        EntityId id{EntityId::null()};
        char module[48]{};
    };

    void dispatch_script_spawns(std::span<const EntityId> spawned) noexcept;
    void update_script_components(double dt) noexcept;
    void update_animators(float dt) noexcept;

    platform::PlatformHost& host_;
    EngineConfig config_;
    localization::Localization localization_;

    // Subsystem destruction order: reverse of declaration!
    // LuauVm is declared LAST (or held via unique_ptr destroyed first in ~MoonLiteEngine).
    MemorySubsystem memory_;
    JobSystem jobs_;
    TaskGraph task_graph_;
    EventBus event_bus_;
    platform::InputActionMap input_actions_;
    FixedStepLoop loop_;
    Vfs vfs_;
    AssetManager assets_;
    SceneManager scenes_;
    EcsWorld world_;
    TransformSystem transforms_;
    rhi::RhiDevice rhi_;
    rhi::RenderGraph render_graph_;
    render::ForwardPlusRenderer renderer_;
    physics::PhysicsWorld physics_;
    core::FrameProfiler profiler_;
    uint64_t profiler_frame_index_{0};
    audio::AudioEngine audio_;
    audio::NativeAudioOutput native_audio_;

    anim::AnimatorRegistry animators_;
    std::unique_ptr<MaterialRegistry> materials_;
    render::SceneFxState script_fx_{};
    bool script_fx_active_{false};
    render::ParticleShockwave script_shockwave_{};
    std::unordered_map<std::string, uint32_t> sound_clip_ids_;
    std::unordered_map<std::string, std::string> dev_flags_;
    std::vector<render::PointLight> render_lights_;
    std::vector<Mat4> skin_scratch_;
    std::vector<ScriptEntityRef> script_entity_scratch_;
    render::ForwardPlusRenderer::HdrOverlayCallback user_hdr_overlay_cb_{};
    double last_tick_dt_{1.0 / 60.0};
    double elapsed_time_{0.0};

    std::unique_ptr<ScriptBridge> script_bridge_;
    std::unique_ptr<script::LuauVm> luau_;
    std::unique_ptr<script::ModVmPool> mod_pool_;
    navmesh::NavMesh navmesh_{};
    bool navmesh_valid_{false};
    std::unique_ptr<net::NetTransport> net_transport_;
    std::unique_ptr<net::NetServer> net_server_;
    std::unique_ptr<net::NetClient> net_client_;
    uint16_t net_bound_port_{0};
    float net_tick_dt_{1.0f / 60.0f};

    PhaseCallback phase_cb_{};
    std::string entry_module_{};
    bool has_entry_module_{false};
    render::CameraState camera_{};
    std::vector<render::PointLight> frame_lights_;
    std::vector<physics::CollisionEvent> pending_script_collisions_;
    float time_scale_{1.0f};
};

} // namespace moonlite
