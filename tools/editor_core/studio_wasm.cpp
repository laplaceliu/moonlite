#include "moonlite/editor/studio_runtime.hpp"
#include "moonlite/platform/worker_platform_host.hpp"

#include <emscripten/emscripten.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace {

// Declare host before runtime so runtime (which holds a host callback pointer) is destroyed first.
std::unique_ptr<moonlite::platform::WorkerPlatformHost> g_host;
std::unique_ptr<moonlite::editor::StudioRuntime> g_runtime;

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE uint32_t ml_studio_wasm_api_version() noexcept {
    return 1;
}

EMSCRIPTEN_KEEPALIVE const char* ml_studio_wasm_adapter_name() noexcept {
    if (!g_runtime) return "Uninitialized";
    const auto& name = g_runtime->adapter_name();
    return name.empty() ? "Uninitialized" : name.c_str();
}

EMSCRIPTEN_KEEPALIVE void ml_studio_wasm_bind_canvas() noexcept {
    EM_ASM({
        if (typeof GL !== 'undefined' && GL.offscreenCanvases && Module.canvas) {
            GL.offscreenCanvases['canvas'] = Module.canvas;
        }
    });
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_init(uint32_t width, uint32_t height) noexcept {
    g_runtime.reset();
    g_host.reset();

    const uint32_t w = width ? width : 1280u;
    const uint32_t h = height ? height : 720u;

    moonlite::platform::ViewportConfig vp{};
    vp.width = w;
    vp.height = h;
    vp.title = "MoonLite Studio";
    g_host = std::make_unique<moonlite::platform::WorkerPlatformHost>(vp);

    moonlite::editor::StudioRuntimeConfig cfg{};
    cfg.width = w;
    cfg.height = h;
    g_runtime = std::make_unique<moonlite::editor::StudioRuntime>(cfg);
    if (auto init = g_runtime->initialize(*g_host); !init) {
        g_runtime.reset();
        g_host.reset();
        return 0;
    }
    return 1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_tick() noexcept {
    if (!g_runtime) return 0;
    return g_runtime->tick(1.0 / 60.0);
}

EMSCRIPTEN_KEEPALIVE uint64_t ml_studio_wasm_frame_count() noexcept {
    return g_runtime ? g_runtime->frame_count() : 0;
}

EMSCRIPTEN_KEEPALIVE void ml_studio_wasm_resize(uint32_t width, uint32_t height) noexcept {
    if (!g_runtime || width == 0 || height == 0) return;
    g_runtime->resize(width, height);
}

EMSCRIPTEN_KEEPALIVE void ml_studio_wasm_shutdown() noexcept {
    // Destroy runtime before host: runtime holds a host callback pointer and owns GPU state.
    g_runtime.reset();
    g_host.reset();
}

// ---- Editor core command / scene / input bridge (Phase 0 subset) ----

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_push_input(const float* axes, uint32_t button_mask,
                                                   float wheel) noexcept {
    if (!g_host || !axes) return -1;
    moonlite::platform::InputSnapshot in{};
    in.move_x = axes[0];
    in.move_y = axes[1];
    in.look_dx = axes[2];
    in.look_dy = axes[3];
    in.buttons_mask = button_mask;
    // Wheel speed is additive in input.look_dy? Keep separated until camera speed command exists.
    (void)wheel;
    g_host->push_input(in);
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_scene_open(const uint8_t* data, uint32_t len) noexcept {
    if (!g_runtime || (!data && len > 0)) return -1;
    std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), len);
    return g_runtime->open_scene(bytes) ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_scene_save(uint8_t* out, uint32_t cap,
                                                   uint32_t* out_len) noexcept {
    if (!g_runtime) return -1;
    auto saved = g_runtime->save_scene();
    if (!saved) return -1;
    if (out_len) *out_len = static_cast<uint32_t>(saved->size());
    if (!out || cap < saved->size()) return -2;
    std::memcpy(out, saved->data(), saved->size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_vfs_put(const char* path, const uint8_t* data,
                                                uint32_t len) noexcept {
    if (!g_runtime || !path) return -1;
    std::vector<std::byte> bytes;
    if (data && len > 0) {
        bytes.resize(len);
        std::memcpy(bytes.data(), data, len);
    }
    g_runtime->vfs().put_overlay_file(path, std::move(bytes));
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_vfs_read(const char* path, uint8_t* out, uint32_t cap,
                                                 uint32_t* out_len) noexcept {
    if (!g_runtime || !path) return -1;
    auto file = g_runtime->vfs().read_file(path);
    if (!file) return -1;
    if (out_len) *out_len = static_cast<uint32_t>(file->size());
    if (!out || cap < file->size()) return -2;
    std::memcpy(out, file->data(), file->size());
    return 0;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_play_control(uint32_t op) noexcept {
    if (!g_runtime) return -1;
    return g_runtime->play_control(op) ? 0 : -1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_undo() noexcept {
    if (!g_runtime) return -1;
    return g_runtime->editor().undo_last() ? 0 : 1;
}

EMSCRIPTEN_KEEPALIVE int ml_studio_wasm_redo() noexcept {
    if (!g_runtime) return -1;
    return g_runtime->editor().redo_last() ? 0 : 1;
}

} // extern "C"
