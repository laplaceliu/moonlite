#include "moonlite/ui/profiler_panel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace moonlite::ui {

void ProfilerPanel::draw(UiContext& ui, const core::FrameProfiler& profiler,
                         const ProfilerPanelState& state) noexcept {
    if (!state.visible) return;

    const core::FrameProfile& frame = profiler.last_frame();
    ui.begin_panel("Profiler (F3)", UiAnchor::TopRight, state.offset_x, state.offset_y,
                   state.width, state.height);

    char line[160]{};
    const double fps = profiler.average_fps();
    std::snprintf(line, sizeof(line), "FPS %.1f  Frame %.2f ms  CPU %.2f ms",
                  fps, frame.dt_ms, frame.cpu_ms);
    ui.label(line);

    std::snprintf(line, sizeof(line), "Avg %.2f ms  P95 %.2f ms  Max %.2f ms",
                  profiler.average_frame_ms(), profiler.p95_frame_ms(), profiler.max_frame_ms());
    ui.label(line);

    const float frame_budget = frame.dt_ms > 0.01 ? static_cast<float>(frame.dt_ms) : 16.67f;
    float cpu_fraction = static_cast<float>(frame.cpu_ms) / frame_budget;
    ui.progress_bar("Frame CPU", std::clamp(cpu_fraction, 0.0f, 1.0f));

    // Top scopes (already aggregated per frame; show up to 5 by cost).
    size_t scope_count = frame.scopes.size();
    if (scope_count > 5) scope_count = 5;
    for (size_t i = 0; i < scope_count; ++i) {
        const auto& scope = frame.scopes[i];
        const float frac = static_cast<float>(scope.ms) / frame_budget;
        std::snprintf(line, sizeof(line), "%s  %.2f ms", scope.name.c_str(), scope.ms);
        ui.progress_bar(line, std::clamp(frac, 0.0f, 1.0f), 0.20f, 0.85f, 0.55f);
    }

    // Script timings / flame graph roots.
    if (!frame.scripts.empty()) {
        std::snprintf(line, sizeof(line), "Scripts (%zu)", frame.scripts.size());
        ui.label(line, 0.65f, 0.90f, 1.0f, 1.0f);
        size_t shown = 0;
        for (const auto& script : frame.scripts) {
            if (shown++ >= 4) break;
            const float frac = static_cast<float>(script.total_ms) / frame_budget;
            std::snprintf(line, sizeof(line), "  %s  %.2f ms  (%u calls)",
                          script.module.c_str(), script.total_ms, script.calls);
            ui.progress_bar(line, std::clamp(frac, 0.0f, 1.0f), 0.95f, 0.65f, 0.25f);
        }
    } else if (!frame.flame_roots.empty()) {
        for (size_t i = 0; i < frame.flame_roots.size() && i < 3; ++i) {
            const auto& root = frame.flame_roots[i];
            std::snprintf(line, sizeof(line), "  %s  %.2f ms", root.name.c_str(), root.total_ms);
            ui.label(line, 0.95f, 0.75f, 0.40f, 1.0f);
        }
    }

    std::snprintf(line, sizeof(line), "Script mem %.1f KB (peak %.1f KB)",
                  static_cast<double>(frame.script_live_bytes) / 1024.0,
                  static_cast<double>(frame.script_peak_bytes) / 1024.0);
    ui.label(line);

    std::snprintf(line, sizeof(line), "Physics %u bodies  Lights %u  Passes %u",
                  frame.physics_bodies, frame.active_lights, frame.executed_passes);
    ui.label(line, 0.72f, 0.86f, 0.96f, 1.0f);

    ui.end_panel();
}

} // namespace moonlite::ui
