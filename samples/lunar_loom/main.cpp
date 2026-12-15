#include "lunar_loom_game.hpp"

#include "moonlite/platform/platform_host.hpp"
#include "moonlite/runtime/engine.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace {

using namespace moonlite;

#if defined(__EMSCRIPTEN__)
struct WebLunarApp {
    platform::WebPlatformHost host{platform::ViewportConfig{1280, 720, 1.0f, "LUNAR LOOM — MoonLite WebGPU"}};
    std::unique_ptr<MoonLiteEngine> engine;
    std::unique_ptr<lunar_loom::LunarLoomGame> game;
    double last_ms{0.0};
    bool surface_configured{false};

    WebLunarApp() noexcept = default;
    bool initialized() const noexcept { return engine != nullptr && game != nullptr; }
};

void web_frame_cb(void* arg) {
    auto* app = static_cast<WebLunarApp*>(arg);
    if (!app || !app->initialized()) return;
    const double now_ms = emscripten_get_now();
    const float dt = (app->last_ms > 0.0) ? static_cast<float>((now_ms - app->last_ms) * 0.001) : (1.0f / 60.0f);
    app->last_ms = now_ms;
    app->host.poll_events();
    if (!app->surface_configured && app->engine->rhi().has_webgpu_device()) {
        (void)app->engine->rhi().configure_surface(1280, 720);
        app->surface_configured = true;
        EM_ASM({
            if (window.__lunarOnGpuReady) window.__lunarOnGpuReady();
        });
    }
    app->game->update_and_render(dt, app->host.input_state());
}
#endif

} // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

#if defined(__EMSCRIPTEN__)
    const int in_browser = EM_ASM_INT({
        return (typeof window !== 'undefined' && typeof document !== 'undefined') ? 1 : 0;
    });
    if (in_browser) {
        auto* app = new WebLunarApp();
        const int has_gpu = EM_ASM_INT({
            return (typeof navigator !== 'undefined' && !!navigator.gpu) ? 1 : 0;
        });
        EngineConfig cfg{};
        cfg.single_threaded = (MOONLITE_SINGLE_THREADED != 0);
        cfg.enable_webgpu = false;
        cfg.render_to_surface = (has_gpu != 0);
        cfg.enable_native_audio = false;
        cfg.enable_profiler = false;
        app->engine = std::make_unique<MoonLiteEngine>(app->host, cfg);
        if (!app->engine->initialize()) {
            std::fprintf(stderr, "[LunarLoom] Engine initialization failed\n");
            delete app;
            return 1;
        }
        if (has_gpu) {
            app->engine->rhi().register_async_init(app->engine->task_graph(), app->host.native_surface());
        }
        app->game = std::make_unique<lunar_loom::LunarLoomGame>(*app->engine);
        if (auto r = app->game->initialize(); !r) {
            std::fprintf(stderr, "[LunarLoom] Game initialization failed: %.*s\n",
                         static_cast<int>(r.error().message.size()), r.error().message.data());
            delete app;
            return 1;
        }
        emscripten_set_main_loop_arg(web_frame_cb, app, 0, 0);
        return 0;
    }

    // Node.js headless verification path (no GPU): drive the autopilot selftest.
    platform::HeadlessPlatformHost host(platform::ViewportConfig{1280, 720, 1.0f, "LUNAR LOOM Headless"});
    EngineConfig cfg{};
    cfg.single_threaded = true;
    cfg.enable_webgpu = false;
    cfg.render_to_surface = false;
    cfg.enable_native_audio = false;
    cfg.enable_profiler = false;
    MoonLiteEngine engine(host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "[LunarLoom] Headless engine init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    lunar_loom::LunarLoomGame game(engine);
    if (auto r = game.initialize(); !r) {
        std::fprintf(stderr, "[LunarLoom] Headless game init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    game.run_headless_selftest(3600);
    return 0;
#else
    bool use_sdl = false;
    bool autoplay = false;
    int frames = 3200;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--sdl") == 0) use_sdl = true;
        else if (std::strcmp(argv[i], "--autoplay") == 0) autoplay = true;
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
        }
    }
    if (!use_sdl) autoplay = true;

    std::unique_ptr<platform::PlatformHost> host;
    EngineConfig cfg{};
    cfg.enable_native_audio = false;
    cfg.enable_profiler = false;
#if MOONLITE_ENABLE_SDL3
    if (use_sdl) {
        auto sdl = std::make_unique<platform::SdlPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "LUNAR LOOM — MoonLite WebGPU"});
        if (auto wr = sdl->open_window(false); wr) {
            host = std::move(sdl);
            cfg.enable_webgpu = true;
            cfg.render_to_surface = true;
        }
    }
#endif
    if (!host) {
        host = std::make_unique<platform::HeadlessPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "LUNAR LOOM Headless"});
        cfg.enable_webgpu = false;
        cfg.render_to_surface = false;
        autoplay = true;
    }
    MoonLiteEngine engine(*host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "[LunarLoom] Engine init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    lunar_loom::LunarLoomGame game(engine);
    if (auto r = game.initialize(); !r) {
        std::fprintf(stderr, "[LunarLoom] Game init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    if (autoplay) {
        game.run_headless_selftest(frames);
        const auto& s = game.summary();
        std::printf("[LunarLoom] Native autoplay done: victory=%d score=%u rounds=%d\n",
                    s.victory ? 1 : 0, s.score, s.round + 1);
        return 0;
    }

    game.start_run();
    auto prev = std::chrono::steady_clock::now();
    while (host->poll_events()) {
        const auto now = std::chrono::steady_clock::now();
        const float dt = std::chrono::duration<float>(now - prev).count();
        prev = now;
        game.update_and_render(dt, host->input_state());
    }
    return 0;
#endif
}
