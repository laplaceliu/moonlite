#pragma once

#include <algorithm>
#include <cstdint>

namespace moonlite {

struct MainLoopConfig {
    double fixed_dt_seconds{1.0 / 60.0};
    double max_frame_delta_seconds{0.100}; // 100ms cap against spiral of death
    uint32_t max_fixed_steps_per_frame{4};
    double gpu_upload_budget_ms{2.0};
};

struct FrameTiming {
    uint64_t frame_index{0};
    double raw_dt_seconds{0.0};
    double clamped_dt_seconds{0.0};
    double fixed_dt_seconds{1.0 / 60.0};
    double interpolation_alpha{0.0};
    uint32_t fixed_steps_executed{0};
};

class FixedStepLoop {
public:
    explicit FixedStepLoop(MainLoopConfig cfg = {}) noexcept : config_(cfg) {}

    template <typename FixedUpdateFn, typename RenderFn>
    FrameTiming step(double frame_delta_seconds, FixedUpdateFn&& on_fixed_update, RenderFn&& on_render) noexcept {
        const double raw_dt = std::max(0.0, frame_delta_seconds);
        const double clamped_dt = std::min(raw_dt, config_.max_frame_delta_seconds);
        accumulator_ += clamped_dt;

        uint32_t steps = 0;
        while (accumulator_ >= config_.fixed_dt_seconds && steps < config_.max_fixed_steps_per_frame) {
            on_fixed_update(config_.fixed_dt_seconds);
            accumulator_ -= config_.fixed_dt_seconds;
            ++steps;
        }
        if (steps == config_.max_fixed_steps_per_frame && accumulator_ > config_.fixed_dt_seconds) {
            accumulator_ = 0.0; // Prevent residual spiral
        }

        const double alpha = std::clamp(accumulator_ / config_.fixed_dt_seconds, 0.0, 1.0);
        on_render(alpha);

        return FrameTiming{
            frame_index_++,
            raw_dt,
            clamped_dt,
            config_.fixed_dt_seconds,
            alpha,
            steps,
        };
    }

    const MainLoopConfig& config() const noexcept { return config_; }
    uint64_t frame_index() const noexcept { return frame_index_; }

private:
    MainLoopConfig config_{};
    double accumulator_{0.0};
    uint64_t frame_index_{0};
};

} // namespace moonlite
