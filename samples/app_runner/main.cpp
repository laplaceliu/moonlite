// Generic MoonLite application runner.
//
// Boots a loose project directory (scripts/, scenes/, materials/, shaders/) and drives its
// entry module through the engine. It contains no game-specific code: everything about the game
// lives in the project directory (Luau scripts + assets).
//
//   moonlite_app_runner <project_dir> [--entry main] [--frames N] [--sdl] [--hot-reload PORT]
//                              [--dev-flag name=value]...
//
// --frames 0 runs until the window closes (or forever in headless mode).

#include "moonlite/runtime/engine.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if MOONLITE_HAS_FORGE_LIB
#include "hot_reload_ws.hpp"
#endif

namespace {

void print_usage() {
    std::printf(
        "Usage: moonlite_app_runner <project_dir> [--entry main] [--frames N] [--sdl] "
        "[--hot-reload PORT] [--ui-font path.ttf] [--dev-flag name=value]...\n");
}

} // namespace

int main(int argc, char** argv) {
    using namespace moonlite;

    if (argc < 2) {
        print_usage();
        return 1;
    }

    const std::string project_dir = argv[1];
    std::string entry = "main";
    int max_frames = 0;
    bool use_sdl = false;
    uint16_t hot_reload_port = 0;
    std::string ui_font_path;
    std::vector<std::pair<std::string, std::string>> dev_flags;

    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--entry") == 0 && i + 1 < argc) {
            entry = argv[++i];
        } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--sdl") == 0) {
            use_sdl = true;
        } else if (std::strcmp(argv[i], "--hot-reload") == 0 && i + 1 < argc) {
            hot_reload_port = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--ui-font") == 0 && i + 1 < argc) {
            ui_font_path = argv[++i];
        } else if (std::strcmp(argv[i], "--dev-flag") == 0 && i + 1 < argc) {
            const std::string kv = argv[++i];
            const size_t eq = kv.find('=');
            if (eq == std::string::npos) {
                std::fprintf(stderr, "--dev-flag expects name=value\n");
                return 1;
            }
            dev_flags.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
        } else {
            print_usage();
            return 1;
        }
    }

    std::unique_ptr<platform::PlatformHost> host;
    EngineConfig cfg;
    cfg.enable_webgpu = true;
    cfg.dev_flags = std::move(dev_flags);
    cfg.ui_font_vfs_path = ui_font_path;

#if MOONLITE_ENABLE_SDL3
    if (use_sdl) {
        auto sdl_host = std::make_unique<platform::SdlPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "MoonLite"});
        if (auto wr = sdl_host->open_window(false); wr) {
            host = std::move(sdl_host);
            cfg.render_to_surface = true;
        } else {
            std::fprintf(stderr, "SDL window failed, falling back to headless\n");
        }
    }
#else
    (void)use_sdl;
#endif
    if (!host) {
        host = std::make_unique<platform::HeadlessPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "MoonLite Headless"});
    }

    MoonLiteEngine engine(*host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "Engine init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }
    if (auto r = engine.boot_project_dir(project_dir, entry); !r) {
        std::fprintf(stderr, "Project boot failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }

    std::printf("Running %s (entry='%s', frames=%d)\n", project_dir.c_str(), entry.c_str(), max_frames);

#if MOONLITE_HAS_FORGE_LIB
    forge::HotReloadWsClient ws_hot_reload;
    if (hot_reload_port > 0) {
        if (auto r = ws_hot_reload.connect("127.0.0.1", hot_reload_port); !r) {
            std::fprintf(stderr, "Hot-reload connect failed\n");
        } else {
            std::printf("Hot reload connected to ws://127.0.0.1:%u\n", hot_reload_port);
        }
    }
#else
    (void)hot_reload_port;
#endif

    int frame = 0;
    while (host->poll_events()) {
#if MOONLITE_HAS_FORGE_LIB
        if (hot_reload_port > 0) (void)ws_hot_reload.poll_and_apply(engine);
#endif
        engine.tick(1.0 / 60.0);
        if (max_frames > 0 && ++frame >= max_frames) break;
    }

    const auto& rstats = engine.renderer().last_stats();
    std::printf(
        "Runner finished: frames=%d entities=%zu visible=%u passes=%u adapter='%s'\n",
        frame, engine.world().alive_count(), rstats.visible_instances, rstats.executed_passes,
        engine.rhi().capabilities().adapter_name.c_str());
    return 0;
}
