#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/platform/host_protocol.hpp"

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
        Win32,      // surface = HWND, instance = HINSTANCE
        MetalLayer, // metal_layer = CAMetalLayer*
    };
    Kind kind{Kind::None};
    void* display{nullptr}; // Display* or wl_display*
    void* surface{nullptr}; // wl_surface* or HWND
    uint64_t window_id{0};  // X11 Window / HWND
    std::string canvas_selector{"#canvas"};
    void* instance{nullptr};    // Win32 HINSTANCE
    void* metal_layer{nullptr}; // macOS CAMetalLayer*
};

struct InputSnapshot {
    static constexpr uint32_t kBtnFire = 1u << 0;
    static constexpr uint32_t kBtnShockwave = 1u << 1;
    static constexpr uint32_t kBtnDash = 1u << 2;
    static constexpr uint32_t kBtnFlare = 1u << 3;
    static constexpr uint32_t kBtnWeaponSwitch = 1u << 4;
    static constexpr uint32_t kBtnToggleHud = 1u << 5;
    static constexpr uint32_t kBtnBerserk = 1u << 6;

    float move_x{0.0f};
    float move_y{0.0f};
    float look_dx{0.0f};
    float look_dy{0.0f};
    uint32_t buttons_mask{0};
    float mouse_x{0.5f};       // Normalized [0, 1] viewport X
    float mouse_y{0.5f};       // Normalized [0, 1] viewport Y
    uint32_t pressed_mask{0};  // Edge-triggered presses this frame
    int32_t viz_mode_key{-1};  // 0..5 when 1..6 pressed, else -1
};

// Raw controller state (SDL3 Gamepad on desktop, Gamepad API on Web). Decoded into
// InputActionMap bindings via InputSourceKind::GamepadAxis / GamepadButton.
struct RawGamepadState {
    float axes[6]{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t buttons{0};
    bool connected{false};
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
    virtual VoidResult submit_leaderboard(std::string_view board, int64_t score) noexcept {
        (void)board; (void)score; return {};
    }
    virtual Result<bool> purchase_iap(std::string_view product_id) noexcept {
        (void)product_id; return true;
    }
    virtual VoidResult send_multiplayer_message(std::string_view channel, std::span<const std::byte> payload) noexcept {
        (void)channel; (void)payload; return {};
    }
    virtual InputSnapshot input_state() const noexcept { return {}; }
    virtual RawGamepadState gamepad_state() const noexcept { return {}; }
    // Enables relative mouse look: hosts capture the cursor and feed mouse motion into
    // InputSnapshot::look_dx / look_dy (pointer lock on web, relative mode on SDL).
    virtual void set_mouse_capture(bool enabled) noexcept { (void)enabled; }
    // True when the host can drive a native desktop audio playback device.
    virtual bool supports_native_audio() const noexcept { return false; }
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
    VoidResult submit_leaderboard(std::string_view board, int64_t score) noexcept override {
        last_board_ = std::string(board);
        last_score_ = score;
        return {};
    }
    VoidResult send_multiplayer_message(std::string_view channel, std::span<const std::byte> payload) noexcept override {
        last_net_bytes_ = payload.size();
        (void)channel;
        return {};
    }
    InputSnapshot input_state() const noexcept override { return input_; }
    void set_input_state(const InputSnapshot& in) noexcept { input_ = in; }

    void request_quit() noexcept { quit_requested_ = true; }
    uint32_t last_reset_generation() const noexcept { return last_reset_gen_; }
    int64_t last_leaderboard_score() const noexcept { return last_score_; }
    size_t last_net_bytes() const noexcept { return last_net_bytes_; }

private:
    ViewportConfig cfg_;
    bool quit_requested_{false};
    uint32_t last_reset_gen_{0};
    int64_t last_score_{0};
    std::string last_board_;
    size_t last_net_bytes_{0};
    InputSnapshot input_{};
    std::vector<std::pair<std::string, std::vector<std::byte>>> cloud_saves_;
};

// Web postMessage Runner bridge (uses window.parent.postMessage under Emscripten, in-memory fallback natively)
class WebPlatformHost final : public PlatformHost {
public:
    explicit WebPlatformHost(ViewportConfig cfg = {}) noexcept : cfg_(cfg) {}

    std::string_view host_name() const noexcept override { return "WebPostMessageHost"; }
    ViewportConfig viewport() const noexcept override { return cfg_; }
    NativeSurfaceDesc native_surface() const noexcept override {
        return NativeSurfaceDesc{NativeSurfaceDesc::Kind::EmscriptenCanvas, nullptr, nullptr, 0, "#canvas"};
    }
    bool poll_events() noexcept override;
    void on_graphics_reset(uint32_t new_generation) noexcept override;
    VoidResult write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept override;
    Result<std::vector<std::byte>> read_cloud_save(std::string_view key) noexcept override;
    VoidResult submit_leaderboard(std::string_view board, int64_t score) noexcept override;
    Result<bool> purchase_iap(std::string_view product_id) noexcept override;
    VoidResult send_multiplayer_message(std::string_view channel, std::span<const std::byte> payload) noexcept override;
    InputSnapshot input_state() const noexcept override { return input_; }
    RawGamepadState gamepad_state() const noexcept override { return gamepad_; }
    void set_input_state(const InputSnapshot& in) noexcept { input_ = in; }
    void set_gamepad_state(const RawGamepadState& pad) noexcept { gamepad_ = pad; }
    void set_mouse_capture(bool enabled) noexcept override;

    // ---- Host Protocol v1 (standardized postMessage storefront SDK) ----
    void configure_protocol(std::string_view app_id, std::string_view session_id) noexcept;
    void send_host_hello() noexcept;
    const std::vector<std::string>& sent_messages() const noexcept { return sent_messages_; }
    void clear_sent_messages() noexcept { sent_messages_.clear(); }
    void inject_host_message(std::string_view json) noexcept;
    bool take_host_response(uint32_t id, HostProtocolEnvelope& out) noexcept;
    // Drains queued parent->iframe postMessage payloads on Web; no-op on native tests.
    void poll_host_messages() noexcept;
    uint32_t protocol_version() const noexcept { return HostProtocolV1::kVersion; }
    bool last_leaderboard_ok() const noexcept { return last_leaderboard_ok_; }
    size_t pending_host_requests() const noexcept { return pending_requests_.size(); }
    size_t host_messages_received() const noexcept { return host_messages_received_; }

private:
    struct PendingRequest {
        uint32_t id{0};
        std::string method;
        std::string key;
    };

    void post_host_message(std::string_view json) noexcept;
    uint32_t send_request(std::string_view method, std::string_view params,
                          std::string_view key = {}) noexcept;
    void process_host_response(const HostProtocolEnvelope& env) noexcept;

    ViewportConfig cfg_;
    bool quit_requested_{false};
    bool web_input_hooked_{false};
    bool pending_mouse_capture_{false};
    bool has_pending_mouse_capture_{false};
    uint32_t prev_buttons_{0};
    InputSnapshot input_{};
    RawGamepadState gamepad_{};
    std::vector<std::pair<std::string, std::vector<std::byte>>> local_cache_;
    std::string app_id_{"moonlite-app"};
    std::string session_id_{"local-session"};
    uint32_t next_request_id_{1};
    std::vector<std::string> sent_messages_;
    std::vector<HostProtocolEnvelope> responses_;
    std::vector<PendingRequest> pending_requests_;
    std::vector<std::pair<std::string, bool>> iap_results_;
    bool last_leaderboard_ok_{true};
    size_t host_messages_received_{0};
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
    // Opens the SDL gamepad subsystem lazily and hot-plugs the first available controller.
    VoidResult init_gamepad() noexcept;
    void poll_gamepad() noexcept;

    std::string_view host_name() const noexcept override { return "SDL3Host"; }
    ViewportConfig viewport() const noexcept override { return cfg_; }
    NativeSurfaceDesc native_surface() const noexcept override;
    bool poll_events() noexcept override;
    void on_graphics_reset(uint32_t new_generation) noexcept override { last_reset_gen_ = new_generation; }
    VoidResult write_cloud_save(std::string_view key, std::span<const std::byte> data) noexcept override;
    Result<std::vector<std::byte>> read_cloud_save(std::string_view key) noexcept override;
    InputSnapshot input_state() const noexcept override { return input_; }
    RawGamepadState gamepad_state() const noexcept override { return gamepad_; }
    void set_mouse_capture(bool enabled) noexcept override;
    bool supports_native_audio() const noexcept override { return true; }

    uint32_t last_reset_generation() const noexcept { return last_reset_gen_; }

private:
    struct SdlWindow;
    ViewportConfig cfg_;
    void* window_{nullptr};
#if defined(__APPLE__)
    void* metal_view_{nullptr};
#endif
    void* gamepad_handle_{nullptr};
    bool sdl_init_{false};
    bool gamepad_init_{false};
    bool quit_requested_{false};
    uint32_t last_reset_gen_{0};
    uint32_t prev_buttons_{0};
    bool mouse_captured_{false};
    InputSnapshot input_{};
    RawGamepadState gamepad_{};
    std::vector<std::pair<std::string, std::vector<std::byte>>> cloud_saves_;
};
#endif

} // namespace moonlite::platform
