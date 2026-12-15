#pragma once

#include "moonlite/core/profiler.hpp"
#include "moonlite/ui/ui_context.hpp"

namespace moonlite::ui {

struct ProfilerPanelState {
    bool visible{true};
    float offset_x{10.0f};
    float offset_y{10.0f};
    float width{340.0f};
    float height{260.0f};
};

// Built-in performance monitor panel rendered through the immediate-mode UI overlay:
// FPS/frame percentiles, per-scope CPU bars, per-script timings and script memory.
class ProfilerPanel {
public:
    void draw(UiContext& ui, const core::FrameProfiler& profiler,
              const ProfilerPanelState& state = {}) noexcept;
};

} // namespace moonlite::ui
