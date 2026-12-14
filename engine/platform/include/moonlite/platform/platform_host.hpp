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

// Cross-platform native surface descriptor for WGPUSurface creation
struct NativeSurfaceDesc {
    enum class Kind : uint8_t {
        None = 0,
        X11,
        Wayland,
        EmscriptenCanvas,
    };
    Kind kind{Kind::None};
    void* display{nullptr}; // Display* or wl_display*
    void* surface{nullptr}; // wl_surface*
    uint64_t window_id{0};  // X11 Window
    std::string canvas_selector{"#canvas"};
};

// Host bridge interface (Web postMessage Runner or Native SDL3/Dawn/wgpu host).
class PlatformHost {
public:
    virtual ~PlatformHost() noexcept = default;

    virtual std::string_view host_name() const noexcept = 0;
    virtual ViewportConfig viewport() const noexcept = 0;
    virtual NativeSurfaceDesc native_surface() const noexcept { return {}; }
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
    NativeSurfaceDesc native_surface() const noexcept override {
#if defined(__EMSCRIPTEN__)
        return NativeSurfaceDesc{NativeSurfaceDesc::Kind::EmscriptenCanvas, nullptr, nullptr, 0, "#canvas"};
#else
        return {};
#endif
    }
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

#if MOONLITE_ENABLE_SDL3
// Native desktop SDL3 window host (X11/Wayland/offscreen video driver)
class SdlPlatformHost final : public PlatformHost {
public:
    explicit SdlPlatformHost(ViewportConfig cfg = {}) noexcept;
    ~SdlPlatformHost() noexcept override;

    SdlPlatformHost(const SdlPlatformHost&) = delete;
    SdlPlatformHost& operator=(const SdlPlatformHost&) = delete;

    VoidResult open_window(bool hidden = false) noexcept;

    std::string_view host_name() const noexcept override { return "SDL3Host"; }
    ViewportConfig viewport() const noexcept override { return cfg_; }
    NativeSurfaceDesc native_surface() const noexcept override;
    bool poll_events() noexcept override;
    void on_graphics_reset(uint32_t new_generation) noexcept override { last_reset_gen_ = new_generation; }
    VoidResult write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept override;
    Result<std::vector<std::byte>> read_cloud_save(std::string_view key) noexcept override;

    uint32_t last_reset_generation() const noexcept { return last_reset_gen_; }

private:
    struct SdlWindow;
    ViewportConfig cfg_;
    void* window_{nullptr};
    bool sdl_init_{false};
    bool quit_requested_{false};
    uint32_t last_reset_gen_{0};
    std::vector<std::pair<std::string, std::vector<std::byte>>> cloud_saves_;
};
#endif

} // namespace moonlite::platform
