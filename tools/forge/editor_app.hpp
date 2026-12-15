#pragma once

#include "scene_editor.hpp"

#include "moonlite/core/error.hpp"
#include "moonlite/platform/platform_host.hpp"
#include "moonlite/runtime/engine.hpp"
#include "moonlite/ui/profiler_panel.hpp"
#include "moonlite/ui/ui_context.hpp"

#include <memory>
#include <string>

namespace moonlite::forge {

struct EditorOptions {
    std::string project_dir;
    std::string scene_path{"scenes/main.scene"};
    bool use_sdl{false};
    bool enable_webgpu{true};
    uint32_t width{1280};
    uint32_t height{720};
    int max_frames{0}; // 0 => run until quit
};

// Playable Forge visual editor shell: loads a project scene through MoonLiteEngine,
// provides hierarchy + viewport picking/gizmo + live material/light inspector,
// Play-in-Editor rollback, scene save, and the built-in runtime profiler panel.
class EditorApp {
public:
    EditorApp() noexcept;
    ~EditorApp() noexcept;

    EditorApp(const EditorApp&) = delete;
    EditorApp& operator=(const EditorApp&) = delete;

    VoidResult initialize(EditorOptions opts) noexcept;
    bool poll_events() noexcept;
    void frame(double dt_seconds) noexcept;

    bool save_scene() noexcept;
    bool save_scene_to(std::string_view path) noexcept;

    void set_profiler_visible(bool visible) noexcept { profiler_state_.visible = visible; }
    bool profiler_visible() const noexcept { return profiler_state_.visible; }
    const std::string& scene_path() const noexcept { return opts_.scene_path; }
    const EditorOptions& options() const noexcept { return opts_; }

    EditorSession& editor() noexcept { return *editor_; }
    const EditorSession& editor() const noexcept { return *editor_; }
    MoonLiteEngine& engine() noexcept { return *engine_; }
    const MoonLiteEngine& engine() const noexcept { return *engine_; }
    platform::PlatformHost& host() noexcept { return *host_; }
    ui::UiContext& ui() noexcept { return ui_; }

    size_t frames_rendered() const noexcept { return frames_rendered_; }
    bool gizmo_dragging() const noexcept { return dragging_gizmo_; }

private:
    void draw_ui(const platform::InputSnapshot& input) noexcept;
    void handle_viewport_input(const platform::InputSnapshot& input) noexcept;
    bool pick_gizmo_axis(const platform::InputSnapshot& input, GizmoAxis& out_axis) const noexcept;
    void frame_camera_on_scene() noexcept;

    EditorOptions opts_;
    std::unique_ptr<platform::PlatformHost> host_;
    std::unique_ptr<MoonLiteEngine> engine_;
    std::unique_ptr<EditorSession> editor_;
    ui::UiContext ui_{};
    ui::ProfilerPanel profiler_panel_{};
    ui::ProfilerPanelState profiler_state_{};
    float hierarchy_scroll_{0.0f};
    uint32_t prev_buttons_{0};
    bool dragging_gizmo_{false};
    size_t frames_rendered_{0};
    bool scene_loaded_{false};
};

} // namespace moonlite::forge
