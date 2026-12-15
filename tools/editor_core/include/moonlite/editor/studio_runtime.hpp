#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/profiler.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/editor/asset_resolver.hpp"
#include "moonlite/editor/debug_session_controller.hpp"
#include "moonlite/editor/editor_command_bus.hpp"
#include "moonlite/editor/editor_session.hpp"
#include "moonlite/editor/studio_snapshot.hpp"
#include "moonlite/physics/physics_world.hpp"
#include "moonlite/platform/platform_host.hpp"
#include "moonlite/render/forward_plus.hpp"
#include "moonlite/rhi/render_graph.hpp"
#include "moonlite/rhi/rhi_device.hpp"
#include "moonlite/runtime/scene_manager.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::editor {

struct StudioRuntimeConfig {
    uint32_t width{1280};
    uint32_t height{720};
    bool enable_jolt{true};
    bool enable_scripting{true};
    bool enable_profiler{true};
    script::LuauSandboxConfig script_config{};
};

// Worker-side composition root for the portable editor core. It deliberately does not
// depend on WebPlatformHost / DOM input / AudioEngine WebAudio: input arrives through a
// Worker-safe PlatformHost (or direct push_input), and rendering runs on the OffscreenCanvas
// surface exposed by the host.
class StudioRuntime {
public:
    explicit StudioRuntime(StudioRuntimeConfig cfg = {}) noexcept;
    ~StudioRuntime() noexcept;

    StudioRuntime(const StudioRuntime&) = delete;
    StudioRuntime& operator=(const StudioRuntime&) = delete;

    VoidResult initialize(platform::PlatformHost& host) noexcept;
    // Returns 1 when a frame was processed, 0 while async GPU initialization is pending.
    int tick(double dt_seconds) noexcept;
    void resize(uint32_t width, uint32_t height) noexcept;
    void shutdown() noexcept;

    bool initialized() const noexcept { return initialized_; }
    bool renderer_ready() const noexcept { return renderer_ready_; }
    uint64_t frame_count() const noexcept { return frames_; }
    const std::string& adapter_name() const noexcept { return rhi_.capabilities().adapter_name; }

    // Snapshot export for the Renderer SAB ring (20-30 Hz)
    StudioSnapshot build_snapshot() noexcept;
    bool publish_snapshot(std::span<uint8_t> ring_buffer) noexcept;

    // Async VFS host bridge (Worker -> Renderer/OPFS)
    bool poll_vfs_request(std::string& out_path) noexcept;
    void request_vfs_file(std::string_view path) noexcept;
    void process_pending_assets() noexcept;

    // Editing / scene lifecycle
    bool open_scene(std::span<const std::byte> data) noexcept;
    Result<std::vector<std::byte>> save_scene(std::string_view name = "Scene") const noexcept;
    bool play_control(uint32_t op) noexcept; // 0=Eject,1=Play,2=Pause,3=Step
    bool is_playing() const noexcept { return editor_ && editor_->is_playing(); }
    bool is_paused() const noexcept { return paused_; }

    // Subsystem accessors
    EcsWorld& world() noexcept { return world_; }
    Vfs& vfs() noexcept { return vfs_; }
    TaskGraph& tasks() noexcept { return tasks_; }
    rhi::RhiDevice& rhi() noexcept { return rhi_; }
    render::ForwardPlusRenderer& renderer() noexcept { return renderer_; }
    physics::PhysicsWorld& physics() noexcept { return physics_; }
    script::LuauVm& luau() noexcept { return *luau_; }
    EditorSession& editor() noexcept { return *editor_; }
    const EditorSession& editor() const noexcept { return *editor_; }
    EditorCommandBus& commands() noexcept { return *commands_; }
    const EditorCommandBus& commands() const noexcept { return *commands_; }
    AssetResolver& assets() noexcept { return assets_; }
    const AssetResolver& assets() const noexcept { return assets_; }
    MaterialRegistry& materials() noexcept { return materials_; }
    const MaterialRegistry& materials() const noexcept { return materials_; }
    DebugSessionController* debug_session() noexcept { return debug_.get(); }
    const DebugSessionController* debug_session() const noexcept { return debug_.get(); }
    DebugSessionController& debug() noexcept { return *debug_; }
    SceneManager& scenes() noexcept { return scenes_; }
    render::CameraState& camera() noexcept { return camera_; }
    const render::CameraState& camera() const noexcept { return camera_; }
    core::FrameProfiler& profiler() noexcept { return profiler_; }

private:
    void ensure_renderer() noexcept;
    void update_camera(const platform::InputSnapshot& input, float dt) noexcept;
    void collect_lights() noexcept;
    void tick_scripts(double dt) noexcept;
    void reset_luau() noexcept;
    void rebuild_physics_from_world() noexcept;
    void start_play_scripts() noexcept;
    bool handle_external_command(CommandType type, const EditorCommand& cmd) noexcept;
    struct PendingAssetRequest {
        std::string path;
        std::string guid;
        AssetType type{AssetType::Mesh};
    };

    Result<uint32_t> load_mesh_asset(std::string_view path) noexcept;
    Result<uint32_t> load_material_asset(std::string_view path) noexcept;
    Result<uint32_t> load_texture_asset(std::string_view path) noexcept;
    void track_pending_asset(std::string_view path, std::string_view guid, AssetType type) noexcept;
    void apply_resolved_asset(const PendingAssetRequest& request, uint32_t runtime_id) noexcept;
    void resolve_scene_assets(SceneDocument& doc) noexcept;

    StudioRuntimeConfig cfg_;
    TaskGraph tasks_;
    Vfs vfs_;
    EcsWorld world_;
    TransformSystem transforms_;
    std::unique_ptr<script::LuauVm> luau_;
    std::unique_ptr<EditorSession> editor_;
    std::unique_ptr<EditorCommandBus> commands_;
    std::unique_ptr<DebugSessionController> debug_;
    AssetResolver assets_;

    rhi::RhiDevice rhi_;
    rhi::RenderGraph render_graph_;
    render::ForwardPlusRenderer renderer_;
    MaterialRegistry materials_;
    physics::PhysicsWorld physics_;
    core::FrameProfiler profiler_;
    SceneManager scenes_;

    platform::PlatformHost* host_{nullptr};
    render::CameraState camera_{};
    float camera_yaw_{0.0f};
    float camera_pitch_{-0.32f};
    std::vector<render::PointLight> render_lights_;
    std::vector<PendingAssetRequest> pending_assets_;

    uint32_t width_{1280};
    uint32_t height_{720};
    bool use_surface_{false};
    bool initialized_{false};
    bool renderer_ready_{false};
    bool paused_{false};
    bool step_once_{false};
    uint64_t frames_{0};
    double elapsed_{0.0};
    double last_dt_{1.0 / 60.0};
};

} // namespace moonlite::editor
