#include "windborne_game.hpp"

#include "moonlite/platform/platform_host.hpp"
#include "moonlite/runtime/engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace moonlite;

#if defined(__EMSCRIPTEN__)
namespace {
struct WebWindborneApp {
    platform::WebPlatformHost host;
    std::unique_ptr<MoonLiteEngine> engine;
    windborne::WindborneGame game;
    bool initialized{false};
    bool surface_configured{false};
};
WebWindborneApp* g_web_app = nullptr;

void web_main_loop() {
    if (!g_web_app || !g_web_app->initialized) return;
    g_web_app->host.poll_events();
    if (!g_web_app->surface_configured && g_web_app->engine->rhi().has_webgpu_device()) {
        (void)g_web_app->engine->rhi().configure_surface(1280, 720);
        g_web_app->surface_configured = true;
    }
    g_web_app->game.step(*g_web_app->engine, 1.0f / 60.0f, g_web_app->host.input_state());
    (void)g_web_app->engine->tick(1.0 / 60.0);
}
} // namespace
#endif

int main(int argc, char** argv) {
    bool use_sdl = false;
    bool autoplay = false;
    int max_frames = 360;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--sdl") == 0) use_sdl = true;
        else if (std::strcmp(argv[i], "--autoplay") == 0) autoplay = true;
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = std::atoi(argv[++i]);
        }
    }

#if defined(__EMSCRIPTEN__)
    (void)use_sdl;
    (void)autoplay;
    (void)max_frames;
    const bool in_browser = EM_ASM_INT({ return (typeof window !== 'undefined' && typeof document !== 'undefined') ? 1 : 0; }) != 0;
    if (in_browser) {
        g_web_app = new WebWindborneApp();
        EngineConfig cfg{};
        cfg.single_threaded = true;
        cfg.enable_webgpu = false; // Initialized asynchronously once the browser GPU is available
        cfg.render_to_surface = true;
        g_web_app->engine = std::make_unique<MoonLiteEngine>(g_web_app->host, cfg);
        (void)g_web_app->engine->initialize();
        g_web_app->engine->rhi().register_async_init(g_web_app->engine->task_graph(), g_web_app->host.native_surface());
        if (g_web_app->game.initialize(*g_web_app->engine, false)) {
            g_web_app->initialized = true;
            emscripten_set_main_loop(web_main_loop, 0, true);
        }
        return 0;
    }

    // Node.js headless WASM verification
    platform::HeadlessPlatformHost host;
    EngineConfig cfg{};
    cfg.single_threaded = true;
    cfg.enable_webgpu = true;
    MoonLiteEngine engine(host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "Windborne Isle WASM init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    windborne::WindborneGame game;
    if (auto r = game.initialize(engine, true); !r) {
        std::fprintf(stderr, "Windborne Isle game init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    for (int f = 0; f < 300; ++f) {
        game.step(engine, 1.0f / 30.0f, host.input_state());
        (void)engine.tick(1.0 / 30.0);
    }
    const auto s = game.summary();
    std::printf("[WindborneIsle] WASM Headless Showcase OK (zone=%u, beacons=%u/3, sanctum=%d, peak_alt=%.1fm, wakes=%u, peak_tris=%u, culled=%.1f%%)\n",
                static_cast<unsigned>(s.final_zone), s.beacons_activated, s.sanctum_reached ? 1 : 0,
                s.peak_altitude, s.water_wakes_created, s.peak_triangles, s.avg_culled_percent);
    return 0;
#else
    std::unique_ptr<platform::PlatformHost> host;
#if MOONLITE_ENABLE_SDL3
    if (use_sdl) {
        auto sdl = std::make_unique<platform::SdlPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "MoonLite — Windborne Isle (WebGPU)"});
        if (auto r = sdl->open_window(false); r) {
            host = std::move(sdl);
        } else {
            std::fprintf(stderr, "SDL3 window fallback to headless: %.*s\n",
                         static_cast<int>(r.error().message.size()), r.error().message.data());
        }
    }
#endif
    if (!host) {
        host = std::make_unique<platform::HeadlessPlatformHost>(
            platform::ViewportConfig{640, 360, 1.0f, "Windborne Isle Headless WebGPU"});
    }

    EngineConfig cfg{};
    cfg.enable_webgpu = true;
    cfg.render_to_surface = use_sdl && (host->native_surface().kind != platform::NativeSurfaceDesc::Kind::None);
    MoonLiteEngine engine(*host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "Windborne Isle init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }

    windborne::WindborneGame game;
    if (auto r = game.initialize(engine, autoplay || !use_sdl); !r) {
        std::fprintf(stderr, "Windborne Isle game init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }

    for (int f = 0; f < max_frames && host->poll_events(); ++f) {
        game.step(engine, 1.0f / 30.0f, host->input_state());
        (void)engine.tick(1.0 / 30.0);
    }

    const auto s = game.summary();
    std::printf("Windborne Isle Showcase Completed:\n");
    std::printf("  Host              : %.*s\n",
                static_cast<int>(host->host_name().size()), host->host_name().data());
    std::printf("  WebGPU Adapter    : %s (active=%d, gpu_exec=%d)\n",
                engine.rhi().capabilities().adapter_name.c_str(),
                engine.rhi().has_webgpu_device() ? 1 : 0, s.gpu_executed ? 1 : 0);
    std::printf("  Final Zone        : %u (beacons=%u/3, sanctum_reached=%d)\n",
                static_cast<unsigned>(s.final_zone), s.beacons_activated, s.sanctum_reached ? 1 : 0);
    std::printf("  Peak Alt / Speed  : %.1f m / %.1f m/s\n", s.peak_altitude, s.peak_airspeed);
    std::printf("  Water Wakes       : %u\n", s.water_wakes_created);
    std::printf("  Peak Triangles    : %u (GPU Culled avg=%.1f%%)\n", s.peak_triangles, s.avg_culled_percent);
    std::printf("  Cloud Raymarch    : %.2f ms  Draw Calls: %u\n", s.avg_cloud_ms, s.draw_calls);
    return 0;
#endif
}
