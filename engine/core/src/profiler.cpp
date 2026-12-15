#include "moonlite/core/profiler.hpp"

#include <algorithm>
#include <cmath>

namespace moonlite::core {

void FrameProfiler::begin_frame(uint64_t frame_index, double dt_seconds) noexcept {
    current_ = FrameProfile{};
    current_.frame_index = frame_index;
    current_.dt_ms = std::max(0.0, dt_seconds) * 1000.0;
    in_frame_ = true;
    cpu_accum_ms_ = 0.0;
}

void FrameProfiler::end_frame() noexcept {
    if (!in_frame_) return;
    finish_current();
    in_frame_ = false;
}

void FrameProfiler::finish_current() noexcept {
    // Roll wall-clock measurements into summary CPU time if scopes were not fully nested
    // (e.g. callers used `record` directly).
    double recorded = 0.0;
    for (const auto& s : current_.scopes) recorded += s.ms;
    current_.cpu_ms = std::max(recorded, cpu_accum_ms_);
    last_ = current_;
    if (history_.size() < kHistoryCapacity) {
        history_.push_back(current_);
    } else {
        history_[history_cursor_] = current_;
    }
    history_cursor_ = (history_cursor_ + 1) % kHistoryCapacity;
    if (history_count_ < kHistoryCapacity) ++history_count_;
}

void FrameProfiler::record(std::string_view name, double ms) noexcept {
    if (!enabled_ || name.empty()) return;
    if (!in_frame_) return;
    if (!(ms >= 0.0) || !std::isfinite(ms)) ms = 0.0;
    cpu_accum_ms_ += ms;
    for (auto& s : current_.scopes) {
        if (s.name == name) {
            s.ms += ms;
            ++s.calls;
            return;
        }
    }
    current_.scopes.push_back(ProfileScopeStat{std::string(name), ms, 1});
}

void FrameProfiler::record_script(std::string_view module, double self_ms, double total_ms,
                                  uint32_t calls) noexcept {
    if (!enabled_ || module.empty()) return;
    if (!in_frame_) return;
    if (!(self_ms >= 0.0) || !std::isfinite(self_ms)) self_ms = 0.0;
    if (!(total_ms >= 0.0) || !std::isfinite(total_ms)) total_ms = self_ms;
    for (auto& s : current_.scripts) {
        if (s.module == module) {
            s.self_ms += self_ms;
            s.total_ms += total_ms;
            s.calls += calls;
            return;
        }
    }
    current_.scripts.push_back(ScriptTimeStat{std::string(module), self_ms, total_ms, calls});
}

void FrameProfiler::set_script_memory(size_t live_bytes, size_t peak_bytes,
                                      size_t frame_alloc_bytes) noexcept {
    if (!enabled_) return;
    current_.script_live_bytes = live_bytes;
    current_.script_peak_bytes = peak_bytes;
    current_.script_frame_alloc_bytes = frame_alloc_bytes;
}

void FrameProfiler::set_render_counters(uint32_t visible, uint32_t lights, uint32_t passes) noexcept {
    if (!enabled_) return;
    current_.visible_instances = visible;
    current_.active_lights = lights;
    current_.executed_passes = passes;
}

void FrameProfiler::set_physics_bodies(uint32_t count) noexcept {
    if (!enabled_) return;
    current_.physics_bodies = count;
}

void FrameProfiler::set_audio_emitters(uint32_t count) noexcept {
    if (!enabled_) return;
    current_.audio_emitters = count;
}

void FrameProfiler::set_ui_widgets(uint32_t count) noexcept {
    if (!enabled_) return;
    current_.ui_widgets = count;
}

double FrameProfiler::average_frame_ms() const noexcept {
    const size_t n = std::min(history_count_, history_.size());
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) sum += history_[i].dt_ms;
    return sum / static_cast<double>(n);
}

double FrameProfiler::p95_frame_ms() const noexcept {
    const size_t n = std::min(history_count_, history_.size());
    if (n == 0) return 0.0;
    std::vector<double> samples;
    samples.reserve(n);
    for (size_t i = 0; i < n; ++i) samples.push_back(history_[i].dt_ms);
    std::sort(samples.begin(), samples.end());
    const size_t idx = std::min(samples.size() - 1,
                                static_cast<size_t>(std::ceil(static_cast<double>(samples.size()) * 0.95)) - 1);
    return samples[idx];
}

double FrameProfiler::max_frame_ms() const noexcept {
    const size_t n = std::min(history_count_, history_.size());
    double m = 0.0;
    for (size_t i = 0; i < n; ++i) m = std::max(m, history_[i].dt_ms);
    return m;
}

double FrameProfiler::average_fps() const noexcept {
    const double avg = average_frame_ms();
    return avg > 1e-6 ? 1000.0 / avg : 0.0;
}

void FrameProfiler::clear_history() noexcept {
    history_.clear();
    history_cursor_ = 0;
    history_count_ = 0;
}

void FrameProfiler::reset() noexcept {
    current_ = FrameProfile{};
    last_ = FrameProfile{};
    clear_history();
    in_frame_ = false;
    cpu_accum_ms_ = 0.0;
}

} // namespace moonlite::core
