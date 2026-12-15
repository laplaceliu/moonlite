#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::core {

struct ProfileScopeStat {
    std::string name;
    double ms{0.0};
    uint32_t calls{0};
};

struct ScriptTimeStat {
    std::string module;
    double self_ms{0.0};
    double total_ms{0.0};
    uint32_t calls{0};
};

// Flame-graph node used by both the runtime profiler and Luau debug-hook sampler.
// `self_ms` excludes children, `total_ms` includes them; `children` preserves call nesting.
struct FlameNode {
    std::string name;
    double self_ms{0.0};
    double total_ms{0.0};
    uint32_t calls{0};
    std::vector<FlameNode> children;
};

struct FrameProfile {
    uint64_t frame_index{0};
    double dt_ms{0.0};
    double cpu_ms{0.0};
    std::vector<ProfileScopeStat> scopes;
    std::vector<ScriptTimeStat> scripts;
    std::vector<FlameNode> flame_roots;

    size_t script_live_bytes{0};
    size_t script_peak_bytes{0};
    size_t script_frame_alloc_bytes{0};

    uint32_t visible_instances{0};
    uint32_t active_lights{0};
    uint32_t executed_passes{0};
    uint32_t physics_bodies{0};
    uint32_t audio_emitters{0};
    uint32_t ui_widgets{0};
};

// Frame-level CPU profiler with rolling history, percentiles and flame graph output.
class FrameProfiler {
public:
    static constexpr size_t kHistoryCapacity = 120;

    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
    bool enabled() const noexcept { return enabled_; }

    void begin_frame(uint64_t frame_index, double dt_seconds) noexcept;
    void end_frame() noexcept;
    bool in_frame() const noexcept { return in_frame_; }

    void record(std::string_view name, double ms) noexcept;
    void record_script(std::string_view module, double self_ms, double total_ms,
                       uint32_t calls = 1) noexcept;
    void set_script_memory(size_t live_bytes, size_t peak_bytes,
                           size_t frame_alloc_bytes) noexcept;
    void set_render_counters(uint32_t visible, uint32_t lights, uint32_t passes) noexcept;
    void set_physics_bodies(uint32_t count) noexcept;
    void set_audio_emitters(uint32_t count) noexcept;
    void set_ui_widgets(uint32_t count) noexcept;
    void set_flame_roots(std::vector<FlameNode> roots) noexcept { current_.flame_roots = std::move(roots); }

    const FrameProfile& current_frame() const noexcept { return current_; }
    const FrameProfile& last_frame() const noexcept { return last_; }
    const std::vector<FrameProfile>& history() const noexcept { return history_; }

    double average_frame_ms() const noexcept;
    double p95_frame_ms() const noexcept;
    double max_frame_ms() const noexcept;
    double average_fps() const noexcept;

    void clear_history() noexcept;
    void reset() noexcept;

private:
    void finish_current() noexcept;

    bool enabled_{true};
    bool in_frame_{false};
    FrameProfile current_{};
    FrameProfile last_{};
    std::vector<FrameProfile> history_{};
    size_t history_cursor_{0};
    size_t history_count_{0};
    double cpu_accum_ms_{0.0};
};

// RAII scope timer: records elapsed wall time into a FrameProfiler on destruction.
class ScopedProfile {
public:
    ScopedProfile(FrameProfiler* profiler, std::string_view name) noexcept
        : profiler_(profiler), name_(name),
          start_(std::chrono::steady_clock::now()) {}
    ~ScopedProfile() noexcept {
        if (!profiler_) return;
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - start_).count();
        profiler_->record(name_, ms);
    }
    ScopedProfile(const ScopedProfile&) = delete;
    ScopedProfile& operator=(const ScopedProfile&) = delete;

private:
    FrameProfiler* profiler_{nullptr};
    std::string_view name_;
    std::chrono::steady_clock::time_point start_;
};

} // namespace moonlite::core
