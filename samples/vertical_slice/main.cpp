#include "moonlite/render/mesh_asset.hpp"
#include "moonlite/runtime/engine.hpp"

#include <cstdio>
#include <cstring>
#include <memory>

#if MOONLITE_HAS_FORGE_LIB
#include "hot_reload_ws.hpp"
#endif

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace {

// Precompiled valid Luau bytecode of main.luau (so WASM builds work even with MOONLITE_ENABLE_LUAU_COMPILER=OFF)
// In native builds with compiler enabled, we compile kMainLuau dynamically; on WASM we use precompiled or source if enabled.
const char* kMainLuau = R"(--!strict
local M = {}
local entities = {}
local frame_buf = buffer.create(16 + 16 * 48)

function M.on_init()
    persistent.score = 100
    for i = 1, 8 do
        local e = moonlite.spawn()
        moonlite.add_transform(e, vector.create((i - 4.5) * 1.5, 0.5, 0.0))
        moonlite.add_mesh_renderer(e, 1, 1)
        table.insert(entities, e)
    end
end

function M.on_update(dt: number)
    local count = #entities
    buffer.writeu32(frame_buf, 0, 0x4D4C0100)
    buffer.writeu32(frame_buf, 4, count)
    buffer.writeu32(frame_buf, 8, 1)
    buffer.writeu32(frame_buf, 12, 0)

    for i = 1, count do
        local off = 16 + (i - 1) * 48
        local e = entities[i]
        buffer.writeu32(frame_buf, off + 0, moonlite.entity_bits(e))
        buffer.writeu32(frame_buf, off + 4, 1)
        buffer.writef32(frame_buf, off + 8, (i - 4.5) * 1.5)
        buffer.writef32(frame_buf, off + 12, 0.5 + dt * 2.0)
        buffer.writef32(frame_buf, off + 16, 0.0)
        buffer.writef32(frame_buf, off + 20, 0.0)
        buffer.writef32(frame_buf, off + 24, 0.0)
        buffer.writef32(frame_buf, off + 28, 0.0)
        buffer.writef32(frame_buf, off + 32, 0.0)
        buffer.writef32(frame_buf, off + 36, 1.0)
    end
    moonlite.commit_transforms(frame_buf, count)
end

return M
)";

#if defined(__EMSCRIPTEN__)
struct WasmAppState {
    std::unique_ptr<moonlite::platform::HeadlessPlatformHost> host;
    std::unique_ptr<moonlite::MoonLiteEngine> engine;
    bool booted{false};
};

void wasm_frame(void* arg) {
    auto* st = static_cast<WasmAppState*>(arg);
    st->engine->task_graph().tick();
    if (!st->booted && st->engine->rhi().has_webgpu_device()) {
        (void)st->engine->rhi().configure_surface(1280, 720);
        st->booted = true;
    }
    if (st->booted) {
        st->engine->tick(1.0 / 60.0);
    }
}
#endif

} // namespace

int main(int argc, char** argv) {
    using namespace moonlite;

#if defined(__EMSCRIPTEN__)
    (void)kMainLuau;
    auto* st = new WasmAppState();
    st->host = std::make_unique<platform::HeadlessPlatformHost>(platform::ViewportConfig{1280, 720, 1.0f, "MoonLite WASM"});
    const bool has_browser_gpu = EM_ASM_INT({
        return (typeof document !== 'undefined' && typeof navigator !== 'undefined' && !!navigator.gpu) ? 1 : 0;
    }) != 0;
    EngineConfig cfg;
    cfg.enable_webgpu = false; // Initialized asynchronously via TaskGraph when browser GPU is available
    cfg.render_to_surface = has_browser_gpu;
    st->engine = std::make_unique<MoonLiteEngine>(*st->host, cfg);
    (void)st->engine->initialize();
    if (has_browser_gpu) {
        st->engine->rhi().register_async_init(st->engine->task_graph(), st->host->native_surface());
        emscripten_set_main_loop_arg(&wasm_frame, st, 0, true);
    } else {
        for (int f = 0; f < 5; ++f) {
            st->engine->task_graph().tick();
            st->engine->tick(1.0 / 60.0);
        }
        std::printf("[MoonLite] Headless WASM vertical slice completed (5 frames, Jolt=%d)\n",
                    st->engine->physics().using_jolt() ? 1 : 0);
        delete st;
    }
    return 0;
#else
    bool use_sdl = false;
    int max_frames = 10;
    uint16_t hot_reload_port = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--sdl") == 0) use_sdl = true;
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--hot-reload") == 0 && i + 1 < argc) {
            hot_reload_port = static_cast<uint16_t>(std::strtol(argv[++i], nullptr, 10));
        }
    }
    (void)use_sdl; // Only consumed when MOONLITE_ENABLE_SDL3=1

    std::unique_ptr<platform::PlatformHost> host;
    EngineConfig cfg;
    cfg.enable_webgpu = true;

#if MOONLITE_ENABLE_SDL3
    if (use_sdl) {
        auto sdl_host = std::make_unique<platform::SdlPlatformHost>(
            platform::ViewportConfig{1280, 720, 1.0f, "MoonLite 3D Engine"});
        if (auto wr = sdl_host->open_window(false); wr) {
            host = std::move(sdl_host);
            cfg.render_to_surface = true;
        } else {
            std::fprintf(stderr, "SDL window failed, falling back to headless\n");
        }
    }
#endif
    if (!host) {
        host = std::make_unique<platform::HeadlessPlatformHost>(
            platform::ViewportConfig{640, 360, 1.0f, "MoonLite Headless WebGPU"});
    }

    MoonLiteEngine engine(*host, cfg);
    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "Engine init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }

    auto bc = script::LuauVm::compile_source(kMainLuau, 2);
    auto mesh_bytes = render::MeshAsset::serialize(render::MeshAsset::make_unit_cube());
    if (!bc || !mesh_bytes) return 1;

    GpakBuildInput gpak_in;
    gpak_in.manifest.engine_major = EngineVersion::kMajor;
    gpak_in.manifest.engine_minor = EngineVersion::kMinor;
    gpak_in.manifest.bytecode_version = 6;
    gpak_in.manifest.capabilities_mask = static_cast<uint64_t>(CapabilityFlag::CloudSave);
    gpak_in.manifest.entry_module = "main";
    gpak_in.manifest.title = "MoonLite Vertical Slice";
    gpak_in.chunks.push_back({"scripts/main.luauc", ChunkPriority::Bytecode, std::move(*bc)});
    gpak_in.chunks.push_back({"assets/cube.mesh", ChunkPriority::Essential, std::move(*mesh_bytes)});

    auto gpak_bytes = GpakPackage::pack(gpak_in);
    if (!gpak_bytes) return 1;
    auto pkg = GpakPackage::open_from_memory(std::move(*gpak_bytes));
    if (!pkg) return 1;

    if (auto r = engine.boot_gpak(std::move(*pkg)); !r) {
        std::fprintf(stderr, "boot_gpak failed\n");
        return 1;
    }

    engine.physics().create_body(physics::BodyDesc{
        EntityId::null(), physics::ShapeType::Box, physics::MotionType::Static,
        {0.0f, -0.5f, 0.0f}, Quat::identity(), {50.0f, 0.5f, 50.0f}, 0.0f, 0.2f});
    engine.physics().create_body(physics::BodyDesc{
        EntityId::null(), physics::ShapeType::Box, physics::MotionType::Dynamic,
        {0.0f, 5.0f, 0.0f}, Quat::identity(), {0.5f, 0.5f, 0.5f}, 1.0f, 0.3f});
    engine.audio().create_emitter(audio::SoundEmitterDesc{
        {2.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f}});

#if MOONLITE_HAS_FORGE_LIB
    forge::HotReloadWsClient ws_hot_reload;
    if (hot_reload_port > 0) {
        (void)ws_hot_reload.connect("127.0.0.1", hot_reload_port);
    }
#else
    (void)hot_reload_port;
#endif

    for (int f = 0; f < max_frames && host->poll_events(); ++f) {
#if MOONLITE_HAS_FORGE_LIB
        if (hot_reload_port > 0) {
            (void)ws_hot_reload.poll_and_apply(engine);
        }
#endif
        engine.tick(1.0 / 60.0);
    }

    (void)engine.simulate_device_lost();

    const auto& rstats = engine.renderer().last_stats();
    std::printf(
        "MoonLite Vertical Slice OK:\n"
        "  Host               : %.*s\n"
        "  WebGPU Adapter     : %s (active=%d, gpu_exec=%d)\n"
        "  Jolt Physics       : %d\n"
        "  ECS alive entities : %zu\n"
        "  Visible indirect   : %u\n"
        "  Executed RG passes : %u (culled: %u)\n"
        "  RHI device gen     : %u\n"
        "  Audio ring samples : %zu\n",
        static_cast<int>(host->host_name().size()), host->host_name().data(),
        engine.rhi().capabilities().adapter_name.c_str(),
        engine.rhi().has_webgpu_device() ? 1 : 0,
        rstats.gpu_executed ? 1 : 0,
        engine.physics().using_jolt() ? 1 : 0,
        engine.world().alive_count(),
        rstats.visible_instances,
        rstats.executed_passes,
        rstats.culled_passes,
        engine.rhi().stats().device_generation,
        engine.audio().output_ring().readable());
    return 0;
#endif
}
