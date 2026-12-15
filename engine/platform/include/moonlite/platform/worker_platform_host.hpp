#pragma once

#include "moonlite/platform/platform_host.hpp"

namespace moonlite::platform {

// Dedicated Worker-safe PlatformHost: never touches window/document. Input frames are pushed
// from the Renderer bridge (postMessage / SAB) via push_input(); the surface is an
// Emscripten OffscreenCanvas bound through Module.canvas (see tools/editor_core/studio_wasm.cpp).
class WorkerPlatformHost final : public PlatformHost {
public:
    explicit WorkerPlatformHost(ViewportConfig cfg = {}) noexcept : cfg_(cfg) {}

    std::string_view host_name() const noexcept override { return "WorkerPlatformHost"; }
    ViewportConfig viewport() const noexcept override { return cfg_; }
    NativeSurfaceDesc native_surface() const noexcept override {
#if defined(__EMSCRIPTEN__)
        return NativeSurfaceDesc{NativeSurfaceDesc::Kind::EmscriptenCanvas, nullptr, nullptr, 0, "#canvas"};
#else
        return {};
#endif
    }
    bool poll_events() noexcept override;
    void on_graphics_reset(uint32_t new_generation) noexcept override { last_reset_gen_ = new_generation; }
    VoidResult write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept override;
    Result<std::vector<std::byte>> read_cloud_save(std::string_view key) noexcept override;

    InputSnapshot input_state() const noexcept override { return input_; }
    RawGamepadState gamepad_state() const noexcept override { return gamepad_; }

    // Called by the Wasm C ABI bridge once per Renderer input frame (no DOM access).
    void push_input(const InputSnapshot& frame) noexcept;
    void push_gamepad(const RawGamepadState& pad) noexcept { gamepad_ = pad; }
    void request_quit() noexcept { quit_requested_ = true; }
    uint32_t last_reset_generation() const noexcept { return last_reset_gen_; }

private:
    ViewportConfig cfg_;
    InputSnapshot input_{};
    RawGamepadState gamepad_{};
    uint32_t prev_buttons_{0};
    uint32_t last_reset_gen_{0};
    bool quit_requested_{false};
};

} // namespace moonlite::platform
