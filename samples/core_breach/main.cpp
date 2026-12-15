#include "core_breach_game.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace {

#if defined(__EMSCRIPTEN__)
struct WebCoreBreachState {
    std::unique_ptr<moonlite::platform::WebPlatformHost> host;
    std::unique_ptr<moonlite::MoonLiteEngine> engine;
    std::unique_ptr<moonlite::core_breach::CoreBreachGame> game;
    double last_ms{0.0};
    bool surface_configured{false};
};

void web_frame_cb(void* arg) {
    auto* st = static_cast<WebCoreBreachState*>(arg);
    const double now_ms = emscripten_get_now();
    const float dt = (st->last_ms > 0.0) ? static_cast<float>((now_ms - st->last_ms) * 0.001) : (1.0f / 60.0f);
    st->last_ms = now_ms;
    st->host->poll_events();
    if (!st->surface_configured && st->engine->rhi().has_webgpu_device()) {
        (void)st->engine->rhi().configure_surface(1280, 720);
        st->surface_configured = true;
    }
    st->game->update_and_render(dt, st->host->input_state());
}
#endif

} // namespace

int main(int argc, char** argv) {
    using namespace moonlite;
    using namespace moonlite::core_breach;

#if defined(__EMSCRIPTEN__)
    (void)argc;
    (void)argv;
    auto* st = new WebCoreBreachState();
    st->host = std::make_unique<platform::WebPlatformHost>(
        platform::ViewportConfig{1280, 720, 1.0f, "Core Breach — MoonLite WebGPU"});
    EngineConfig cfg;
    cfg.single_threaded = (MOONLITE_SINGLE_THREADED != 0);
    cfg.enable_webgpu = false; // Initialized asynchronously once the browser GPU is available
    const int has_browser_gpu = EM_ASM_INT({
        return (typeof window !== 'undefined' && typeof navigator !== 'undefined' && !!navigator.gpu) ? 1 : 0;
    });
    cfg.render_to_surface = (has_browser_gpu != 0);

    st->engine = std::make_unique<MoonLiteEngine>(*st->host, cfg);
    if (!st->engine->initialize()) {
        std::fprintf(stderr, "[CoreBreach] Engine init failed\n");
        delete st;
        return 1;
    }
    if (has_browser_gpu) {
        st->engine->rhi().register_async_init(st->engine->task_graph(), st->host->native_surface());
    }
    st->game = std::make_unique<CoreBreachGame>(*st->engine);
    st->game->initialize();

    if (has_browser_gpu) {
        emscripten_set_main_loop_arg(web_frame_cb, st, 0, 0);
    } else {
        // Node.js headless automated showcase verification
        st->game->set_autoplay(true);
        for (int f = 0; f < 180; ++f) {
            if (f == 90) st->game->toggle_berserk();
            st->game->update_and_render(1.0f / 30.0f, st->host->input_state());
        }
        const auto& t = st->game->telemetry();
        std::printf("[CoreBreach] WASM Headless Showcase OK (zone=%u, kills=%u, score=%u, peak_particles=%u, peak_swarm=%u, peak_bullets=%u, peak_lights=%u)\n",
                    static_cast<unsigned>(t.current_zone), t.kills, t.score,
                    t.peak_particles, t.peak_swarm, t.peak_bullets, t.peak_lights);
        delete st;
    }
    return 0;
#else
    bool use_sdl = false;
    bool autoplay = false;
    bool berserk = false;
    int max_frames = 360;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--sdl") == 0) use_sdl = true;
        else if (std::strcmp(argv[i], "--autoplay") == 0) autoplay = true;
        else if (std::strcmp(argv[i], "--berserk") == 0) berserk = true;
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
        }
    }
    if (!use_sdl) autoplay = true;

    std::unique_ptr<platform::PlatformHost> host;
    EngineConfig cfg;
    cfg.enable_webgpu = true;

#if MOONLITE_ENABLE_SDL3
    if (use_sdl) {
        auto sdl = std::make_unique<platform::SdlPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "Core Breach — MoonLite Engine"});
        if (auto wr = sdl->open_window(false); wr) {
            host = std::move(sdl);
            cfg.render_to_surface = true;
        } else {
            std::fprintf(stderr, "SDL window failed, falling back to headless\n");
        }
    }
#endif
    if (!host) {
        host = std::make_unique<platform::HeadlessPlatformHost>(
            platform::ViewportConfig{640, 360, 1.0f, "Core Breach Headless WebGPU"});
    }

    MoonLiteEngine engine(*host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "Engine init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }

    CoreBreachGame game(engine);
    game.initialize();
    game.set_autoplay(autoplay);
    if (berserk) game.toggle_berserk();

    auto prev = std::chrono::steady_clock::now();
    for (int f = 0; (max_frames <= 0 || f < max_frames) && host->poll_events(); ++f) {
        const auto now = std::chrono::steady_clock::now();
        float dt = use_sdl ? std::chrono::duration<float>(now - prev).count() : (1.0f / 30.0f);
        prev = now;
        if (autoplay && f == 60) game.set_debug_view(render::RenderDebugView::Normal);
        if (autoplay && f == 70) game.set_debug_view(render::RenderDebugView::Wireframe);
        if (autoplay && f == 80) game.set_debug_view(render::RenderDebugView::Final);
        game.update_and_render(dt, host->input_state());
    }

    const auto& t = game.telemetry();
    std::printf(
        "Core Breach Showcase Completed:\n"
        "  Host              : %.*s\n"
        "  WebGPU Adapter    : %s (active=%d, gpu_exec=%d)\n"
        "  Final Zone        : %u (boss_defeated=%d)\n"
        "  Score / Kills     : %u / %u\n"
        "  Peak GPU Particles: %u\n"
        "  Peak GPU Swarm    : %u\n"
        "  Peak GPU Bullets  : %u (deflected=%u)\n"
        "  Peak Point Lights : %u\n"
        "  Shockwaves/Dashes : %u / %u (flares=%u)\n"
        "  Draw Calls/Frame  : %llu (compute=%.2fms, render=%.2fms)\n",
        static_cast<int>(host->host_name().size()), host->host_name().data(),
        engine.rhi().capabilities().adapter_name.c_str(),
        engine.rhi().has_webgpu_device() ? 1 : 0,
        engine.renderer().last_stats().gpu_executed ? 1 : 0,
        static_cast<unsigned>(t.current_zone), t.boss_defeated ? 1 : 0,
        t.score, t.kills,
        t.peak_particles, t.peak_swarm, t.peak_bullets, t.bullets_deflected,
        t.peak_lights,
        t.shockwaves_fired, t.dashes_used, t.flares_thrown,
        static_cast<unsigned long long>(t.last_draw_calls),
        t.last_compute_ms, t.last_render_ms);
    return 0;
#endif
}
