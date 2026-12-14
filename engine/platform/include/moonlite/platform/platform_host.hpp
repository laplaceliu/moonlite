#pragma once

#include "moonlite/core/error.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::platform {

struct ViewportConfig {
    uint32_t width{1280};
    uint32_t height{720};
    float dpi_scale{1.0f};
    std::string title{"MoonLite"};
};

// Host bridge interface (Web postMessage Runner or Native SDL3/Dawn host).
// Engine does not assume DOM structure (engine_design.md §0.2).
class PlatformHost {
public:
    virtual ~PlatformHost() noexcept = default;

    virtual std::string_view host_name() const noexcept = 0;
    virtual ViewportConfig viewport() const noexcept = 0;
    virtual bool poll_events() noexcept = 0; // returns false when quit requested
    virtual void on_graphics_reset(uint32_t new_generation) noexcept = 0;
    virtual VoidResult write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept = 0;
    virtual Result<std::vector<std::byte>> read_cloud_save(std::string_view key) noexcept = 0;
};

class HeadlessPlatformHost final : public PlatformHost {
public:
    explicit HeadlessPlatformHost(ViewportConfig cfg = {}) noexcept : cfg_(cfg) {}

    std::string_view host_name() const noexcept override { return "HeadlessHost"; }
    ViewportConfig viewport() const noexcept override { return cfg_; }
    bool poll_events() noexcept override { return !quit_requested_; }
    void on_graphics_reset(uint32_t new_generation) noexcept override { last_reset_gen_ = new_generation; }
    VoidResult write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept override;
    Result<std::vector<std::byte>> read_cloud_save(std::string_view key) noexcept override;

    void request_quit() noexcept { quit_requested_ = true; }
    uint32_t last_reset_generation() const noexcept { return last_reset_gen_; }

private:
    ViewportConfig cfg_;
    bool quit_requested_{false};
    uint32_t last_reset_gen_{0};
    std::vector<std::pair<std::string, std::vector<std::byte>>> cloud_saves_;
};

} // namespace moonlite::platform
