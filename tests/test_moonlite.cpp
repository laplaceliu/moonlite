#include "moonlite/anim/animator.hpp"
#include "moonlite/audio/ogg_opus.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/core/job_system.hpp"
#include "moonlite/core/main_loop.hpp"
#include "moonlite/core/memory.hpp"
#include "moonlite/core/profiler.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/navmesh/navmesh.hpp"
#include "moonlite/net/net.hpp"
#include "moonlite/platform/host_protocol.hpp"
#include "moonlite/render/font_atlas.hpp"
#include "moonlite/render/generated_shaders.hpp"
#include "moonlite/render/generated_webgl2_shaders.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/render/mesh_asset.hpp"
#include "moonlite/render/outdoor_systems.hpp"
#include "moonlite/runtime/engine.hpp"
#include "moonlite/script/buffer_protocol.hpp"
#include "moonlite/script/dap_server.hpp"
#include "moonlite/script/luau_trampoline.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/ui/profiler_panel.hpp"
#include "moonlite/ui/ui_context.hpp"
#include "moonlite/vfs/gpak.hpp"
#include "moonlite/vfs/http_range.hpp"
#include "moonlite/vfs/vfs.hpp"

#if MOONLITE_HAS_FORGE_LIB
#include "asset_importer.hpp"
#if defined(MOONLITE_HAS_EDITOR_HARNESS) && MOONLITE_HAS_EDITOR_HARNESS
#include "editor_app.hpp"
#endif
#include "hot_reload_ws.hpp"
#include "ktx2_encoder.hpp"
#include "project_scaffold.hpp"
#include "scene_editor.hpp"
#endif

#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
#include <SDL3/SDL.h>
#endif

#include <lua.h>
#include <lualib.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <span>
#include <thread>
#include <vector>

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
// KTX2 offline encoding moved into the native-only Forge asset pipeline (Phase 0).
moonlite::Result<std::vector<std::byte>> test_pack_ktx(
    uint32_t width, uint32_t height, std::span<const uint8_t> rgba,
    bool generate_mips = true, bool use_zstd = true,
    moonlite::render::Ktx2Compression compression = moonlite::render::Ktx2Compression::None) noexcept {
#if MOONLITE_HAS_FORGE_LIB
    return moonlite::forge::pack_rgba8_offline(width, height, rgba, generate_mips, use_zstd, compression);
#else
    (void)width; (void)height; (void)rgba; (void)generate_mips; (void)use_zstd; (void)compression;
    return moonlite::make_error(moonlite::ErrorCode::UnsupportedVersion,
                                "forge KTX2 encoder unavailable in this build");
#endif
}
} // namespace

namespace {

int g_failures = 0;

#define ML_CHECK(cond)                                                                             \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "CHECK FAILED [%s:%d]: %s\n", __FILE__, __LINE__, #cond);         \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (false)

// RAII tracker for trampoline longjmp destruction verification
struct RaiiCounter {
    int* count{nullptr};
    std::vector<int> heap_buf;
    explicit RaiiCounter(int* c) noexcept : count(c), heap_buf(16, 42) {}
    ~RaiiCounter() noexcept {
        if (count) ++(*count);
    }
};

int g_raii_destroyed = 0;

moonlite::script::BindResult inner_raii_error(lua_State* /*L*/) noexcept {
    RaiiCounter guard(&g_raii_destroyed);
    return std::unexpected("intentional inner error");
}

void test_core_and_blake3() {
    using namespace moonlite;
    // Official BLAKE3-256 vector for empty input ""
    const Hash256 empty_h = blake3_256(std::span<const std::byte>{});
    const uint8_t expected[32] = {
        0xaf, 0x13, 0x49, 0xb9, 0xf5, 0xf9, 0xa1, 0xa6,
        0xa0, 0x40, 0x4d, 0xea, 0x36, 0xdc, 0xc9, 0x49,
        0x9b, 0xcb, 0x25, 0xc9, 0xad, 0xc1, 0x12, 0xb7,
        0xcc, 0x9a, 0x93, 0xca, 0xe4, 0x1f, 0x32, 0x62,
    };
    ML_CHECK(std::memcmp(empty_h.data(), expected, 32) == 0);

    // 4-tier Memory
    MemorySubsystem mem(4096, 2048, 4);
    void* f1 = mem.frame().allocate(128, 64);
    ML_CHECK(f1 != nullptr);
    ML_CHECK((reinterpret_cast<uintptr_t>(f1) & 63u) == 0u);
    mem.frame().reset();
    ML_CHECK(mem.frame().used_bytes() == 0);

    void* c1 = mem.slab().acquire_chunk();
    ML_CHECK(c1 != nullptr);
    ML_CHECK((reinterpret_cast<uintptr_t>(c1) & 63u) == 0u);
    mem.slab().release_chunk(c1);

    // TaskGraph
    TaskGraph tg;
    int counter = 0;
    const auto t0 = tg.add_task("step0", [&]() -> Result<TaskState> {
        ++counter;
        return TaskState::Completed;
    });
    const auto t1 = tg.add_task("step1", [&]() -> Result<TaskState> {
        ++counter;
        return TaskState::Completed;
    }, {t0});
    tg.tick();
    ML_CHECK(tg.state(t0) == TaskState::Completed);
    ML_CHECK(tg.state(t1) == TaskState::Completed);
    ML_CHECK(counter == 2);

    // FixedStepLoop spiral-of-death clamp
    FixedStepLoop loop;
    uint32_t fixed_calls = 0;
    const FrameTiming timing = loop.step(5.0, [&](double) { ++fixed_calls; }, [&](double) {});
    ML_CHECK(timing.clamped_dt_seconds <= 0.100001);
    ML_CHECK(fixed_calls == 4);
}

void test_ecs_and_quarantine() {
    using namespace moonlite;
    EcsWorld world;

    // Basic ECS + Archetype migration
    const EntityId e = world.spawn();
    ML_CHECK(world.is_alive(e));
    ML_CHECK(world.add_component(e, Transform{{1, 2, 3}, Quat::identity(), {1, 1, 1}, 1}));
    ML_CHECK(world.add_component(e, Velocity{{4, 5, 6}, {}}));
    ML_CHECK(world.try_get<Transform>(e)->position.y == 2.0f);
    ML_CHECK(world.remove_component<Velocity>(e));
    ML_CHECK(world.try_get<Velocity>(e) == nullptr);
    ML_CHECK(world.destroy(e));
    ML_CHECK(!world.is_alive(e));

    // Stress test: 4095 reuses -> slot quarantine (ecs_luau_binding.md §1.1 & §5)
    EcsWorld qworld;
    EntityId first = qworld.spawn();
    const uint32_t target_slot = first.index;
    ML_CHECK(first.gen == 1);
    EntityId cur = first;
    for (uint32_t gen = 1; gen < EntityId::kMaxGen; ++gen) {
        ML_CHECK(qworld.destroy(cur));
        ML_CHECK(!qworld.is_alive(first));
        cur = qworld.spawn();
        ML_CHECK(cur.index == target_slot);
        ML_CHECK(cur.gen == gen + 1);
    }
    ML_CHECK(cur.gen == 4095);
    ML_CHECK(qworld.destroy(cur));
    ML_CHECK(qworld.is_quarantined(target_slot));
    ML_CHECK(qworld.quarantined_count() == 1);

    const EntityId next = qworld.spawn();
    ML_CHECK(next.index != target_slot);
    ML_CHECK(!qworld.is_alive(first));
    ML_CHECK(!qworld.is_alive(cur));

    // Hierarchical TransformSystem
    EcsWorld hworld;
    const EntityId parent = hworld.spawn();
    const EntityId child = hworld.spawn();
    hworld.add_component(parent, Transform{{10, 0, 0}, Quat::identity(), {1, 1, 1}, 1});
    hworld.add_component(parent, WorldTransform{});
    hworld.add_component(child, Transform{{5, 0, 0}, Quat::identity(), {1, 1, 1}, 1});
    hworld.add_component(child, WorldTransform{});
    hworld.add_component(child, Parent{parent, 1, 0});
    TransformSystem ts;
    ts.update(hworld);
    const auto* cwt = hworld.try_get<WorldTransform>(child);
    ML_CHECK(cwt != nullptr && std::abs(cwt->matrix.m[12] - 15.0f) < 1e-4f);
}

void test_luau_trampoline_and_resources() {
    using namespace moonlite;
    EcsWorld world;
    Vfs vfs;
    rhi::RhiDevice rhi;
    script::LuauVm vm(world, vfs);
    vm.set_mesh_pool(&rhi);
    ML_CHECK(vm.initialize().has_value());

    // Register RAII error function on a test global via raw_state
    g_raii_destroyed = 0;
    lua_State* L = vm.raw_state();
    lua_setreadonly(L, LUA_GLOBALSINDEX, 0);
    lua_pushcfunction(L, script::luau_trampoline<inner_raii_error>, "test_raii_err");
    lua_setglobal(L, "test_raii_err");
    lua_setreadonly(L, LUA_GLOBALSINDEX, 1);

    auto res = vm.exec_source("local ok, err = pcall(test_raii_err)\nassert(not ok)", "raii_test");
    ML_CHECK(res.has_value());
    ML_CHECK(g_raii_destroyed == 1);

    // Resource handle explicit :destroy() and weak-ref GC safety
    const auto tex = rhi.create_texture(rhi::TextureDesc{"TestTex", 64, 64});
    ML_CHECK(rhi.is_texture_alive(tex));
    lua_setreadonly(L, LUA_GLOBALSINDEX, 0);
    vm.push_resource_handle(L, &rhi, tex.id, script::UserdataTag::MeshHandle);
    lua_setglobal(L, "test_tex");
    lua_setreadonly(L, LUA_GLOBALSINDEX, 1);

    auto dres = vm.exec_source("assert(test_tex:is_alive())\ntest_tex:destroy()\nassert(not test_tex:is_alive())", "res_destroy");
    ML_CHECK(dres.has_value());
    ML_CHECK(!rhi.is_texture_alive(tex));
}

void test_luau_sandbox_isolation_and_rollback() {
    using namespace moonlite;
    EcsWorld world;
    Vfs vfs;
    script::LuauSandboxConfig cfg;
    cfg.default_cpu_deadline_ms = 2.0;
    cfg.interrupt_sample_interval = 128;
    script::LuauVm vm(world, vfs, cfg);
    ML_CHECK(vm.initialize().has_value());

    // 1. Sandbox globals verification
    auto sbox = vm.exec_source(
        "assert(loadstring == nil)\n"
        "assert(io == nil)\n"
        "assert(type(debug.traceback) == 'function')\n",
        "sandbox_check");
    ML_CHECK(sbox.has_value());

    // 2. Deferred structural command rollback on runtime error (ecs_luau_binding.md §3.5)
    auto rb = vm.exec_source(
        "local e = moonlite.spawn()\n"
        "moonlite.add_transform(e, vector.create(1, 2, 3))\n"
        "error('boom')\n",
        "rollback_test");
    ML_CHECK(!rb.has_value());
    world.flush_commands();
    ML_CHECK(world.alive_count() == 0);

    // 3. Adversarial sticky interrupt: `while true do pcall(busy) end` must abort < 5ms after deadline
    const auto t0 = std::chrono::steady_clock::now();
    auto inf = vm.exec_source(
        "local function busy() local x = 0 for i = 1, 10000 do x += i end end\n"
        "while true do pcall(busy) end\n",
        "infinite_pcall",
        0,
        2.0);
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    ML_CHECK(!inf.has_value());
    ML_CHECK(inf.error().code == ErrorCode::ScriptTimeout);
    ML_CHECK(elapsed_ms < 25.0);

    // Main loop recovers cleanly after interrupt fuse
    auto after = vm.exec_source("local e = moonlite.spawn() moonlite.add_transform(e, vector.create(9, 8, 7))", "recover");
    ML_CHECK(after.has_value());
    world.flush_commands();
    ML_CHECK(world.alive_count() == 1);

    // 4. Per-memcat Mod isolation (ecs_luau_binding.md §3.1 & §5)
    vm.set_memcat_limit(1, 256 * 1024); // 256 KB mod cap
    auto mod_oom = vm.exec_source(
        "local t = {}\n"
        "for i = 1, 50000 do t[i] = {i, i + 1, i + 2, i + 3} end\n",
        "mod_oom",
        1,
        100.0);
    ML_CHECK(!mod_oom.has_value());
    ML_CHECK(mod_oom.error().code == ErrorCode::ScriptMemoryLimit);

    // Main gameplay script (memcat 0) still runs unaffected
    auto main_ok = vm.exec_source("local x = 1 + 2 assert(x == 3)", "main_ok", 0, 5.0);
    ML_CHECK(main_ok.has_value());
}

void test_buffer_protocol_and_steady_gc() {
    using namespace moonlite;
    EcsWorld world;
    Vfs vfs;
    script::LuauVm vm(world, vfs);
    ML_CHECK(vm.initialize().has_value());

    const char* kScript = R"(
local M = {}
local ents = {}
local buf = buffer.create(16 + 16 * 48)
local rev = buffer.create(16 + 2 * 48) -- deliberately smaller to test truncated flag

function M.on_init()
    for i = 1, 4 do
        local e = moonlite.spawn()
        moonlite.add_transform(e, vector.create(0, 0, 0))
        ents[i] = e
    end
end

function M.on_update(dt)
    buffer.writeu32(buf, 0, 0x4D4C0100)
    buffer.writeu32(buf, 4, 4)
    buffer.writeu32(buf, 8, 1)
    buffer.writeu32(buf, 12, 0)
    for i = 1, 4 do
        local off = 16 + (i - 1) * 48
        buffer.writeu32(buf, off + 0, moonlite.entity_bits(ents[i]))
        buffer.writeu32(buf, off + 4, 0)
        buffer.writef32(buf, off + 8, i * 10.0)
        buffer.writef32(buf, off + 12, 2.0)
        buffer.writef32(buf, off + 16, 3.0)
        buffer.writef32(buf, off + 20, 0.0)
        buffer.writef32(buf, off + 24, 0.0)
        buffer.writef32(buf, off + 28, 0.0)
        buffer.writef32(buf, off + 32, 0.0)
        buffer.writef32(buf, off + 36, 1.0)
    end
    -- Inject a NaN packet at slot 5 (count=5) and verify sanitization ignores it
    local nan_off = 16 + 4 * 48
    buffer.writeu32(buf, nan_off + 0, moonlite.entity_bits(ents[1]))
    buffer.writef32(buf, nan_off + 8, 0.0 / 0.0)
    moonlite.commit_transforms(buf, 5)

    local got = moonlite.read_transforms(rev, 10)
    assert(got == 2)
    assert(bit32.band(buffer.readu32(rev, 12), 1) == 1) -- kFlagTruncated set
end
return M
)";

    vfs.put_overlay_file("scripts/buf_mod.luau",
                         std::vector<std::byte>(reinterpret_cast<const std::byte*>(kScript),
                                                reinterpret_cast<const std::byte*>(kScript) + std::strlen(kScript)));
    ML_CHECK(vm.call_module_function("buf_mod", "on_init").has_value());
    world.flush_commands();
    ML_CHECK(world.alive_count() == 4);

    // Warm up once, then measure steady-state frame allocations (target: 0 B/frame)
    ML_CHECK(vm.call_module_function("buf_mod", "on_update", 0.016).has_value());
    vm.reset_frame_alloc_stats();
    ML_CHECK(vm.call_module_function("buf_mod", "on_update", 0.016).has_value());
    ML_CHECK(vm.alloc_stats().frame_alloc_bytes == 0);

    // Hot reload test preserving `persistent`
    ML_CHECK(vm.exec_source("persistent.hp = 777", "set_p").has_value());
    const char* kReloaded = "local M = {} function M.check() assert(persistent.hp == 777) end return M";
    vfs.put_overlay_file("scripts/reload_mod.luau",
                         std::vector<std::byte>(reinterpret_cast<const std::byte*>(kReloaded),
                                                reinterpret_cast<const std::byte*>(kReloaded) + std::strlen(kReloaded)));
    ML_CHECK(vm.hot_reload_module("reload_mod").has_value());
    ML_CHECK(vm.call_module_function("reload_mod", "check").has_value());
}

void test_gpak_rendergraph_physics_anim_audio() {
    using namespace moonlite;

    // 1. .gpak + BLAKE3 tamper detection
    GpakBuildInput in;
    in.manifest.entry_module = "main";
    const std::string payload = "hello moonlite";
    in.chunks.push_back({"data/hello.txt", ChunkPriority::Essential,
                         std::vector<std::byte>(reinterpret_cast<const std::byte*>(payload.data()),
                                                reinterpret_cast<const std::byte*>(payload.data() + payload.size()))});
    auto packed = GpakPackage::pack(in);
    ML_CHECK(packed.has_value());
    auto pkg = GpakPackage::open_from_memory(*packed);
    ML_CHECK(pkg.has_value());
    ML_CHECK(pkg->verify_all().has_value());

    // Tamper 1 byte at the end of payload
    auto tampered = *packed;
    tampered.back() = static_cast<std::byte>(uint8_t(tampered.back()) ^ 0xFFu);
    auto bad_pkg = GpakPackage::open_from_memory(tampered);
    ML_CHECK(bad_pkg.has_value());
    ML_CHECK(!bad_pkg->verify_all().has_value());

    // 2. RenderGraph dead-pass culling + transient aliasing
    rhi::RhiDevice rhi;
    rhi::RenderGraph rg;
    const auto a = rg.create_transient_texture({"A", 1280, 720, rhi::TextureFormat::RGBA16Float});
    const auto b = rg.create_transient_texture({"B", 1280, 720, rhi::TextureFormat::RGBA16Float});
    const auto dead = rg.create_transient_texture({"Dead", 512, 512, rhi::TextureFormat::RGBA8Unorm});
    const auto bb = rg.import_backbuffer("Backbuffer", 1280, 720);
    rg.add_pass("PassA", {}, {a}, [] {});
    rg.add_pass("PassDead", {}, {dead}, [] {});
    rg.add_pass("PassB", {a}, {b}, [] {});
    rg.add_pass("Present", {b}, {bb}, [] {});
    const auto compiled = rg.compile(rhi);
    ML_CHECK(compiled.culled_passes == 1);
    ML_CHECK(compiled.execution_order.size() == 3);

    // 3. Real JoltPhysics simulation + batch raycast + overlap + sweep + CharacterVirtual
    {
        JobSystem jobs(2);
        physics::PhysicsWorld phys(&jobs);
        ML_CHECK(phys.using_jolt());
        phys.create_body({EntityId::null(), physics::ShapeType::Box, physics::MotionType::Static,
                          {0, -0.5f, 0}, Quat::identity(), {20, 0.5f, 20}, 0, 0});
        phys.create_body({EntityId::null(), physics::ShapeType::Box, physics::MotionType::Static,
                          {0, 0, -5}, Quat::identity(), {1, 1, 1}, 0, 0});
        const EntityId dyn_e = EntityId{1, 1};
        (void)dyn_e;
        const uint32_t dyn_b = phys.create_body({EntityId::null(), physics::ShapeType::Sphere, physics::MotionType::Dynamic,
                                                 {3, 4, 0}, Quat::identity(), {0.5f, 0.5f, 0.5f}, 1.0f, 0.2f});
        const float start_y = phys.get_position(dyn_b).y;
        for (int s = 0; s < 30; ++s) phys.step(1.0f / 60.0f, &jobs);
        ML_CHECK(phys.get_position(dyn_b).y < start_y);

        physics::RayQuery rq[4];
        for (auto& q : rq) q = {Ray{{0, 0.5f, 0}, {0, 0, -1}}, 50.0f};
        physics::RaycastHit hits[4];
        phys.raycast_batch(rq, hits, &jobs);
        ML_CHECK(hits[0].hit && std::abs(hits[0].distance - 4.0f) < 0.1f);

        uint32_t overlap_ids[8]{};
        const uint32_t ov_count = phys.overlap_sphere({{0, 0, -5}, 2.0f}, overlap_ids);
        ML_CHECK(ov_count >= 1);

        physics::SweepQuery sq[1]{{ {0, 0.5f, 0}, {0, 0, -1}, 0.5f, 20.0f }};
        physics::RaycastHit sh[1];
        phys.sweep_batch(sq, sh);
        ML_CHECK(sh[0].hit && sh[0].distance < 4.0f);

        physics::CharacterVirtual ch;
        ch.update_in_world(phys, 0.5f, {2.0f, 0.0f, 0.0f}, -9.81f);
        ML_CHECK(ch.grounded);
    }

    // 4. Animation serialize & evaluate
    anim::Skeleton skel;
    skel.joints.push_back({"root", -1, Mat4::identity()});
    anim::AnimationClip clip;
    clip.duration = 1.0f;
    anim::BoneTrack tr;
    tr.bone_index = 0;
    tr.translations = {{0.0f, {0, 0, 0}}, {1.0f, {10, 0, 0}}};
    tr.rotations = {{0.0f, 0, 0, 0, 32767}};
    clip.tracks.push_back(tr);
    auto anim_bytes = anim::AnimationClip::serialize(clip);
    ML_CHECK(anim_bytes.has_value());
    auto clip2 = anim::AnimationClip::deserialize(*anim_bytes);
    ML_CHECK(clip2.has_value());
    Mat4 skin[1];
    clip2->evaluate(skel, 0.5f, skin);
    ML_CHECK(std::abs(skin[0].m[12] - 5.0f) < 1e-3f);

    // 5. Audio spatial + SPSC ring
    audio::AudioEngine aud(48000);
    aud.create_emitter({{2, 0, 0}, {0, 0, 1}});
    float mix[256];
    aud.mix_and_submit(mix);
    ML_CHECK(aud.output_ring().readable() == 256);
}

void test_real_webgpu_slang_forward_plus() {
    using namespace moonlite;
    rhi::RhiDevice rhi;
    if (auto init_res = rhi.initialize_webgpu(); !init_res) {
        std::fprintf(stderr, "Skipping WebGPU GPU execution test (no adapter): %.*s\n",
                     static_cast<int>(init_res.error().message.size()), init_res.error().message.data());
        return;
    }
    ML_CHECK(rhi.has_webgpu_device());

    EcsWorld world;
    const EntityId cube = world.spawn();
    world.add_component(cube, Transform{{0.0f, 0.0f, 0.0f}, Quat::identity(), {1.5f, 1.5f, 1.5f}, 1});
    world.add_component(cube, WorldTransform{});
    world.add_component(cube, MeshRenderer{1, 1, 1});

    TransformSystem transforms;
    transforms.update(world);

    render::ForwardPlusRenderer renderer;
    ML_CHECK(renderer.initialize(rhi, false).has_value());

    rhi::RenderGraph rg;
    render::CameraState cam;
    cam.position = {0.0f, 1.2f, 3.2f};
    cam.target = {0.0f, 0.0f, 0.0f};
    cam.aspect = 1.0f;

    const render::PointLight lights[1] = {
        {{1.5f, 2.0f, 2.0f}, 15.0f, {1.0f, 0.9f, 0.8f}, 6.0f, {0.0f, -1.0f, 0.0f}, 0.0f, 0.0f, false},
    };
    renderer.build_and_render(rhi, rg, world, transforms, cam, lights, 64, 64);
    ML_CHECK(renderer.last_stats().gpu_executed);

    // Readback GPU-generated DrawIndexedIndirectCommand written by gpu_cull.slang compute shader
    auto ind_bytes = rhi.readback_buffer(renderer.indirect_gpu_buffer(), 0, sizeof(rhi::DrawIndexedIndirectCommand));
    ML_CHECK(ind_bytes.has_value());
    rhi::DrawIndexedIndirectCommand gpu_cmd{};
    std::memcpy(&gpu_cmd, ind_bytes->data(), sizeof(gpu_cmd));
    ML_CHECK(gpu_cmd.index_count == 36);
    ML_CHECK(gpu_cmd.instance_count == 1);

    // Readback offscreen rendered RGBA8 pixels from pbr_forward.slang (PBR + IBL + ACES)
    auto pixels = rhi.readback_texture_rgba8(renderer.offscreen_color_target());
    ML_CHECK(pixels.has_value());
    ML_CHECK(pixels->size() == 64 * 64 * 4);
    // Center pixel (32, 32) should have lit PBR cube color (distinct from dark clear color)
    const size_t mid = (32 * 64 + 32) * 4;
    ML_CHECK((*pixels)[mid + 0] > 30 || (*pixels)[mid + 1] > 30 || (*pixels)[mid + 2] > 30);

    // GPU Object-ID Picking test at center pixel (32, 32) should resolve to `cube`
    const EntityId picked = renderer.pick_entity_at(rhi, 32, 32);
    ML_CHECK(picked == cube);

    // Progressive KTX2 low-mip-first upload via RhiUploadQueue
    std::vector<uint8_t> ktx_px(16 * 16 * 4, 200);
    auto packed_ktx = test_pack_ktx(16, 16, ktx_px, true, true);
    ML_CHECK(packed_ktx.has_value());
    auto parsed_ktx = render::Ktx2Texture::parse(*packed_ktx);
    ML_CHECK(parsed_ktx.has_value());
    const uint32_t tex_id = renderer.register_ktx2_texture(rhi, *parsed_ktx);
    ML_CHECK(tex_id > 0);
    (void)renderer.flush_uploads(rhi, 10.0);

    // Multi-workgroup (>64) GPU culling race-free verification (85 visible entities across 2 compute workgroups)
    for (int i = 0; i < 84; ++i) {
        const EntityId e = world.spawn();
        const float fx = float((i % 9) - 4) * 0.3f;
        const float fy = float((i / 9) - 4) * 0.25f;
        world.add_component(e, Transform{{fx, fy, -1.0f}, Quat::identity(), {0.2f, 0.2f, 0.2f}, 1});
        world.add_component(e, WorldTransform{});
        world.add_component(e, MeshRenderer{1, 1, 1});
    }
    transforms.update(world);
    renderer.queue_ui_rect(4.0f, 4.0f, 24.0f, 8.0f, 0.2f, 0.8f, 0.4f, 1.0f);
    renderer.queue_ui_text(8.0f, 16.0f, 1.0f, "MOONLITE", 1.0f, 1.0f, 1.0f, 1.0f);
    renderer.build_and_render(rhi, rg, world, transforms, cam, lights, 64, 64);
    ML_CHECK(renderer.last_stats().executed_passes == 7);
    auto multi_ind = rhi.readback_buffer(renderer.indirect_gpu_buffer(), 0, sizeof(rhi::DrawIndexedIndirectCommand));
    ML_CHECK(multi_ind.has_value());
    rhi::DrawIndexedIndirectCommand multi_cmd{};
    std::memcpy(&multi_cmd, multi_ind->data(), sizeof(multi_cmd));
    ML_CHECK(multi_cmd.instance_count == 85);

    // GPU Compute Particles, Swarm (512 Boids), Bullet-Hell + GPU-side coarse collision readback, SSR & Visualizer
    renderer.particles().emit_burst({0.0f, 1.0f, 0.0f}, 512, {2.5f, 0.9f, 0.2f}, 2.0f, 8.0f);
    renderer.swarm().spawn_wave(rhi, 512, {0.0f, 0.35f, -4.0f}, 10.0f, 6.0f, 30.0f, {2.5f, 0.2f, 0.2f});
    // Emit a bullet directly aimed at player (0,0.5,0) to verify GPU atomic collision detection
    renderer.bullets().emit_bullet({0.0f, 0.5f, 0.0f}, {0.0f, 0.0f, 0.0f}, {2.0f, 0.2f, 2.0f}, 0.0f, 0.5f, 2.0f);
    renderer.bullets().emit_spiral_ring({0.0f, 0.5f, -5.0f}, 24, 0.0f, 8.0f, {0.3f, 2.2f, 3.0f}, true);

    uint32_t gpu_bullet_hits = 0;
    renderer.set_hdr_overlay_callback([&](rhi::RhiDevice& dev, rhi::RhiTextureHandle hdr, rhi::RhiTextureHandle depth,
                                          const Mat4& vp, const Vec3& right, const Vec3& up) {
        renderer.swarm().step_and_render(dev, hdr, depth, vp, cam.position, {0, 0.5f, 0}, {0.4f, 0.8f, 0.3f},
                                         -20.0f, 20.0f, -20.0f, 20.0f, {}, 0.0f, 5.0f, 0u, 0.016f);
        renderer.particles().step_and_render(dev, hdr, depth, vp, right, up, 0.016f);
        gpu_bullet_hits = renderer.bullets().step_and_render(dev, hdr, depth, vp, right, up,
                                                             {0.0f, 0.5f, 0.0f}, 0.6f, false, {},
                                                             30.0f, 30.0f, 0.016f, true);
    });
    render::SceneFxState fx{};
    fx.ssr_strength = 0.85f;
    fx.chromatic_aberration = 0.35f;
    fx.shockwave_radius = 0.3f;
    fx.shockwave_strength = 0.8f;
    fx.debug_view = render::RenderDebugView::Final;
    renderer.set_scene_fx(fx);
    renderer.build_and_render(rhi, rg, world, transforms, cam, lights, 64, 64);
    ML_CHECK(gpu_bullet_hits >= 1u);
    ML_CHECK(renderer.swarm().alive_count() == 512u);

    // Switch Render Pass Visualizer to Wireframe & Normal modes
    fx.debug_view = render::RenderDebugView::Wireframe;
    renderer.set_scene_fx(fx);
    renderer.build_and_render(rhi, rg, world, transforms, cam, lights, 64, 64);
    fx.debug_view = render::RenderDebugView::Final;
    renderer.set_scene_fx(fx);
    renderer.set_hdr_overlay_callback({});

    // Real WebGPU device.lost recovery test: rebuilds adapter, device, buffers, and pipelines, then re-renders!
    ML_CHECK(rhi.handle_device_lost().has_value());
    ML_CHECK(rhi.stats().device_generation == 2);
    renderer.build_and_render(rhi, rg, world, transforms, cam, lights, 64, 64);
    auto pixels2 = rhi.readback_texture_rgba8(renderer.offscreen_color_target());
    ML_CHECK(pixels2.has_value());
    ML_CHECK((*pixels2)[mid + 0] > 30 || (*pixels2)[mid + 1] > 30 || (*pixels2)[mid + 2] > 30);

    // M1-c: shader hot reload rebuilds the pipelines that consume the overridden WGSL
    ML_CHECK(!renderer.has_shader_override("pbr_forward"));
    ML_CHECK(!renderer.reload_shader(rhi, "not_a_shader", "@vertex fn vs_main() {}"));
    ML_CHECK(!renderer.reload_shader(rhi, "pbr_forward", ""));

    // A comment-only edit changes the pipeline state hash, so this really recompiles the shader
    const std::string patched = std::string(render::shaders::kPbrForwardWgsl) + "\n// hot reload\n";
    const auto sh0 = std::chrono::steady_clock::now();
    ML_CHECK(renderer.reload_shader(rhi, "pbr_forward", patched));
    const double shader_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - sh0).count();
    std::printf("  Shader hot reload   : %.2f ms (target < 200 ms)\n", shader_ms);
    ML_CHECK(shader_ms < 200.0);
    ML_CHECK(renderer.has_shader_override("pbr_forward"));
    ML_CHECK(renderer.shader_override_count() == 1);

    // A broken edit must roll back to the last good source instead of wedging the renderer
    ML_CHECK(!renderer.reload_shader(rhi, "pbr_forward", "this is definitely not wgsl"));
    ML_CHECK(renderer.has_shader_override("pbr_forward"));
    renderer.build_and_render(rhi, rg, world, transforms, cam, lights, 64, 64);
    auto pixels3 = rhi.readback_texture_rgba8(renderer.offscreen_color_target());
    ML_CHECK(pixels3.has_value());
    ML_CHECK((*pixels3)[mid + 0] > 30 || (*pixels3)[mid + 1] > 30 || (*pixels3)[mid + 2] > 30);

    renderer.clear_shader_overrides();
    ML_CHECK(renderer.shader_override_count() == 0);
}

#if MOONLITE_HAS_FORGE_LIB
void test_forge_gltf_and_websocket_hot_reload() {
    using namespace moonlite;

    const auto tmp_dir = std::filesystem::temp_directory_path() / "moonlite_forge_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir / "scripts", ec);

    // 1. glTF -> .mesh / .anim / .ktx2 pipeline test
    // Buffer: 3 positions (36B) + 3 normals (36B) + 3 indices u16 (6B + 2B pad = 8B) + 2 times (8B) + 2 vec3 trans (24B) + 2 quat rot (32B) = 144 bytes
    struct GltfBin {
        float pos[9]{0,0,0, 1,0,0, 0,1,0};
        float nrm[9]{0,0,1, 0,0,1, 0,0,1};
        uint16_t idx[4]{0, 1, 2, 0};
        float times[2]{0.0f, 1.0f};
        float trans[6]{0,0,0, 4,0,0};
        float rot[8]{0,0,0,1, 0,0,0,1};
    } bin;
    static_assert(sizeof(GltfBin) == 144);

    // Base64 encode 144 bytes (exact multiple of 3 -> 192 chars, no padding)
    auto b64 = [](const uint8_t* p, size_t n) {
        static constexpr char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string s;
        for (size_t i = 0; i < n; i += 3) {
            uint32_t v = (uint32_t(p[i]) << 16) | (uint32_t(p[i+1]) << 8) | uint32_t(p[i+2]);
            s.push_back(T[(v >> 18) & 63]); s.push_back(T[(v >> 12) & 63]);
            s.push_back(T[(v >> 6) & 63]);  s.push_back(T[v & 63]);
        }
        return s;
    };
    const std::string bin_b64 = b64(reinterpret_cast<const uint8_t*>(&bin), sizeof(bin));

    const std::string gltf_json = R"({
  "asset": { "version": "2.0" },
  "buffers": [{ "uri": "data:application/octet-stream;base64,)" + bin_b64 + R"(", "byteLength": 144 }],
  "bufferViews": [
    { "buffer": 0, "byteOffset": 0,   "byteLength": 36 },
    { "buffer": 0, "byteOffset": 36,  "byteLength": 36 },
    { "buffer": 0, "byteOffset": 72,  "byteLength": 6 },
    { "buffer": 0, "byteOffset": 80,  "byteLength": 8 },
    { "buffer": 0, "byteOffset": 88,  "byteLength": 24 },
    { "buffer": 0, "byteOffset": 112, "byteLength": 32 }
  ],
  "accessors": [
    { "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0,0,0], "max": [1,1,0] },
    { "bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3" },
    { "bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR" },
    { "bufferView": 3, "componentType": 5126, "count": 2, "type": "SCALAR" },
    { "bufferView": 4, "componentType": 5126, "count": 2, "type": "VEC3" },
    { "bufferView": 5, "componentType": 5126, "count": 2, "type": "VEC4" }
  ],
  "materials": [{ "name": "TestMat", "pbrMetallicRoughness": { "baseColorFactor": [0.8, 0.2, 0.1, 1.0] } }],
  "nodes": [{ "name": "Root", "mesh": 0 }],
  "meshes": [{ "name": "TriMesh", "primitives": [{ "attributes": { "POSITION": 0, "NORMAL": 1 }, "indices": 2, "material": 0 }] }],
  "animations": [{
    "name": "SlideAnim",
    "samplers": [
      { "input": 3, "output": 4 },
      { "input": 3, "output": 5 }
    ],
    "channels": [
      { "sampler": 0, "target": { "node": 0, "path": "translation" } },
      { "sampler": 1, "target": { "node": 0, "path": "rotation" } }
    ]
  }]
})";

    const auto gltf_path = tmp_dir / "tri.gltf";
    {
        std::FILE* f = std::fopen(gltf_path.string().c_str(), "wb");
        ML_CHECK(f != nullptr);
        std::fwrite(gltf_json.data(), 1, gltf_json.size(), f);
        std::fclose(f);
    }

    const auto out_dir = tmp_dir / "imported";
    auto imp = forge::import_gltf_to_dir(gltf_path.string(), out_dir.string());
    ML_CHECK(imp.has_value());
    ML_CHECK(imp->meshes_exported == 1);
    ML_CHECK(imp->animations_exported == 1);
    ML_CHECK(imp->textures_exported == 1);
    ML_CHECK(imp->materials_exported == 1);

    auto read_all = [](const std::filesystem::path& p) {
        std::FILE* f = std::fopen(p.string().c_str(), "rb");
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::rewind(f);
        std::vector<std::byte> b(static_cast<size_t>(sz));
        if (sz > 0) ML_CHECK(std::fread(b.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz));
        std::fclose(f);
        return b;
    };

    auto mesh_res = render::MeshAsset::deserialize(read_all(out_dir / "TriMesh.mesh"));
    ML_CHECK(mesh_res.has_value());
    ML_CHECK(mesh_res->vertices.size() == 3);
    ML_CHECK(mesh_res->indices.size() == 3);

    auto anim_res = anim::AnimationClip::deserialize(read_all(out_dir / "SlideAnim.anim"));
    ML_CHECK(anim_res.has_value());
    anim::Skeleton skel;
    skel.joints.push_back({"Root", -1, Mat4::identity()});
    Mat4 skin[1];
    anim_res->evaluate(skel, 0.5f, skin);
    ML_CHECK(std::abs(skin[0].m[12] - 2.0f) < 1e-2f);

    auto ktx_res = render::Ktx2Texture::parse(read_all(out_dir / "tex_0.ktx2"));
    ML_CHECK(ktx_res.has_value());
    ML_CHECK(ktx_res->pixel_width == 16 && ktx_res->levels.size() == 5);
    auto mip0 = ktx_res->decode_level_rgba8(0);
    ML_CHECK(mip0.has_value());
    ML_CHECK((*mip0)[0] == 204 && (*mip0)[1] == 51 && (*mip0)[2] == 26);

    // M3: glTF material exports .mat v2 with baseColor factors and fallback albedo texture path.
    auto mat_bytes = read_all(out_dir / "TestMat.mat");
    auto mat_doc = MaterialAssetDoc::deserialize(mat_bytes);
    ML_CHECK(mat_doc.has_value());
    if (mat_doc) {
        ML_CHECK(std::fabs(mat_doc->base_color[0] - 0.8f) < 1e-3f);
        ML_CHECK(std::fabs(mat_doc->base_color[1] - 0.2f) < 1e-3f);
        ML_CHECK(std::fabs(mat_doc->base_color[2] - 0.1f) < 1e-3f);
        ML_CHECK(mat_doc->albedo_ktx2_path == "tex_0.ktx2");
    }

    // M3: import-gltf --compress bc7 produces block-compressed KTX2 that still decodes.
    const auto out_bc7 = tmp_dir / "imported_bc7";
    auto imp_bc7 = forge::import_gltf_to_dir(gltf_path.string(), out_bc7.string(),
                                             render::Ktx2Compression::BC7);
    ML_CHECK(imp_bc7.has_value() && imp_bc7->textures_exported == 1);
    auto ktx_bc7_res = render::Ktx2Texture::parse(read_all(out_bc7 / "tex_0.ktx2"));
    ML_CHECK(ktx_bc7_res.has_value());
    if (ktx_bc7_res) {
        ML_CHECK(ktx_bc7_res->vk_format == render::Ktx2Texture::kVkFormatBC7UnormBlock);
        auto bc7_mip0 = ktx_bc7_res->decode_level_rgba8(0);
        ML_CHECK(bc7_mip0.has_value());
        if (bc7_mip0) {
            ML_CHECK(std::abs(int((*bc7_mip0)[0]) - 204) <= 8);
            ML_CHECK(std::abs(int((*bc7_mip0)[1]) - 51) <= 8);
            ML_CHECK(std::abs(int((*bc7_mip0)[2]) - 26) <= 8);
        }
    }

    // 2. Real RFC 6455 WebSocket Hot-Reload test (< 50 ms)
    const auto script_path = tmp_dir / "scripts" / "live.luau";
    {
        std::FILE* f = std::fopen(script_path.string().c_str(), "wb");
        const char* v1 = "local M = {} function M.on_init() persistent.val = 10 end function M.on_update() end return M";
        std::fwrite(v1, 1, std::strlen(v1), f);
        std::fclose(f);
    }

    forge::HotReloadWsServer ws_server;
    ML_CHECK(ws_server.start((tmp_dir / "scripts").string(), 0).has_value());
    const uint16_t port = ws_server.bound_port();

    platform::HeadlessPlatformHost host;
    EngineConfig ecfg;
    ecfg.enable_webgpu = false;
    MoonLiteEngine engine(host, ecfg);
    ML_CHECK(engine.initialize().has_value());
    engine.vfs().mount_host_root(tmp_dir.string());
    ML_CHECK(engine.luau().call_module_function("live", "on_init").has_value());

    forge::HotReloadWsClient ws_client;
    ML_CHECK(ws_client.connect("127.0.0.1", port).has_value());
    for (int i = 0; i < 20 && ws_server.client_count() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ML_CHECK(ws_server.client_count() == 1);

    // Modify script on disk (ensure mtime advances) and time WebSocket compile + push + apply
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    {
        std::FILE* f = std::fopen(script_path.string().c_str(), "wb");
        const char* v2 = "local M = {} function M.on_update() persistent.val = persistent.val + 5 end return M";
        std::fwrite(v2, 1, std::strlen(v2), f);
        std::fclose(f);
    }
    const auto hr0 = std::chrono::steady_clock::now();
    const uint32_t pushed = ws_server.poll_once_and_broadcast();
    ML_CHECK(pushed == 1);

    uint32_t applied = 0;
    for (int i = 0; i < 20 && applied == 0; ++i) {
        auto r = ws_client.poll_and_apply(engine);
        if (r && *r > 0) applied = *r;
        else std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const double hr_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - hr0).count();
    ML_CHECK(applied == 1);
    ML_CHECK(hr_ms < 50.0);
    ML_CHECK(engine.luau().call_module_function("live", "on_update").has_value());
    ML_CHECK(engine.luau().exec_source("assert(persistent.val == 15)", "check_ws_hr").has_value());

    ws_server.stop();

    // 3. Forge Publish (.gpak Zstd + FastCDC + SRI manifest) + SceneDocument + PlayModeSession + UndoHistory
    const auto pub_dir = tmp_dir / "publish_out";
    auto pub_res = forge::publish_gpak_bundle(tmp_dir.string(), pub_dir.string(), "live");
    ML_CHECK(pub_res.has_value());
    ML_CHECK(pub_res->gpak_chunks >= 1);
    ML_CHECK(pub_res->fastcdc_chunks >= 1);
    ML_CHECK(std::filesystem::exists(pub_res->gpak_path));
    ML_CHECK(std::filesystem::exists(pub_res->manifest_path));

    // FastCDC publish manifest drives delta-aware Range streaming with content-addressed caching.
    {
        const auto manifest_bytes = read_all(pub_res->manifest_path);
        const std::string manifest_json(reinterpret_cast<const char*>(manifest_bytes.data()),
                                        manifest_bytes.size());
        auto manifest = GpakPublishManifest::parse_json(manifest_json);
        ML_CHECK(manifest.has_value());
        if (manifest) {
            ML_CHECK(manifest->chunks.size() == pub_res->fastcdc_chunks);
            ML_CHECK(manifest->total_size == pub_res->total_bytes);
            ML_CHECK(manifest->gpak == "game.gpak");
            const std::string gpak_url = "file://" + pub_res->gpak_path;
            OpfsCacheBridge cdc_cache;
            auto sess1 = GpakStreamSession::open_published_url(gpak_url, manifest_json, &cdc_cache);
            ML_CHECK(sess1.has_value());
            if (sess1) {
                ML_CHECK(sess1->network_bytes_fetched() > 0);
                ML_CHECK(sess1->fetch_essential().has_value());
                ML_CHECK(cdc_cache.entry_count() > 0);
            }
            auto sess2 = GpakStreamSession::open_published_url(gpak_url, manifest_json, &cdc_cache);
            ML_CHECK(sess2.has_value());
            if (sess2) {
                ML_CHECK(sess2->network_bytes_fetched() == 0); // all chunks reused from cache
                ML_CHECK(sess2->fetch_essential().has_value());
            }
        }
    }

    EcsWorld ed_world;
    const EntityId ed_ent = ed_world.spawn();
    const Transform orig_t{{1.0f, 2.0f, 3.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1};
    const Transform moved_t{{9.0f, 2.0f, 3.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1};
    ed_world.add_component(ed_ent, orig_t);
    ed_world.add_component(ed_ent, MeshRenderer{1, 1, 1});

    forge::UndoHistory undo;
    undo.push_and_execute(std::make_unique<forge::SetTransformCommand>(ed_world, ed_ent, orig_t, moved_t));
    ML_CHECK(std::abs(ed_world.try_get<Transform>(ed_ent)->position.x - 9.0f) < 1e-4f);
    ML_CHECK(undo.undo());
    ML_CHECK(std::abs(ed_world.try_get<Transform>(ed_ent)->position.x - 1.0f) < 1e-4f);
    ML_CHECK(undo.redo());
    ML_CHECK(std::abs(ed_world.try_get<Transform>(ed_ent)->position.x - 9.0f) < 1e-4f);

    forge::PlayModeSession play;
    ML_CHECK(play.enter_play(ed_world));
    ed_world.try_get_mut<Transform>(ed_ent)->position.x = 42.0f;
    ML_CHECK(play.exit_play_rollback(ed_world));
    bool found_9 = false;
    ed_world.each<Transform>([&](EntityId, Transform& t) {
        if (std::abs(t.position.x - 9.0f) < 1e-4f) found_9 = true;
    });
    ML_CHECK(found_9);

    auto scene_doc = forge::SceneDocument::capture_from_world(ed_world, "TestScene");
    auto scene_bytes = scene_doc.serialize();
    ML_CHECK(scene_bytes.has_value());
    auto scene_dec = forge::SceneDocument::deserialize(*scene_bytes);
    ML_CHECK(scene_dec.has_value() && scene_dec->entities.size() == 1);

    std::filesystem::remove_all(tmp_dir, ec);
}

void test_m1_asset_hot_reload() {
    using namespace moonlite;
    std::printf("[Test] M1 full-asset hot reload (.luau/.scene/.mat over WebSocket, < 200 ms)...\n");

    // 1. Packet v2 round-trip for every asset kind
    const forge::HotReloadKind kinds[] = {
        forge::HotReloadKind::Script, forge::HotReloadKind::Scene,
        forge::HotReloadKind::Material, forge::HotReloadKind::Shader,
    };
    for (const auto kind : kinds) {
        forge::HotReloadPacket pkt;
        pkt.kind = kind;
        pkt.path = "assets/thing.bin";
        pkt.payload = {std::byte{1}, std::byte{2}, std::byte{3}};
        auto dec = forge::HotReloadPacket::decode(pkt.encode());
        ML_CHECK(dec.has_value());
        if (dec) {
            ML_CHECK(dec->kind == kind);
            ML_CHECK(dec->path == "assets/thing.bin");
            ML_CHECK(dec->payload.size() == 3);
        }
    }

    // 2. v1 frames ("MLHR" + module name + bytecode) still decode as Script packets
    {
        const std::string mod = "live";
        std::vector<std::byte> v1;
        auto push_u16 = [&](uint16_t v) {
            v1.push_back(static_cast<std::byte>(v & 0xFF));
            v1.push_back(static_cast<std::byte>((v >> 8) & 0xFF));
        };
        auto push_u32 = [&](uint32_t v) {
            for (int i = 0; i < 4; ++i) v1.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFF));
        };
        push_u32(forge::HotReloadPacket::kMagic);
        push_u16(static_cast<uint16_t>(mod.size()));
        for (const char c : mod) v1.push_back(static_cast<std::byte>(c));
        push_u32(2);
        v1.push_back(std::byte{0xAA});
        v1.push_back(std::byte{0xBB});

        auto dec = forge::HotReloadPacket::decode(v1);
        ML_CHECK(dec.has_value());
        if (dec) {
            ML_CHECK(dec->kind == forge::HotReloadKind::Script);
            ML_CHECK(dec->module_name() == "live");
            ML_CHECK(dec->bytecode().size() == 2);
        }
    }

    // 3. Live server -> engine round trip for script / scene / material
    const auto tmp_dir = std::filesystem::temp_directory_path() / "moonlite_m1_hotreload";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir / "scripts", ec);
    std::filesystem::create_directories(tmp_dir / "scenes", ec);
    std::filesystem::create_directories(tmp_dir / "materials", ec);

    auto write_text = [](const std::filesystem::path& p, std::string_view s) {
        std::FILE* f = std::fopen(p.string().c_str(), "wb");
        ML_CHECK(f != nullptr);
        if (!f) return;
        std::fwrite(s.data(), 1, s.size(), f);
        std::fclose(f);
    };
    auto write_bytes = [](const std::filesystem::path& p, std::span<const std::byte> b) {
        std::FILE* f = std::fopen(p.string().c_str(), "wb");
        ML_CHECK(f != nullptr);
        if (!f) return;
        if (!b.empty()) std::fwrite(b.data(), 1, b.size(), f);
        std::fclose(f);
    };

    const auto script_path = tmp_dir / "scripts" / "hr_game.luau";
    const auto scene_path = tmp_dir / "scenes" / "arena.scene";
    const auto mat_path = tmp_dir / "materials" / "steel.mat";

    write_text(script_path,
               "local M = {} function M.on_init() persistent.val = 1 end function M.on_update() end return M");

    SceneEntityTemplate floor_e{};
    floor_e.name = "Floor";
    floor_e.transform.position = {0.0f, -0.25f, 0.0f};
    SceneAsset scene_v1{};
    scene_v1.name = "Arena";
    scene_v1.entities = {floor_e};
    write_bytes(scene_path, scene_v1.serialize_binary());

    MaterialAssetDoc mat_v1{};
    mat_v1.name = "steel";
    mat_v1.base_color[0] = 0.2f;
    mat_v1.base_color[1] = 0.2f;
    mat_v1.base_color[2] = 0.2f;
    mat_v1.roughness = 0.3f;
    auto mat_v1_bytes = mat_v1.serialize();
    ML_CHECK(mat_v1_bytes.has_value());
    if (mat_v1_bytes) write_bytes(mat_path, *mat_v1_bytes);

    forge::HotReloadWsServer server;
    ML_CHECK(server.start(tmp_dir.string(), 0).has_value());

    platform::HeadlessPlatformHost host;
    EngineConfig ecfg;
    ecfg.enable_webgpu = false;
    MoonLiteEngine engine(host, ecfg);
    ML_CHECK(engine.initialize().has_value());
    engine.vfs().mount_host_root(tmp_dir.string());
    ML_CHECK(engine.luau().call_module_function("hr_game", "on_init").has_value());
    ML_CHECK(engine.load_scene_from_vfs("scenes/arena.scene", true));
    ML_CHECK(engine.scenes().scene_entity_count("Arena") == 1);
    const uint32_t mat_id = engine.materials().resolve("steel");
    ML_CHECK(mat_id >= MaterialRegistry::kFirstId);

    forge::HotReloadWsClient client;
    ML_CHECK(client.connect("127.0.0.1", server.bound_port()).has_value());
    for (int i = 0; i < 20 && server.client_count() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ML_CHECK(server.client_count() == 1);

    // Edit all three assets on disk, then time compile + push + apply
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    write_text(script_path,
               "local M = {} function M.on_update() persistent.val = persistent.val + 41 end return M");

    SceneEntityTemplate lamp_e{};
    lamp_e.name = "Lamp";
    lamp_e.transform.position = {2.0f, 3.0f, -4.0f};
    SceneAsset scene_v2 = scene_v1;
    scene_v2.entities.push_back(lamp_e);
    write_bytes(scene_path, scene_v2.serialize_binary());

    MaterialAssetDoc mat_v2 = mat_v1;
    mat_v2.base_color[0] = 0.9f;
    mat_v2.base_color[1] = 0.1f;
    mat_v2.base_color[2] = 0.1f;
    mat_v2.roughness = 0.8f;
    auto mat_v2_bytes = mat_v2.serialize();
    ML_CHECK(mat_v2_bytes.has_value());
    if (mat_v2_bytes) write_bytes(mat_path, *mat_v2_bytes);

    const auto hr0 = std::chrono::steady_clock::now();
    const uint32_t pushed = server.poll_once_and_broadcast();
    ML_CHECK(pushed == 3);

    uint32_t applied = 0;
    for (int i = 0; i < 40 && applied < 3; ++i) {
        auto r = client.poll_and_apply(engine);
        if (r && *r > 0) applied += *r;
        else std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const double hr_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - hr0).count();
    std::printf("  3-asset hot reload : %.2f ms (target < 200 ms)\n", hr_ms);
    ML_CHECK(applied == 3);
    ML_CHECK(hr_ms < 200.0);

    // The script really reloaded
    ML_CHECK(engine.luau().call_module_function("hr_game", "on_update").has_value());
    ML_CHECK(engine.luau().exec_source("assert(persistent.val == 42)", "hr_check").has_value());
    // The scene really replaced its live instance
    ML_CHECK(engine.scenes().scene_entity_count("Arena") == 2);
    // The material keeps its id so existing MeshRenderer components follow the edit
    ML_CHECK(engine.materials().find("steel") == mat_id);

    // Unknown shader stem / empty payload must fail cleanly instead of wedging the engine
    ML_CHECK(!engine.hot_reload_asset(AssetKind::Shader, "shaders/nope.slang",
                                      std::span<const std::byte>{}).has_value());


    // 4. Optional: the server compiles .slang to WGSL (skipped when slangc is unavailable)
    {
        const char* slangc_env = std::getenv("MOONLITE_SLANGC");
        const std::string slangc = slangc_env ? slangc_env : "slangc";
        const std::string probe = "\"" + slangc + "\" -h > /dev/null 2>&1";
        if (std::system(probe.c_str()) == 0) {
            server.set_slangc(slangc);
            const auto slang_path = tmp_dir / "shaders" / "hr_probe.slang";
            std::filesystem::create_directories(tmp_dir / "shaders", ec);
            write_text(slang_path,
                       "[shader(\"vertex\")]\n"
                       "float4 vs_main(float3 p : POSITION) : SV_Position { return float4(p, 1.0); }\n");

            ML_CHECK(server.poll_once_and_broadcast() == 1);
            bool got_shader = false;
            for (int i = 0; i < 40 && !got_shader; ++i) {
                auto pkts = client.poll_packets();
                if (pkts) {
                    for (const auto& p : *pkts) {
                        if (p.kind != forge::HotReloadKind::Shader) continue;
                        const std::string_view wgsl(reinterpret_cast<const char*>(p.payload.data()),
                                                    p.payload.size());
                        ML_CHECK(p.path == "shaders/hr_probe.slang");
                        ML_CHECK(wgsl.find("@vertex") != std::string_view::npos);
                        ML_CHECK(wgsl.find("vs_main") != std::string_view::npos);
                        got_shader = true;
                    }
                }
                if (!got_shader) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            ML_CHECK(got_shader);
        } else {
            std::printf("  (slangc unavailable, skipping .slang hot reload check)\n");
        }
    }
    server.stop();
    std::filesystem::remove_all(tmp_dir, ec);
}

#endif

void test_extended_subsystems_and_security() {
    using namespace moonlite;

    // 1. Zstd .gpak compression + GpakStreamSession range streaming + OpfsCacheBridge + Hash256 LRU
    GpakBuildInput zin;
    zin.manifest.entry_module = "main";
    zin.enable_zstd = true;
    std::vector<std::byte> rep_data(8192);
    for (size_t i = 0; i < rep_data.size(); ++i) {
        rep_data[i] = static_cast<std::byte>((i * 3) % 13);
    }
    zin.chunks.push_back({"assets/repeat.bin", ChunkPriority::Essential, rep_data});
    zin.chunks.push_back({"assets/stream.bin", ChunkPriority::Streaming, rep_data});
    auto zpacked = GpakPackage::pack(zin);
    ML_CHECK(zpacked.has_value());
    ML_CHECK(zpacked->size() < rep_data.size()); // Compressed smaller than 1x raw!

    auto zpkg = GpakPackage::open_from_memory(*zpacked);
    ML_CHECK(zpkg.has_value());
    ML_CHECK(zpkg->verify_all().has_value());
    auto zdec = zpkg->read_chunk_decoded("assets/repeat.bin", true);
    ML_CHECK(zdec.has_value() && *zdec == rep_data);

    auto stream_sess = GpakStreamSession::open_range(
        zpacked->size(),
        [&](uint64_t off, uint64_t sz) -> Result<std::vector<std::byte>> {
            if (off + sz > zpacked->size()) return make_error(ErrorCode::OutOfBounds, "range oob");
            return std::vector<std::byte>(zpacked->begin() + static_cast<ptrdiff_t>(off),
                                          zpacked->begin() + static_cast<ptrdiff_t>(off + sz));
        });
    ML_CHECK(stream_sess.has_value());
    ML_CHECK(stream_sess->fetch_essential().has_value());
    ML_CHECK(stream_sess->is_chunk_cached("assets/repeat.bin"));
    ML_CHECK(!stream_sess->is_chunk_cached("assets/stream.bin"));
    TaskGraph tg;
    (void)stream_sess->request_chunk_async(tg, "assets/stream.bin");
    tg.tick();
    ML_CHECK(stream_sess->is_chunk_cached("assets/stream.bin"));
    auto sdec = stream_sess->read_chunk_decoded("assets/stream.bin");
    ML_CHECK(sdec.has_value() && *sdec == rep_data);

    // VFS Hash256 shared LRU cache + OpfsCacheBridge
    Vfs vfs;
    ML_CHECK(vfs.mount_gpak(std::move(*zpkg)).has_value());
    auto sh1 = vfs.read_file_shared("assets/repeat.bin");
    auto sh2 = vfs.read_file_shared("assets/repeat.bin");
    ML_CHECK(sh1.has_value() && sh2.has_value());
    ML_CHECK(sh1->get() == sh2->get()); // Shared pointer hit from full Hash256 LRU
    ML_CHECK(vfs.stats().cache_hits >= 1);

    OpfsCacheBridge opfs;
    const Hash256 ch_key = blake3_256(rep_data);
    opfs.put(ch_key, rep_data);
    std::vector<std::byte> opfs_got;
    ML_CHECK(opfs.try_get(ch_key, opfs_got) && opfs_got == rep_data);

    // 2. Streaming IMA-ADPCM AudioDecoder (4:1 compression)
    std::vector<int16_t> pcm(512);
    for (size_t i = 0; i < pcm.size(); ++i) {
        pcm[i] = static_cast<int16_t>(std::sin(double(i) * 0.1) * 12000.0);
    }
    auto adpcm = audio::AudioStreamDecoder::encode_ima_adpcm(pcm);
    ML_CHECK(adpcm.size() == 4 + (pcm.size() + 1) / 2); // 4B header + 4-bit nibbles (4:1 vs 16-bit PCM)
    audio::AudioEngine aud(48000);
    const uint32_t se = aud.create_streaming_emitter({{0, 0, 0}, {0, 0, 1}}, std::move(adpcm), true);
    ML_CHECK(se > 0);
    float smix[128]{};
    aud.mix_and_submit(smix);
    ML_CHECK(aud.output_ring().readable() == 128);

    // 3. Cryptographic signed bytecode verification ("MLSG" keyed BLAKE3-256)
    const Hash256 hmac_key = blake3_256("moonlite-signing-key-v1");
    const std::string raw_bc_str = "DUMMY_BYTECODE_PAYLOAD";
    std::vector<std::byte> raw_bc(raw_bc_str.size());
    std::memcpy(raw_bc.data(), raw_bc_str.data(), raw_bc_str.size());
    auto signed_pkt = script::LuauVm::sign_bytecode(hmac_key, raw_bc);
    ML_CHECK(script::LuauVm::verify_signed_bytecode(hmac_key, signed_pkt).has_value());
    auto bad_pkt = signed_pkt;
    bad_pkt.back() = static_cast<std::byte>(uint8_t(bad_pkt.back()) ^ 0x55u);
    ML_CHECK(!script::LuauVm::verify_signed_bytecode(hmac_key, bad_pkt).has_value());

    // 4. Generated .d.luau registry alignment
    const std::string dluau = script::LuauVm::generate_d_luau();
    ML_CHECK(dluau.find("raycast_batch:") != std::string::npos);
    ML_CHECK(dluau.find("CloudSaveCapability") != std::string::npos);

    // 5. Full Engine + ScriptBridge + SystemPhase Sync Points + Capability Objects + ModVmPool
    platform::WebPlatformHost web_host(platform::ViewportConfig{640, 360, 1.0f, "WebRunner"});
    web_host.set_input_state(platform::InputSnapshot{0.5f, -0.25f, 1.0f, 0.0f, 0x07u});

    EngineConfig ecfg;
    ecfg.enable_webgpu = false;
    MoonLiteEngine engine(web_host, ecfg);
    ML_CHECK(engine.initialize().has_value());

    int phase_mask = 0;
    engine.set_phase_callback([&](SystemPhase p, double) {
        phase_mask |= (1 << static_cast<int>(p));
    });

    // Spawn floor physics collider & integrated velocity entity
    engine.physics().create_body(physics::BodyDesc{
        EntityId::null(), physics::ShapeType::Box, physics::MotionType::Static,
        {0.0f, 0.0f, 0.0f}, Quat::identity(), {10.0f, 0.5f, 10.0f}, 0.0f, 0.2f});
    const EntityId dyn_ent = engine.world().spawn();
    engine.world().add_component(dyn_ent, Transform{{0.0f, 2.0f, 0.0f}, Quat::identity(), {1, 1, 1}, 1});
    engine.world().add_component(dyn_ent, Velocity{{1.0f, 0.0f, 0.0f}, {}});

    engine.luau().grant_capability("cloud_save", true);
    engine.luau().grant_capability("leaderboard", false);

#if MOONLITE_ENABLE_LUAU_COMPILER
    // Test real compiled & signed bytecode enforcement
    auto comp_bc = script::LuauVm::compile_source("local a = 2 + 3; assert(a == 5)", 1);
    ML_CHECK(comp_bc.has_value());
    {
        EcsWorld sw;
        Vfs sv;
        script::LuauSandboxConfig scfg;
        scfg.require_signed_bytecode = true;
        scfg.bytecode_hmac_key = hmac_key;
        script::LuauVm svm(sw, sv, scfg);
        ML_CHECK(svm.initialize().has_value());
        ML_CHECK(!svm.exec_bytecode(*comp_bc, "unsigned_bc").has_value());
        auto signed_luau = script::LuauVm::sign_bytecode(hmac_key, *comp_bc);
        ML_CHECK(svm.exec_bytecode(signed_luau, "signed_bc").has_value());
    }

    // Test new engine bridge APIs & Capability Objects from Luau
    const char* kBridgeScript = R"(
assert(moonlite.cloud_save ~= nil)
assert(moonlite.leaderboard == nil)
assert(moonlite.iap == nil)

local save_buf = buffer.fromstring("moonlite_save_v1")
assert(moonlite.cloud_save.write("slot0", save_buf))
local read_buf = moonlite.cloud_save.read("slot0")
assert(read_buf ~= nil and buffer.tostring(read_buf) == "moonlite_save_v1")

local req = buffer.create(16 + 32)
local hit = buffer.create(16 + 32)
buffer.writeu32(req, 0, 0x4D4C0100)
buffer.writeu32(req, 4, 1)
buffer.writeu32(req, 8, 2) -- kLayoutRaycastReq32
buffer.writeu32(req, 12, 0)
buffer.writef32(req, 16, 0.0) buffer.writef32(req, 20, 5.0) buffer.writef32(req, 24, 0.0)
buffer.writef32(req, 28, 20.0) -- max_distance
buffer.writef32(req, 32, 0.0) buffer.writef32(req, 36, -1.0) buffer.writef32(req, 40, 0.0)
buffer.writeu32(req, 44, 0xFFFFFFFF)
local hits = moonlite.raycast_batch(req, hit, 1)
assert(hits == 1)
assert(buffer.readu32(hit, 16) == 1) -- hit == 1

local ov = moonlite.overlap_sphere(0, 0, 0, 2.0)
assert(#ov >= 1)

local inp = buffer.create(48)
assert(moonlite.read_input(inp))
assert(buffer.readu32(inp, 8) == 4) -- kLayoutInput32
assert(buffer.readu32(inp, 32) == 7) -- buttons == 0x07

local mh = moonlite.create_mesh("assets/missing_fallback.mesh")
assert(mh ~= nil and mh:is_alive())
mh:destroy()
assert(not mh:is_alive())

local ah = moonlite.create_audio_emitter(1, 2, 3, 523.25)
assert(ah ~= nil and ah:is_alive())
ah:destroy()

moonlite.set_camera(0, 2, 5, 0, 0, 0)
moonlite.set_listener(0, 2, 5, 0, 0, -1)
moonlite.draw_ui_rect(10, 10, 40, 20, 1, 0, 0, 1)
moonlite.draw_text(10, 40, 1.0, "OK", 1, 1, 1, 1)

-- String DoS cap guard
local rep_ok = pcall(function() return string.rep("A", 8 * 1024 * 1024) end)
assert(not rep_ok)
)";
    ML_CHECK(engine.luau().exec_source(kBridgeScript, "bridge_test").has_value());

    // Revoking capability live removes Capability Object cleanly
    engine.luau().grant_capability("cloud_save", false);
    ML_CHECK(engine.luau().exec_source("assert(moonlite.cloud_save == nil)", "cap_revoked").has_value());

    // Isolated ModVmPool check
    script::ModVmPool mod_pool(engine.world(), engine.vfs());
    auto mod_res = mod_pool.get_or_create_mod("ugc_mod_alpha", 4ULL * 1024ULL * 1024ULL);
    ML_CHECK(mod_res.has_value() && mod_pool.active_mod_count() == 1);
    ML_CHECK((*mod_res)->exec_source("assert(moonlite.cloud_save == nil)", "mod_check").has_value());
    mod_pool.unload_mod("ugc_mod_alpha");
    ML_CHECK(mod_pool.active_mod_count() == 0);
#endif

    (void)engine.tick(1.0 / 60.0);
    ML_CHECK(phase_mask == 0x0F); // All 4 SystemPhases synchronized!
    ML_CHECK(engine.world().try_get<Transform>(dyn_ent)->position.x > 0.0f);
}

void run_benchmarks() {
    using namespace moonlite;
    std::printf("\n=== MoonLite Acceptance Benchmarks (ecs_luau_binding.md §5) ===\n");

    // 1. Handle validation benchmark (valid + invalid handles)
    EcsWorld world;
    std::vector<EntityId> ids(1024);
    for (size_t i = 0; i < 1024; ++i) {
        ids[i] = world.spawn();
        if (i & 1u) world.destroy(ids[i]); // half invalid
    }
    constexpr int kHandleIters = 1000000;
    volatile uint32_t sink = 0;
    const auto h0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kHandleIters; ++i) {
        sink = sink + (world.is_alive(ids[static_cast<size_t>(i) & 1023u]) ? 1u : 0u);
    }
    const double h_ns = std::chrono::duration<double, std::nano>(
        std::chrono::steady_clock::now() - h0).count() / kHandleIters;
    (void)sink;
    std::printf("  Handle validation : %.2f ns/op (target < 5 ns)\n", h_ns);

    // 2. 1000-entity sync benchmark (script loop vs C++ commit separated)
    EcsWorld bworld;
    Vfs bvfs;
    script::LuauVm vm(bworld, bvfs);
    (void)vm.initialize();

    const char* kBenchScript = R"(
local M = {}
local N = 1000
local ents = {}
local buf = buffer.create(16 + N * 48)

function M.setup()
    for i = 1, N do
        local e = moonlite.spawn()
        moonlite.add_transform(e, vector.create(0, 0, 0))
        ents[i] = moonlite.entity_bits(e)
    end
    buffer.writeu32(buf, 0, 0x4D4C0100)
    buffer.writeu32(buf, 4, N)
    buffer.writeu32(buf, 8, 1)
    buffer.writeu32(buf, 12, 0)
end

function M.fill_only()
    for i = 1, N do
        local off = 16 + (i - 1) * 48
        buffer.writeu32(buf, off + 0, ents[i])
        buffer.writef32(buf, off + 8, i * 0.1)
        buffer.writef32(buf, off + 12, 1.0)
        buffer.writef32(buf, off + 16, 2.0)
        buffer.writef32(buf, off + 36, 1.0)
    end
end

function M.fill_and_commit()
    M.fill_only()
    moonlite.commit_transforms(buf, N)
end
return M
)";
    bvfs.put_overlay_file("scripts/bench.luau",
                          std::vector<std::byte>(reinterpret_cast<const std::byte*>(kBenchScript),
                                                 reinterpret_cast<const std::byte*>(kBenchScript) + std::strlen(kBenchScript)));
    ML_CHECK(vm.call_module_function("bench", "setup", 0.0, 0, 50.0).has_value());
    bworld.flush_commands();

    constexpr int kRounds = 50;
    const auto f0 = std::chrono::steady_clock::now();
    for (int r = 0; r < kRounds; ++r) ML_CHECK(vm.call_module_function("bench", "fill_only", 0.0, 0, 50.0).has_value());
    const double fill_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - f0).count() / kRounds;

    const auto c0 = std::chrono::steady_clock::now();
    for (int r = 0; r < kRounds; ++r) ML_CHECK(vm.call_module_function("bench", "fill_and_commit", 0.0, 0, 50.0).has_value());
    const double both_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - c0).count() / kRounds;

    std::printf("  1000-entity Luau loop  : %.3f ms\n", fill_ms);
    std::printf("  1000-entity C++ commit : %.3f ms (target < 0.15 ms)\n", std::max(0.0, both_ms - fill_ms));
}

void test_p0_p1_production_features() {
    using namespace moonlite;
    std::printf("[Test] P0/P1 Production Features (EventBus, InputActions, AudioBus/WAV, PhysicsEvents, AssetMgr, SceneMgr, Font/UI, Animator, Skybox/Transparent)...\n");

    // 1. EventBus
    struct DamageEvent { int amount; };
    EventBus bus;
    int total_dmg = 0;
    const auto sub = bus.subscribe<DamageEvent>([&](const DamageEvent& e) { total_dmg += e.amount; });
    bus.publish(DamageEvent{15});
    bus.publish(DamageEvent{25});
    ML_CHECK(total_dmg == 0); // buffered until dispatch_all
    bus.dispatch_all();
    ML_CHECK(total_dmg == 40);
    bus.unsubscribe<DamageEvent>(sub);
    bus.publish(DamageEvent{10});
    bus.dispatch_all();
    ML_CHECK(total_dmg == 40);

    // 2. InputActionMap (keyboard + gamepad + deadzone + rebind)
    platform::InputActionMap actions;
    actions.register_default_actions();
    platform::InputSnapshot snap{};
    snap.move_x = 0.8f;
    snap.buttons_mask = 1u; // Fire
    platform::RawGamepadState pad{};
    pad.connected = true;
    pad.axes[0] = 0.05f; // inside deadzone -> ignored
    pad.buttons = 0u;
    actions.update(snap, pad);
    ML_CHECK(std::fabs(actions.axis("MoveX") - 0.8f) < 1e-3f);
    ML_CHECK(actions.down("Fire"));
    ML_CHECK(actions.pressed("Fire"));
    snap.buttons_mask = 0u;
    actions.update(snap, pad);
    ML_CHECK(actions.released("Fire"));
    ML_CHECK(!actions.down("Fire"));
    actions.rebind_action("Fire", platform::InputBinding{platform::InputSourceKind::GamepadButton, (1u << 2u), 1.0f, 0.1f});
    pad.buttons = (1u << 2u);
    actions.update(snap, pad);
    ML_CHECK(actions.pressed("Fire"));

    // 3. AudioClipAsset WAV codec + AudioBuses + play_one_shot
    std::vector<int16_t> pcm(480, 16000);
    auto wav_bytes = audio::AudioClipAsset::encode_wav(pcm, 48000, 1);
    auto decoded = audio::AudioClipAsset::decode_wav(wav_bytes);
    ML_CHECK(decoded.has_value());
    ML_CHECK(decoded->sample_rate == 48000 && decoded->channels == 1 && decoded->samples.size() == 480);

    audio::AudioEngine audio_eng;
    const uint32_t clip_id = audio_eng.register_clip(std::move(*decoded));
    ML_CHECK(clip_id > 0);
    audio_eng.play_one_shot(clip_id, {0.0f, 0.0f, 0.0f}, 1.0f, audio::AudioBus::Sfx);
    float mix_buf[256]{};
    audio_eng.mix_and_submit(mix_buf);
    float peak_unmuted = 0.0f;
    for (float s : mix_buf) peak_unmuted = std::max(peak_unmuted, std::fabs(s));
    ML_CHECK(peak_unmuted > 0.01f);

    audio_eng.set_bus_muted(audio::AudioBus::Sfx, true);
    audio_eng.play_one_shot(clip_id, {0.0f, 0.0f, 0.0f}, 1.0f, audio::AudioBus::Sfx);
    audio_eng.mix_and_submit(mix_buf);
    float peak_muted = 0.0f;
    for (float s : mix_buf) peak_muted = std::max(peak_muted, std::fabs(s));
    ML_CHECK(peak_muted < 1e-4f);

    // 4. Physics ContactListener + MeshShape + ConvexHull + Sensor + Impulse + Luau RigidBody
    {
        physics::PhysicsWorld pw;
        physics::BodyDesc floor_desc{};
        floor_desc.shape = physics::ShapeType::Mesh;
        floor_desc.motion = physics::MotionType::Static;
        floor_desc.mesh_vertices = {{-10, 0, -10}, {10, 0, -10}, {10, 0, 10}, {-10, 0, 10}};
        floor_desc.mesh_indices = {0, 1, 2, 0, 2, 3};
        const uint32_t floor_id = pw.create_body(floor_desc);
        ML_CHECK(floor_id > 0);

        physics::BodyDesc hull_desc{};
        hull_desc.shape = physics::ShapeType::ConvexHull;
        hull_desc.motion = physics::MotionType::Dynamic;
        hull_desc.position = {0.0f, 1.2f, 0.0f};
        hull_desc.mesh_vertices = {{-0.5f,-0.5f,-0.5f},{0.5f,-0.5f,-0.5f},{0.5f,0.5f,-0.5f},{-0.5f,0.5f,-0.5f},
                                   {-0.5f,-0.5f,0.5f},{0.5f,-0.5f,0.5f},{0.5f,0.5f,0.5f},{-0.5f,0.5f,0.5f}};
        const uint32_t hull_id = pw.create_body(hull_desc);
        ML_CHECK(hull_id > 0);
        pw.add_impulse(hull_id, {2.0f, 0.0f, 0.0f});
        ML_CHECK(pw.get_linear_velocity(hull_id).x > 0.1f);

        bool got_enter = false;
        for (int i = 0; i < 60; ++i) {
            pw.step(1.0f / 60.0f);
            for (const auto& ev : pw.drain_collision_events()) {
                if (ev.type == physics::CollisionEventType::Enter) got_enter = true;
            }
        }
        ML_CHECK(got_enter);
    }

    // 5. AssetManager async load + refcount + LRU evict + invalidate
    {
        Vfs vfs;
        TaskGraph tg;
        AssetManager am(vfs, tg);
        auto mesh_bytes = render::MeshAsset::serialize(render::MeshAsset::make_unit_cube());
        ML_CHECK(mesh_bytes.has_value());
        vfs.put_overlay_file("meshes/box.mesh", *mesh_bytes);
        vfs.put_overlay_file("audio/beep.wav", wav_bytes);

        auto h_mesh = am.load_mesh("meshes/box.mesh", true);
        auto h_aud = am.load_audio("audio/beep.wav", true);
        ML_CHECK(h_mesh.valid() && h_aud.valid());
        ML_CHECK(am.get_mesh(h_mesh) != nullptr); // placeholder available while Loading
        tg.tick();
        ML_CHECK(am.state(h_mesh) == AssetState::Ready);
        ML_CHECK(am.state(h_aud) == AssetState::Ready);
        ML_CHECK(am.get_audio(h_aud) != nullptr);
        ML_CHECK(am.invalidate_path("meshes/box.mesh"));
        ML_CHECK(am.state(h_mesh) == AssetState::Ready);
        am.release(h_mesh);
        ML_CHECK(am.evict_unused() >= 1);
        ML_CHECK(am.state(h_mesh) == AssetState::Unloaded);
    }

    // 6. SceneManager & Prefab + Binary .scene round-trip
    {
        EcsWorld world;
        SceneManager sm;
        SceneAsset s1{};
        s1.name = "Level1";
        SceneEntityTemplate root_e{};
        root_e.name = "Root";
        root_e.transform.position = {1.0f, 2.0f, 3.0f};
        root_e.has_mesh = true;
        root_e.has_material = true;
        SceneEntityTemplate child_e{};
        child_e.name = "Child";
        child_e.parent_index = 0;
        child_e.transform.position = {0.0f, 1.0f, 0.0f};
        s1.entities = {root_e, child_e};

        auto bin = s1.serialize_binary();
        auto parsed = SceneAsset::deserialize_binary(bin);
        ML_CHECK(parsed.has_value());
        ML_CHECK(parsed->name == "Level1" && parsed->entities.size() == 2);

        auto ents1 = sm.switch_scene(world, *parsed);
        ML_CHECK(ents1.size() == 2 && world.alive_count() == 2);
        ML_CHECK(world.try_get<Parent>(ents1[1]) != nullptr);

        Prefab pf{"Turret", {root_e, child_e}};
        auto pf_ents = sm.instantiate_prefab(world, pf, {5.0f, 0.0f, 0.0f});
        ML_CHECK(pf_ents.size() == 2 && world.alive_count() == 4);

        SceneAsset s2{"Level2", {root_e}};
        auto ents2 = sm.switch_scene(world, s2);
        ML_CHECK(ents2.size() == 1 && sm.active_scene() == "Level2");
        ML_CHECK(!world.is_alive(ents1[0]));
    }

    // 7. FontAtlas + Interactive UiContext
    {
        auto bmp_font = render::FontAtlas::make_builtin_bitmap(16.0f);
        ML_CHECK(bmp_font.width() > 0 && bmp_font.measure_text("MOONLITE").x > 20.0f);

        const std::filesystem::path sys_ttf = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
        if (std::filesystem::exists(sys_ttf)) {
            std::FILE* f = std::fopen(sys_ttf.c_str(), "rb");
            if (f) {
                std::fseek(f, 0, SEEK_END);
                const long sz = std::ftell(f);
                std::fseek(f, 0, SEEK_SET);
                std::vector<std::byte> ttf_buf(static_cast<size_t>(sz));
                const size_t nread = std::fread(ttf_buf.data(), 1, ttf_buf.size(), f);
                std::fclose(f);
                ML_CHECK(nread == ttf_buf.size());
                auto ttf_atlas = render::FontAtlas::load_ttf(ttf_buf, 24.0f, 512, 512);
                ML_CHECK(ttf_atlas.has_value());
                ML_CHECK(ttf_atlas->is_truetype() && ttf_atlas->measure_text("Hello").x > 10.0f);
            }
        }

        ui::UiContext ui_ctx;
        bool check_val = false;
        float slider_val = 0.25f;
        // Frame 1: mouse down inside button rect (panel TopLeft 10,10, header 26 + pad 10 => item y=46..72)
        ui_ctx.begin_frame(1280.0f, 720.0f, 60.0f, 56.0f, true);
        ui_ctx.begin_panel("Inspector", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 220.0f, 200.0f);
        ML_CHECK(!ui_ctx.button("Trigger"));
        (void)ui_ctx.checkbox("Bloom", check_val);
        (void)ui_ctx.slider("Gain", slider_val, 0.0f, 1.0f);
        ui_ctx.progress_bar("HP", 0.75f);
        ui_ctx.end_panel();
        ML_CHECK(ui_ctx.wants_mouse_capture());

        // Frame 2: mouse release inside button rect -> triggers click!
        ui_ctx.begin_frame(1280.0f, 720.0f, 60.0f, 56.0f, false);
        ui_ctx.begin_panel("Inspector", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 220.0f, 200.0f);
        ML_CHECK(ui_ctx.button("Trigger"));
        ui_ctx.end_panel();
        ML_CHECK(ui_ctx.widget_count() == 1);
    }

    // 8. AnimatorStateMachine (crossfade + root motion + events)
    {
        anim::Skeleton skel{};
        skel.joints.push_back(anim::JointDesc{"Root", -1, Mat4::identity()});
        skel.joints.push_back(anim::JointDesc{"Spine", 0, Mat4::identity()});

        anim::AnimState idle{};
        idle.name = "Idle";
        idle.clip.duration = 1.0f;
        idle.clip.tracks.push_back(anim::BoneTrack{0, {{0.0f, {0, 0, 0}}, {1.0f, {0, 0, 0}}}, {}});

        anim::AnimState run{};
        run.name = "Run";
        run.clip.duration = 1.0f;
        run.clip.tracks.push_back(anim::BoneTrack{0, {{0.0f, {0, 0, 0}}, {1.0f, {0, 0, 4.0f}}}, {}});
        run.events.push_back(anim::AnimEvent{0.25f, "footstep_l"});

        anim::AnimatorStateMachine asm_ctrl;
        asm_ctrl.add_state(std::move(idle));
        asm_ctrl.add_state(std::move(run));
        int footstep_hits = 0;
        asm_ctrl.set_event_callback([&](std::string_view ev) {
            if (ev == "footstep_l") ++footstep_hits;
        });

        Mat4 skins[2]{};
        (void)asm_ctrl.update(skel, 0.1f, skins);
        ML_CHECK(asm_ctrl.crossfade_to("Run", 0.2f));
        ML_CHECK(asm_ctrl.is_blending());
        Vec3 total_root{0, 0, 0};
        for (int i = 0; i < 6; ++i) {
            total_root += asm_ctrl.update(skel, 0.05f, skins);
        }
        ML_CHECK(!asm_ctrl.is_blending());
        ML_CHECK(asm_ctrl.current_state() == "Run");
        ML_CHECK(footstep_hits >= 1);
        ML_CHECK(total_root.z > 0.5f);
    }

    // 9. MoonLiteEngine integration: Luau add_rigidbody + poll_collisions + Transparent + Skybox WebGPU pass
    {
        platform::HeadlessPlatformHost host;
        EngineConfig cfg{};
        cfg.single_threaded = true;
        cfg.enable_webgpu = true;
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());

        const char* kPhysScript = R"(
local M = {}
local colBuf = buffer.create(16 + 32 * 8)
local bodyId = 0
function M.on_init()
    local floor = moonlite.spawn()
    moonlite.add_transform(floor, vector.create(0, -1, 0))
    moonlite.add_rigidbody(floor, 1, 0, 10, 0.5, 10, 0, false)

    local ball = moonlite.spawn()
    moonlite.add_transform(ball, vector.create(0, 1.0, 0))
    bodyId = moonlite.add_rigidbody(ball, 0, 1, 0.5, 0.5, 0.5, 1.0, false)
    moonlite.apply_impulse(bodyId, 0, -5, 0)
end
function M.on_update(dt)
    local n = moonlite.poll_collisions(colBuf)
    if n > 0 then
        moonlite.set_velocity(bodyId, 0, 0, 0)
    end
end
return M
)";
        engine.vfs().put_overlay_file(
            "scripts/phys_test.luau",
            std::vector<std::byte>(reinterpret_cast<const std::byte*>(kPhysScript),
                                   reinterpret_cast<const std::byte*>(kPhysScript) + std::strlen(kPhysScript)));
        ML_CHECK(engine.luau().call_module_function("phys_test", "on_init", 0.0).has_value());
        engine.world().flush_commands();

        // Add one transparent entity & enable Skybox + bone skinning
        const EntityId glass = engine.world().spawn();
        engine.world().add_component(glass, Transform{{0.0f, 1.0f, 0.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}});
        engine.world().add_component(glass, MeshRenderer{0, 0, 1});
        engine.world().add_component(glass, RenderMaterial{{0.2f, 0.8f, 1.0f}, 0.1f, {0, 0, 0}, 0.0f, 0.45f, 1u});
        engine.world().flush_commands();

        auto fx = engine.renderer().scene_fx();
        fx.skybox_enabled = true;
        engine.renderer().set_scene_fx(fx);

        int bus_collisions = 0;
        (void)engine.event_bus().subscribe<physics::CollisionEvent>([&](const physics::CollisionEvent&) {
            ++bus_collisions;
        });

        for (int i = 0; i < 20; ++i) {
            (void)engine.tick(1.0 / 60.0);
        }
        ML_CHECK(bus_collisions > 0);
        ML_CHECK(engine.renderer().last_stats().transparent_instances >= 1);
#if !defined(__EMSCRIPTEN__)
        ML_CHECK(engine.renderer().last_stats().gpu_executed);
#endif

        // 10. OutdoorWorldRenderer (CDLOD Terrain + GPU Foliage Culling + Water + Volumetric Clouds + Cloth)
        render::OutdoorWorldRenderer outdoor;
        ML_CHECK(outdoor.initialize(engine.rhi(), 8192).has_value());
        ML_CHECK(outdoor.sample_height(0.0f, -145.0f) > 20.0f); // Windbreath Meadow plateau
        ML_CHECK(outdoor.sample_height(0.0f, -10.0f) < 0.0f);   // Shattered Mirror Bay shallow lagoon

        const auto sun_noon = render::OutdoorEnvironment::compute_sun_state(12.0f);
        const auto sun_night = render::OutdoorEnvironment::compute_sun_state(22.5f);
        ML_CHECK(sun_noon.sun_dir.y > 0.7f && sun_night.sun_dir.y < -0.2f);

        render::OutdoorEnvironment env{};
        env.time_of_day = 17.2f; // Golden Hour
        env.wind_strength = 2.0f;
        outdoor.add_water_wake(0.0f, -10.0f, 1.0f);

        render::CameraState cam = engine.camera();
        cam.position = {0.0f, 42.0f, -150.0f};
        cam.target = {0.0f, 15.0f, -10.0f};
        outdoor.update_and_dispatch(engine.rhi(), 1.0f / 60.0f, 1.0f, env, cam,
                                    {0.0f, 35.0f, -140.0f}, {0.0f, 0.0f, 18.0f},
                                    {-0.35f, 36.0f, -140.0f}, {0.35f, 36.0f, -140.0f});
        outdoor.render_hdr(engine.rhi(), engine.renderer().hdr_color_target(),
                           engine.renderer().depth_target(), 640, 360, env, cam, 1.0f);
        ML_CHECK(outdoor.stats().terrain_patches_visible > 0);
        ML_CHECK(outdoor.stats().foliage_culled_percent > 50.0f);
        ML_CHECK(outdoor.stats().draw_calls == 5);
        // Freeze Culling Camera inspection mode
        env.freeze_culling_camera = true;
        cam.position = {120.0f, 180.0f, 120.0f};
        outdoor.update_and_dispatch(engine.rhi(), 1.0f / 60.0f, 1.02f, env, cam,
                                    {0.0f, 35.0f, -140.0f}, {0.0f, 0.0f, 18.0f},
                                    {-0.35f, 36.0f, -140.0f}, {0.35f, 36.0f, -140.0f});
        ML_CHECK(outdoor.stats().terrain_patches_visible > 0);
#if !defined(__EMSCRIPTEN__)
        ML_CHECK(outdoor.stats().gpu_executed);
#endif
    }
}

void test_m1_scene_data_model() {
    using namespace moonlite;
    std::printf("[Test] M1 Scene Data Model v2 (PhysicsBody/Animator/AudioEmitter/Light/Script + .mat registry)...\n");

    // 1. v2 round-trip carrying every supported component kind
    SceneAsset scene{};
    scene.name = "Arena";

    SceneEntityTemplate floor_e{};
    floor_e.name = "Floor";
    floor_e.transform.position = {0.0f, -0.25f, 0.0f};
    floor_e.transform.scale = {28.0f, 0.5f, 32.0f};
    floor_e.has_mesh = true;
    floor_e.mesh = MeshRenderer{1, 1, 1};
    floor_e.has_material = true;
    floor_e.material = RenderMaterial{{0.2f, 0.25f, 0.3f}, 0.3f, {0.0f, 0.0f, 0.0f}, 0.7f, 1.0f, 0};
    floor_e.has_physics_body = true;
    floor_e.physics_body.shape = 1;  // Box
    floor_e.physics_body.motion = 0; // Static
    floor_e.physics_body.half_extents = {14.0f, 0.25f, 16.0f};

    SceneEntityTemplate lamp_e{};
    lamp_e.name = "Lamp";
    lamp_e.parent_index = 0;
    lamp_e.transform.position = {2.0f, 3.0f, -4.0f};
    lamp_e.has_mesh = true;
    lamp_e.mesh = MeshRenderer{1, 1, 1};
    lamp_e.has_light = true;
    lamp_e.light = SceneLight{{0.2f, 0.9f, 1.0f}, 4.5f, 11.0f, 1};
    lamp_e.has_audio_emitter = true;
    lamp_e.audio_emitter = SceneAudioEmitter{0.8f, 220.0f, 2.0f, 40.0f, 1};
    lamp_e.has_animator = true;
    lamp_e.animator = SceneAnimator{7u, 1.5f, "idle"};
    lamp_e.has_script = true;
    lamp_e.script.module = "game/lamp";
    lamp_e.material_name = "steel";

    scene.entities = {floor_e, lamp_e};
    const auto bin = scene.serialize_binary();
    auto parsed = SceneAsset::deserialize_binary(bin);
    ML_CHECK(parsed.has_value());
    if (parsed) {
        ML_CHECK(parsed->name == "Arena" && parsed->entities.size() == 2);
        const auto& p = parsed->entities[1];
        ML_CHECK(p.parent_index == 0);
        ML_CHECK(p.has_light && std::fabs(p.light.intensity - 4.5f) < 1e-5f && std::fabs(p.light.radius - 11.0f) < 1e-5f);
        ML_CHECK(p.has_audio_emitter && std::fabs(p.audio_emitter.frequency_hz - 220.0f) < 1e-5f);
        ML_CHECK(p.has_animator && p.animator.animator_id == 7u && p.animator.initial_state == "idle");
        ML_CHECK(p.has_script && p.script.module == "game/lamp");
        ML_CHECK(p.material_name == "steel");
        ML_CHECK(parsed->entities[0].has_physics_body);
        ML_CHECK(std::fabs(parsed->entities[0].physics_body.half_extents.x - 14.0f) < 1e-5f);
        ML_CHECK(std::fabs(parsed->entities[0].transform.scale.z - 32.0f) < 1e-5f);
    }

    // 2. v1 documents (mesh/material/velocity only) still load
    {
        std::vector<std::byte> v1;
        auto put32 = [&](uint32_t v) {
            for (int i = 0; i < 4; ++i) v1.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFF));
        };
        auto put_str = [&](std::string_view s) {
            put32(static_cast<uint32_t>(s.size()));
            for (char c : s) v1.push_back(static_cast<std::byte>(c));
        };
        auto put_pod = [&](const auto& v) {
            const auto* b = reinterpret_cast<const std::byte*>(&v);
            v1.insert(v1.end(), b, b + sizeof(v));
        };
        put32(SceneAsset::kLegacyMagic);
        put32(1u);
        put_str("Legacy");
        put32(1u);
        put_str("Box");
        const int32_t parent = -1;
        put_pod(parent);
        const Transform t{{1.0f, 2.0f, 3.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1};
        put_pod(t.position);
        put_pod(t.rotation);
        put_pod(t.scale);
        const uint8_t mask = 1u; // mesh only
        put_pod(mask);
        const MeshRenderer mr{1, 3, 1};
        put_pod(mr);

        auto legacy = SceneAsset::deserialize_binary(v1);
        ML_CHECK(legacy.has_value());
        if (legacy) {
            ML_CHECK(legacy->name == "Legacy" && legacy->entities.size() == 1);
            ML_CHECK(legacy->entities[0].has_mesh && legacy->entities[0].mesh.material_id == 3);
            ML_CHECK(!legacy->entities[0].has_light && !legacy->entities[0].has_script);
            ML_CHECK(std::fabs(legacy->entities[0].transform.position.y - 2.0f) < 1e-5f);
        }
    }

    // 3. Instantiation with subsystem context creates real bodies/emitters and releases them on unload
    if (parsed) {
        EcsWorld world;
        SceneManager sm;
        physics::PhysicsWorld pw;
        audio::AudioEngine audio_eng;
        anim::AnimatorRegistry animators;
        Vfs vfs;
        rhi::RhiDevice rhi_dev;
        render::ForwardPlusRenderer renderer;
        MaterialRegistry materials(vfs, renderer, rhi_dev);
        vfs.put_overlay_file("materials/steel.mat",
                             *MaterialAssetDoc{"steel", {0.5f, 0.5f, 0.55f, 1.0f}, 0.35f, 0.9f, 1.0f,
                                               "", "", "", "", 1.0f}
                                  .serialize());

        SceneSpawnContext ctx{&pw, &audio_eng, &animators, &materials};
        const size_t bodies_before = pw.body_count();
        const auto ents = sm.load_additive(world, *parsed, ctx);
        ML_CHECK(ents.size() == 2);

        const auto* rb = world.try_get<RigidBodyComponent>(ents[0]);
        ML_CHECK(rb != nullptr && rb->body_id != 0);
        ML_CHECK(pw.body_count() == bodies_before + 1);

        const auto* light = world.try_get<LightComponent>(ents[1]);
        ML_CHECK(light != nullptr && std::fabs(light->radius - 11.0f) < 1e-5f);

        const auto* emitter = world.try_get<AudioEmitterComponent>(ents[1]);
        ML_CHECK(emitter != nullptr && emitter->emitter_id != 0);
        const uint32_t emitter_id = emitter ? emitter->emitter_id : 0;
        ML_CHECK(audio_eng.is_alive(emitter_id));

        const auto* animator = world.try_get<AnimatorComponent>(ents[1]);
        ML_CHECK(animator != nullptr && animator->animator_id == 7u);

        const auto* script = world.try_get<ScriptComponent>(ents[1]);
        ML_CHECK(script != nullptr && std::string_view(script->module) == "game/lamp");

        const auto* mesh = world.try_get<MeshRenderer>(ents[1]);
        ML_CHECK(mesh != nullptr && mesh->material_id == MaterialRegistry::kFirstId);
        ML_CHECK(materials.find("steel") == MaterialRegistry::kFirstId);

        // Named material keeps its id across a .mat reload
        ML_CHECK(materials.reload_name("steel"));
        ML_CHECK(materials.find("steel") == MaterialRegistry::kFirstId);
        ML_CHECK(materials.id_for_path("materials/steel.mat") == MaterialRegistry::kFirstId);

        sm.unload_scene(world, "Arena", ctx);
        ML_CHECK(pw.body_count() == bodies_before);
        ML_CHECK(!audio_eng.is_alive(emitter_id));
        ML_CHECK(world.alive_count() == 0);
    }

    // 4. AnimatorRegistry handle lifecycle
    {
        anim::AnimatorRegistry reg;
        const uint32_t id = reg.create();
        ML_CHECK(id != anim::AnimatorRegistry::kInvalid && reg.is_alive(id));

        anim::AnimState st;
        st.name = "idle";
        st.clip.duration = 1.0f;
        st.clip.looping = true;
        anim::BoneTrack track;
        track.bone_index = 0;
        track.translations.push_back(anim::Vec3Key{0.0f, {0.0f, 0.0f, 0.0f}});
        track.translations.push_back(anim::Vec3Key{1.0f, {1.0f, 0.0f, 0.0f}});
        st.clip.tracks.push_back(track);
        ML_CHECK(reg.add_state(id, std::move(st)));
        ML_CHECK(reg.play(id, "idle"));

        std::vector<Mat4> skin(1);
        Vec3 root{};
        ML_CHECK(reg.update(id, 0.5f, skin, root));
        ML_CHECK(reg.current_state(id) == "idle");
        ML_CHECK(reg.count() == 1);
        ML_CHECK(reg.destroy(id) && !reg.is_alive(id));
        ML_CHECK(!reg.update(id, 0.1f, skin, root));
    }
}


// ---- M1-a: Luau-First engine bindings + coroutine scheduler contract ----
struct M1RecordingBridge final : moonlite::script::IScriptEngineBridge {
    int emit_particles{0};
    uint32_t last_particle_count{0};
    float last_particle_x{0.0f};
    float last_particle_speed_max{0.0f};
    int shockwaves{0};
    uint32_t particle_count_value{1234};
    int submit_lights{0};
    float last_light_radius{0.0f};
    float last_light_intensity{0.0f};
    int dir_lights{0};
    int post_fx{0};
    float last_exposure{0.0f};
    int clear_colors{0};
    int debug_views{0};
    int time_scale_calls{0};
    float last_time_scale{0.0f};
    double time_value{12.5};
    int play_sounds{0};
    std::string last_sound_path;
    uint32_t play_sound_id{7};
    int play_tones{0};
    float last_tone_freq{0.0f};
    int bus_volumes{0};
    float last_bus_volume{0.0f};
    int load_scene_calls{0};
    std::string last_scene_path;
    bool last_switch_flag{false};
    int unload_scene_calls{0};
    std::string last_unload_name;
    int prefab_calls{0};
    uint32_t prefab_count{3};
    moonlite::script::InputStatePacket input_state{};
    bool input_available{true};
    int input_reads{0};
    float action_axis{0.5f};
    bool action_down{true};
    bool action_pressed{false};
    std::string last_action;
    uint32_t viewport_w{1920};
    uint32_t viewport_h{1080};
    std::string dev_flag_value{"1"};
    std::string last_dev_flag;
    uint32_t material_id{42};
    std::string last_material;
    uint32_t animator_id{5};
    int animator_add_calls{0};
    int animator_play_calls{0};
    std::string last_anim_state;

    void bridge_emit_particles(float x, float, float, uint32_t count, float, float, float,
                               float, float speed_max, float, float) noexcept override {
        ++emit_particles;
        last_particle_count = count;
        last_particle_x = x;
        last_particle_speed_max = speed_max;
    }
    void bridge_particle_shockwave(float, float, float, float, float) noexcept override { ++shockwaves; }
    uint32_t bridge_particle_count() noexcept override { return particle_count_value; }
    void bridge_submit_light(float, float, float, float radius, float, float, float,
                             float intensity) noexcept override {
        ++submit_lights;
        last_light_radius = radius;
        last_light_intensity = intensity;
    }
    void bridge_set_dir_light(float, float, float, float, float, float, float) noexcept override { ++dir_lights; }
    void bridge_set_post_fx(float exposure, float, float, float) noexcept override {
        ++post_fx;
        last_exposure = exposure;
    }
    void bridge_set_clear_color(float, float, float, float) noexcept override { ++clear_colors; }
    void bridge_set_debug_view(uint32_t) noexcept override { ++debug_views; }
    void bridge_set_time_scale(float scale) noexcept override {
        ++time_scale_calls;
        last_time_scale = scale;
    }
    double bridge_time() noexcept override { return time_value; }
    uint32_t bridge_play_sound(std::string_view vfs_path, float, float, float, float) noexcept override {
        ++play_sounds;
        last_sound_path.assign(vfs_path);
        return play_sound_id;
    }
    uint32_t bridge_play_tone(float, float, float, float freq_hz, float, float) noexcept override {
        ++play_tones;
        last_tone_freq = freq_hz;
        return 9;
    }
    void bridge_set_bus_volume(uint32_t, float volume) noexcept override {
        ++bus_volumes;
        last_bus_volume = volume;
    }
    bool bridge_load_scene(std::string_view vfs_path, bool switch_scene) noexcept override {
        ++load_scene_calls;
        last_scene_path.assign(vfs_path);
        last_switch_flag = switch_scene;
        return true;
    }
    bool bridge_unload_scene(std::string_view scene_name) noexcept override {
        ++unload_scene_calls;
        last_unload_name.assign(scene_name);
        return true;
    }
    uint32_t bridge_instantiate_prefab(std::string_view, float, float, float) noexcept override {
        ++prefab_calls;
        return prefab_count;
    }
    bool bridge_read_input_state(moonlite::script::InputStatePacket& out) noexcept override {
        ++input_reads;
        out = input_state;
        return input_available;
    }
    bool bridge_action_state(std::string_view action, float& axis, bool& down, bool& pressed) noexcept override {
        last_action.assign(action);
        axis = action_axis;
        down = action_down;
        pressed = action_pressed;
        return true;
    }
    void bridge_viewport(uint32_t& width, uint32_t& height) noexcept override {
        width = viewport_w;
        height = viewport_h;
    }
    bool bridge_dev_flag(std::string_view name, std::string& out) noexcept override {
        last_dev_flag.assign(name);
        if (name == "god") {
            out = dev_flag_value;
            return true;
        }
        return false;
    }
    uint32_t bridge_material(std::string_view name) noexcept override {
        last_material.assign(name);
        return material_id;
    }
    uint32_t bridge_animator_create() noexcept override { return animator_id; }
    bool bridge_animator_add_state(uint32_t, std::string_view state, std::string_view, float, bool) noexcept override {
        ++animator_add_calls;
        last_anim_state.assign(state);
        return true;
    }
    bool bridge_animator_play(uint32_t, std::string_view state, float) noexcept override {
        ++animator_play_calls;
        last_anim_state.assign(state);
        return true;
    }
};

void test_m1_script_bindings() {
    using namespace moonlite;
    std::printf("[Test] M1 Luau-First bindings (particles/lights/audio/scene/input) + coroutine scheduler...\n");

    // 0. Embedded prelude must ship both source and precompiled bytecode
    const script::EmbeddedLuauModule prelude = script::scheduler_prelude();
    ML_CHECK(!prelude.source.empty());
    ML_CHECK(!prelude.bytecode.empty());

    EcsWorld world;
    Vfs vfs;
    script::LuauVm vm(world, vfs);
    ML_CHECK(vm.initialize().has_value());

    M1RecordingBridge bridge;
    bridge.input_state.move_x = 0.5f;
    bridge.input_state.move_y = -0.25f;
    bridge.input_state.buttons = 3u;
    bridge.input_state.pressed = 1u;
    bridge.input_state.viz_mode_key = 4;
    vm.set_engine_bridge(&bridge);

    // 1. Native moonlite.spawn() must stay the ECS binding (the prelude must never shadow it)
    ML_CHECK(vm.exec_source(R"LUAM1(
persistent.e = moonlite.spawn()
assert(type(moonlite.task) == "function", "scheduler must expose moonlite.task")
assert(type(moonlite.wait) == "function")
assert(type(moonlite.cancel_task) == "function")
assert(type(moonlite.task_count) == "function")
)LUAM1", "m1_native_spawn").has_value());
    world.flush_commands();
    // spawn() goes through the deferred command queue: the entity is only alive after the flush
    ML_CHECK(vm.exec_source(R"LUAM1(
assert(moonlite.is_alive(persistent.e), "moonlite.spawn must still create an ECS entity")
assert(moonlite.entity_bits(persistent.e) > 0)
)LUAM1", "m1_native_spawn_check").has_value());

    // 2. Coroutine scheduler driven from C++ by LuauVm::step_scheduler
    ML_CHECK(vm.exec_source(R"LUAM1(
persistent.order = {}
moonlite.task(function()
    table.insert(persistent.order, "start")
    moonlite.wait(0.1)
    table.insert(persistent.order, "mid")
    moonlite.wait(0.1)
    table.insert(persistent.order, "end")
end)
moonlite.task(function()
    table.insert(persistent.order, "fast")
end)
assert(#persistent.order == 2, "tasks must run eagerly up to their first wait")
assert(moonlite.task_count() == 1, "task_count counts live tasks only")
)LUAM1", "m1_sched_setup").has_value());

    ML_CHECK(vm.step_scheduler(0.05).has_value());
    ML_CHECK(vm.exec_source(R"LUAM1(
assert(#persistent.order == 2, "no task may wake before its wait elapses")
assert(moonlite.task_count() == 1)
)LUAM1", "m1_sched_step1").has_value());

    ML_CHECK(vm.step_scheduler(0.06).has_value()); // clock = 0.11
    ML_CHECK(vm.exec_source(R"LUAM1(
assert(#persistent.order == 3 and persistent.order[3] == "mid")
assert(moonlite.task_count() == 1)
)LUAM1", "m1_sched_step2").has_value());

    ML_CHECK(vm.step_scheduler(0.15).has_value()); // clock = 0.26
    ML_CHECK(vm.exec_source(R"LUAM1(
assert(#persistent.order == 4 and persistent.order[4] == "end")
assert(moonlite.task_count() == 0, "finished tasks must be reaped")
)LUAM1", "m1_sched_step3").has_value());

    // 3. Cancellation and failure isolation
    ML_CHECK(vm.exec_source(R"LUAM1(
persistent.cancelled_ran = false
persistent.survivor_ran = false
local t = moonlite.task(function()
    moonlite.wait(0.01)
    persistent.cancelled_ran = true
end)
moonlite.cancel_task(t)
moonlite.task(function()
    error("boom")
end)
moonlite.task(function()
    moonlite.wait(0.02)
    persistent.survivor_ran = true
end)
assert(moonlite.task_count() == 1, "cancelled and failed tasks are dead, the survivor is live")
)LUAM1", "m1_sched_cancel").has_value());

    ML_CHECK(vm.step_scheduler(0.5).has_value());
    ML_CHECK(vm.exec_source(R"LUAM1(
assert(persistent.cancelled_ran == false, "a cancelled task must never resume")
assert(persistent.survivor_ran == true, "a failing task must not break the scheduler")
assert(moonlite.task_count() == 0)
)LUAM1", "m1_sched_cancel_check").has_value());

    // 4. Engine bindings forwarded to IScriptEngineBridge
    ML_CHECK(vm.exec_source(R"LUAM1(
moonlite.emit_particles(1, 2, 3, 64, 1, 0.5, 0.25, 1.0, 6.0, 0.2, 1.5)
moonlite.particle_shockwave(0, 0, 0, 12, 3)
assert(moonlite.particle_count() == 1234)
moonlite.submit_light(4, 5, 6, 10, 1, 1, 1, 2)
moonlite.set_dir_light(0, -1, 0, 1, 1, 1, 3)
moonlite.set_post_fx(1.2, 0.4, 0.3, 0.9)
moonlite.set_clear_color(0.1, 0.2, 0.3, 1)
moonlite.set_debug_view(2)
moonlite.set_time_scale(0.5)
assert(moonlite.time() == 12.5)
assert(moonlite.play_sound("audio/hit.wav", 1, 2, 3, 0.8) == 7)
moonlite.play_tone(0, 1, 0, 440, 0.25, 0.5)
moonlite.set_bus_volume(1, 0.7)
assert(moonlite.load_scene("scenes/arena.scene") == true)
assert(moonlite.switch_scene("scenes/boss.scene") == true)
assert(moonlite.unload_scene("arena") == true)
assert(moonlite.instantiate_prefab("prefabs/enemy.prefab", 1, 0, 1) == 3)
local st, avail = moonlite.input()
assert(avail == true)
assert(st.move_x == 0.5 and st.move_y == -0.25)
assert(st.buttons == 3 and st.pressed == 1 and st.viz == 4)
local axis, down, pressed = moonlite.action("Fire")
assert(axis == 0.5 and down == true and pressed == false)
local w, h = moonlite.viewport()
assert(w == 1920 and h == 1080)
assert(moonlite.dev_flag("god") == "1")
assert(moonlite.dev_flag("missing") == nil)
assert(moonlite.material("steel") == 42)
local aid = moonlite.animator_create()
assert(aid == 5)
assert(moonlite.animator_add_state(aid, "run", "anims/run.anim", 1.0, true) == true)
assert(moonlite.animator_play(aid, "run", 0.2) == true)
)LUAM1", "m1_bindings").has_value());

    ML_CHECK(bridge.emit_particles == 1);
    ML_CHECK(bridge.last_particle_count == 64u);
    ML_CHECK(std::fabs(bridge.last_particle_x - 1.0f) < 1e-5f);
    ML_CHECK(std::fabs(bridge.last_particle_speed_max - 6.0f) < 1e-5f);
    ML_CHECK(bridge.shockwaves == 1);
    ML_CHECK(bridge.submit_lights == 1);
    ML_CHECK(std::fabs(bridge.last_light_radius - 10.0f) < 1e-5f);
    ML_CHECK(std::fabs(bridge.last_light_intensity - 2.0f) < 1e-5f);
    ML_CHECK(bridge.dir_lights == 1);
    ML_CHECK(bridge.post_fx == 1 && std::fabs(bridge.last_exposure - 1.2f) < 1e-5f);
    ML_CHECK(bridge.clear_colors == 1);
    ML_CHECK(bridge.debug_views == 1);
    ML_CHECK(bridge.time_scale_calls == 1 && std::fabs(bridge.last_time_scale - 0.5f) < 1e-5f);
    ML_CHECK(bridge.play_sounds == 1 && bridge.last_sound_path == "audio/hit.wav");
    ML_CHECK(bridge.play_tones == 1 && std::fabs(bridge.last_tone_freq - 440.0f) < 1e-3f);
    ML_CHECK(bridge.bus_volumes == 1 && std::fabs(bridge.last_bus_volume - 0.7f) < 1e-5f);
    ML_CHECK(bridge.load_scene_calls == 2);
    ML_CHECK(bridge.last_scene_path == "scenes/boss.scene" && bridge.last_switch_flag);
    ML_CHECK(bridge.unload_scene_calls == 1 && bridge.last_unload_name == "arena");
    ML_CHECK(bridge.prefab_calls == 1);
    ML_CHECK(bridge.input_reads == 1);
    ML_CHECK(bridge.last_action == "Fire");
    ML_CHECK(bridge.last_dev_flag == "missing");
    ML_CHECK(bridge.last_material == "steel");
    ML_CHECK(bridge.animator_add_calls == 1 && bridge.animator_play_calls == 1);
    ML_CHECK(bridge.last_anim_state == "run");

    // 5. ScriptComponent-style entity script calls
    const char* kEntityScript = R"LUAM1(
local M = {}
function M.on_spawn(e, dt)
    persistent.spawn_bits = moonlite.entity_bits(e)
    persistent.spawn_dt = dt
end
function M.on_update(e, dt)
    persistent.update_bits = moonlite.entity_bits(e)
    persistent.update_dt = dt
    persistent.update_alive = moonlite.is_alive(e)
end
return M
)LUAM1";
    vfs.put_overlay_file("scripts/m1_entity.luau",
                         std::vector<std::byte>(reinterpret_cast<const std::byte*>(kEntityScript),
                                                reinterpret_cast<const std::byte*>(kEntityScript) +
                                                    std::strlen(kEntityScript)));

    const EntityId ent = world.spawn();
    ML_CHECK(vm.call_entity_script("m1_entity", "on_spawn", ent, 0.0).has_value());
    ML_CHECK(vm.call_entity_script("m1_entity", "on_update", ent, 0.016).has_value());
    ML_CHECK(!vm.call_entity_script("m1_entity", "missing_fn", ent, 0.0).has_value());

    const std::string bits_check = "assert(persistent.spawn_bits == " + std::to_string(ent.to_bits()) + ")\n" +
                                   "assert(persistent.update_bits == persistent.spawn_bits)\n" +
                                   "assert(persistent.update_alive == true)\n" +
                                   "assert(persistent.spawn_dt == 0 and persistent.update_dt > 0.015)\n";
    ML_CHECK(vm.exec_source(bits_check, "m1_entity_check").has_value());

    // 6. luau-lsp declaration file must describe the scheduler and the input state type
    const std::string d = script::LuauVm::generate_d_luau();
    ML_CHECK(d.find("export type InputState") != std::string::npos);
    ML_CHECK(d.find("spawn: () -> Entity") != std::string::npos);
    ML_CHECK(d.find("task: (fn:") != std::string::npos);
    ML_CHECK(d.find("cancel_task:") != std::string::npos);
    ML_CHECK(d.find("wait: (seconds: number?)") != std::string::npos);
}

// ---- M1-d: pure-Luau Core Breach sample ----
std::filesystem::path find_repo_root() {
    const std::filesystem::path candidates[] = {
        std::filesystem::path(__FILE__).parent_path().parent_path(),
        std::filesystem::current_path(),
        std::filesystem::current_path().parent_path(),
    };
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c / "tests" / "fixtures" / "tiny_opus.ogg")) return c;
    }
    return {};
}

// Locates the separate game-samples checkout (accepts a legacy in-tree samples/
// directory as well). Returns the directory that directly contains core_breach_luau/,
// relay_arena_luau/ and store_host/, or an empty path when the checkout is absent.
std::filesystem::path find_samples_root() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (const char* env = std::getenv("MOONLITE_GAME_SAMPLES_DIR"); env && *env) {
        candidates.emplace_back(env);
    }
    const fs::path engine_root = find_repo_root();
    const fs::path cwd = fs::current_path();
    if (!engine_root.empty()) {
        candidates.push_back(engine_root / "samples");
        candidates.push_back(engine_root.parent_path() / "game-samples");
        candidates.push_back(engine_root.parent_path());
    }
    candidates.push_back(cwd);
    candidates.push_back(cwd.parent_path());
    candidates.push_back(cwd / "samples");
    candidates.push_back(cwd.parent_path() / "samples");
    for (const auto& c : candidates) {
        if (fs::exists(c / "core_breach_luau" / "scripts" / "main.luau")) return c;
        if (fs::exists(c / "samples" / "core_breach_luau" / "scripts" / "main.luau")) return c / "samples";
    }
    return {};
}

void test_m1_core_breach_luau() {
    using namespace moonlite;
    std::printf("[Test] M1 Core Breach Luau (pure-Luau 4-zone gameplay, zero game C++)...\n");

    const std::filesystem::path samples_root = find_samples_root();
    if (samples_root.empty()) {
        std::printf("  Skipped: game-samples checkout not found\n");
        return;
    }
    const std::filesystem::path project = samples_root / "core_breach_luau";

    // 1. The game project must be data + Luau only: no C/C++ sources at all
    size_t cpp_files = 0;
    size_t cpp_lines = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(project)) {
        if (!e.is_regular_file()) continue;
        const std::string ext = e.path().extension().string();
        if (ext != ".cpp" && ext != ".hpp" && ext != ".h" && ext != ".c" && ext != ".cc") continue;
        ++cpp_files;
        if (std::FILE* f = std::fopen(e.path().string().c_str(), "rb")) {
            char buf[4096];
            size_t n = 0;
            while (const size_t r = std::fread(buf, 1, sizeof(buf), f)) {
                for (size_t i = 0; i < r; ++i) n += (buf[i] == '\n') ? 1u : 0u;
            }
            cpp_lines += n;
            std::fclose(f);
        }
    }
    std::printf("  Game C/C++ sources : %zu files, %zu lines (target 0)\n", cpp_files, cpp_lines);
    ML_CHECK(cpp_files == 0 && cpp_lines == 0);

    // 2. Boot the project through the generic entry point and let autoplay drive it
    platform::HeadlessPlatformHost host;
    EngineConfig cfg;
    cfg.enable_webgpu = false;
    cfg.dev_flags = {{"autoplay", "1"}};
    MoonLiteEngine engine(host, cfg);
    ML_CHECK(engine.initialize().has_value());
    ML_CHECK(engine.boot_project_dir(project.string(), "main").has_value());

    // The arena scene's ScriptComponent gates must have registered themselves
    ML_CHECK(engine.luau().exec_source("assert(require('game/gate').count() == 3)", "cb_gates").has_value());
    ML_CHECK(engine.scenes().scene_entity_count("Arena") >= 20);

    for (int f = 0; f < 40000; ++f) engine.tick(1.0 / 60.0);

    ML_CHECK(engine.luau().exec_source(R"LUACB(
local s = require('game/state')
moonlite.log(string.format('[core_breach] zone=%d kills=%d score=%d victory=%s hp=%.1f z=%.1f',
    s.zone, s.kills, s.score, tostring(s.victory), s.player.hp, s.player.z))
assert(s.zone == 4, 'autoplay must reach the boss zone')
assert(s.kills == 19, 'all 18 drones and the boss must be destroyed')
assert(s.score == 2800)
assert(s.victory == true, 'the run must end in victory')
)LUACB", "cb_progress").has_value());

    std::printf("  Luau gameplay      : zone progression + gate ScriptComponent verified\n");
}

// ---- M2-a: native desktop audio output sink + sample-rate accurate mixing ----
void test_m2_native_audio_output() {
    using namespace moonlite;
    std::printf("[Test] M2 native audio output (SDL3 ring sink + sample-rate mixing)...\n");

    audio::AudioEngine eng(48000);
    audio::SoundEmitterDesc desc{};
    desc.position = {0.0f, 0.0f, 0.0f};
    desc.gain = 0.5f;
    desc.frequency_hz = 440.0f;
    ML_CHECK(eng.create_emitter(desc) > 0);

    audio::NativeAudioOutput out;
    out.attach(eng);
    float mix[512]{};
    eng.mix_and_submit(mix);

    std::vector<float> pulled(512, 9.0f);
    ML_CHECK(out.pull(pulled) == 256); // 512 floats = 256 stereo frames
    float peak = 0.0f;
    for (float s : pulled) peak = std::max(peak, std::fabs(s));
    ML_CHECK(peak > 0.01f);
    ML_CHECK(out.frames_pulled() == 256);
    ML_CHECK(out.underrun_frames() == 0);

    // Draining an empty ring yields silence and accounts the underrun.
    std::vector<float> silence(128, 9.0f);
    ML_CHECK(out.pull(silence) == 64);
    for (float s : silence) ML_CHECK(std::fabs(s) < 1e-6f);
    ML_CHECK(out.underrun_frames() == 64);

    // Engine tick mixes dt * sample_rate frames: 48 kHz / 60 Hz = 800 frames = 1600 floats.
    platform::HeadlessPlatformHost host;
    EngineConfig cfg;
    cfg.enable_webgpu = false;
    MoonLiteEngine engine(host, cfg);
    ML_CHECK(engine.initialize().has_value());
    ML_CHECK(engine.audio().create_emitter(desc) > 0);
    engine.tick(1.0 / 60.0);
    ML_CHECK(engine.audio().output_ring().readable() == 1600);

    std::printf("  Audio output sink : 256-frame pull + underrun accounting + 800-frame/60Hz mix verified\n");
}

// ---- M2-a: Ogg/Opus streaming decoder ----
void test_m2_ogg_opus_decoder() {
    using namespace moonlite;
    std::printf("[Test] M2 Ogg/Opus streaming decoder...\n");

    const std::filesystem::path root = find_repo_root();
    ML_CHECK(!root.empty());
    if (root.empty()) return;
    const std::filesystem::path fixture = root / "tests" / "fixtures" / "tiny_opus.ogg";
    std::vector<std::byte> bytes;
    if (std::FILE* f = std::fopen(fixture.string().c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::rewind(f);
        if (sz > 0) {
            bytes.resize(static_cast<size_t>(sz));
            const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
            if (got != bytes.size()) bytes.clear();
        }
        std::fclose(f);
    }
    ML_CHECK(!bytes.empty());
    if (bytes.empty()) return;

    audio::OggOpusStreamDecoder dec;
    auto opened = dec.open(bytes);
    ML_CHECK(opened.has_value());
    if (!opened) {
        const auto msg = opened.error().message;
        std::fprintf(stderr, "  ogg open failed: %.*s\n", static_cast<int>(msg.size()), msg.data());
        return;
    }
    ML_CHECK(dec.is_ready());
    ML_CHECK(dec.channels() == 2);
    ML_CHECK(dec.sample_rate() == 48000);
    ML_CHECK(dec.pre_skip() > 0);
    ML_CHECK(dec.packet_count() >= 2); // 0.2s of 20ms Opus frames

    std::vector<float> block(2048);
    size_t total_frames = 0;
    float peak = 0.0f;
    for (;;) {
        const size_t n = dec.decode(block);
        if (n == 0) break;
        for (size_t i = 0; i < n * 2; ++i) peak = std::max(peak, std::fabs(block[i]));
        total_frames += n;
    }
    ML_CHECK(dec.finished());
    ML_CHECK(total_frames > 4800); // > 0.1s after pre-skip
    ML_CHECK(peak > 0.01f);

    // Sample-pair API for mixer integration.
    dec.reset();
    ML_CHECK(dec.open(bytes).has_value());
    float l = 0.0f, r = 0.0f;
    size_t pairs = 0;
    float pair_peak = 0.0f;
    while (pairs < 4800 && dec.next_stereo(l, r)) {
        pair_peak = std::max(pair_peak, std::max(std::fabs(l), std::fabs(r)));
        ++pairs;
    }
    ML_CHECK(pairs == 4800);
    ML_CHECK(pair_peak > 0.01f);
    ML_CHECK(dec.frames_decoded() >= 4800);

    // AudioClipAsset decode + AudioEngine streaming Opus emitter move the mixer output.
    auto opus_clip = audio::AudioClipAsset::decode_ogg_opus(bytes);
    ML_CHECK(opus_clip.has_value());
    if (opus_clip) {
        ML_CHECK(opus_clip->sample_rate == 48000);
        ML_CHECK(opus_clip->channels == 2);
        ML_CHECK(opus_clip->samples.size() > 9600);
    }
    {
        audio::AudioEngine mix;
        audio::SoundEmitterDesc desc{};
        desc.position = {0.0f, 0.0f, 0.0f};
        desc.gain = 1.0f;
        const uint32_t emitter = mix.create_opus_stream_emitter(desc, bytes, false);
        ML_CHECK(emitter > 0);
        std::vector<float> pcm(1024);
        float mix_peak = 0.0f;
        for (int block = 0; block < 8; ++block) {
            mix.mix_and_submit(pcm);
            for (float s : pcm) mix_peak = std::max(mix_peak, std::fabs(s));
        }
        ML_CHECK(mix_peak > 0.005f);
        ML_CHECK(mix.output_ring().readable() > 0);
    }
    {
        // Engine script bridge play_sound routes Ogg/Opus files to the Opus decoder.
        platform::HeadlessPlatformHost host;
        EngineConfig cfg;
        cfg.enable_webgpu = false;
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());
        engine.vfs().mount_host_root((root / "tests" / "fixtures").string());
        auto played = engine.luau().exec_source(
            "local id = moonlite.play_sound('tiny_opus.ogg', 0, 0, 0, 1.0)\n"
            "assert(id ~= nil and id > 0, 'ogg play_sound returned an emitter')\n",
            "opus_play_sound");
        ML_CHECK(played.has_value());
    }
    std::printf("  Ogg/Opus decoder  : %zu packets, %zu frames decoded, peak %.3f verified\n",
                dec.packet_count(), total_frames, peak);
}

// ---- M2-b: SDL3 gamepad hot-plug/polling + touch virtual stick contracts ----
void test_m2_gamepad_and_touch_input() {
    using namespace moonlite;
    std::printf("[Test] M2 gamepad + touch virtual stick input...\n");

    // 1. WebPlatformHost exposes injected touch/gamepad state through both snapshots.
    platform::WebPlatformHost web;
    platform::InputSnapshot touch{};
    touch.move_x = 0.6f;
    touch.look_dx = 0.25f;
    touch.buttons_mask = platform::InputSnapshot::kBtnFire;
    web.set_input_state(touch);
    platform::RawGamepadState pad{};
    pad.connected = true;
    pad.axes[0] = 0.9f;
    pad.buttons = 1u;
    web.set_gamepad_state(pad);
    ML_CHECK(web.gamepad_state().connected);
    ML_CHECK(web.gamepad_state().axes[0] > 0.5f);
    platform::InputActionMap web_actions;
    web_actions.register_default_actions();
    web_actions.update(web.input_state(), web.gamepad_state());
    ML_CHECK(web_actions.axis("MoveX") > 0.5f);
    ML_CHECK(web_actions.down("Fire"));

#if MOONLITE_ENABLE_SDL3 && !defined(__EMSCRIPTEN__)
    // 2. Real SDL3 virtual gamepad polled by SdlPlatformHost -> InputActionMap.
    platform::SdlPlatformHost host;
    const auto gp_init = host.init_gamepad();
    ML_CHECK(gp_init.has_value());
    if (gp_init.has_value()) {
        SDL_VirtualJoystickDesc desc{};
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = 6;
        desc.nbuttons = 16;
        desc.axis_mask = (1u << 6) - 1u;
        desc.button_mask = (1u << 16) - 1u;
        desc.name = "MoonLite Virtual Gamepad";
        const SDL_JoystickID vid = SDL_AttachVirtualJoystick(&desc);
        ML_CHECK(vid != 0);
        if (vid != 0) {
            SDL_Joystick* joy = SDL_OpenJoystick(vid);
            ML_CHECK(joy != nullptr);
            if (joy) {
                SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTX, 20000);
                SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTY, -16000);
                SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, true);
                host.poll_gamepad();

                const auto gp = host.gamepad_state();
                ML_CHECK(gp.connected);
                ML_CHECK(gp.axes[0] > 0.5f);
                ML_CHECK(gp.axes[1] < -0.4f);
                ML_CHECK((gp.buttons & 1u) != 0);

                const auto snap = host.input_state();
                ML_CHECK(snap.move_x > 0.5f);
                ML_CHECK(snap.move_y > 0.4f);
                ML_CHECK((snap.buttons_mask & platform::InputSnapshot::kBtnFire) != 0);

                platform::InputActionMap actions;
                actions.register_default_actions();
                actions.update(snap, gp);
                ML_CHECK(actions.axis("MoveX") > 0.5f);
                ML_CHECK(actions.axis("MoveY") > 0.4f);
                ML_CHECK(actions.down("Fire"));

                SDL_CloseJoystick(joy);
            }
            SDL_DetachVirtualJoystick(vid);
        }
    }
#endif

    std::printf("  Input mappings    : touch snapshot + SDL3 virtual gamepad poll verified\n");
}

// ---- M2-c: HTTP Range fetch + GpakStreamSession::open_url + OPFS/disk cache ----
void test_m2_http_range_streaming() {
    using namespace moonlite;
    std::printf("[Test] M2 HTTP Range stream loading + OpfsCacheBridge persistence...\n");

    GpakBuildInput zin;
    zin.manifest.entry_module = "main";
    zin.enable_zstd = true;
    std::vector<std::byte> rep_data(8192);
    for (size_t i = 0; i < rep_data.size(); ++i) {
        rep_data[i] = static_cast<std::byte>((i * 7) % 19);
    }
    zin.chunks.push_back({"assets/repeat.bin", ChunkPriority::Essential, rep_data});
    zin.chunks.push_back({"assets/stream.bin", ChunkPriority::Streaming, rep_data});
    auto packed = GpakPackage::pack(zin);
    ML_CHECK(packed.has_value());
    if (!packed) return;

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path() / "moonlite_m2_range";
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    const fs::path gpak_path = tmp / "game.gpak";
    if (std::FILE* f = std::fopen(gpak_path.string().c_str(), "wb")) {
        std::fwrite(packed->data(), 1, packed->size(), f);
        std::fclose(f);
    }
    const std::string file_url = "file://" + gpak_path.string();

    // 1. Direct byte-range reads + length probe on file:// URL.
    auto total = http_range_total_size(file_url);
    ML_CHECK(total.has_value() && *total == packed->size());
    auto slice = http_range_fetch(file_url, 13, 64);
    ML_CHECK(slice.has_value() && slice->size() == 64);
    if (slice) {
        ML_CHECK(std::memcmp(slice->data(), packed->data() + 13, 64) == 0);
    }

    // 2. GpakStreamSession::open_url + cache persistence across instances.
    const fs::path cache_dir = tmp / "opfs";
    OpfsCacheBridge cache;
    cache.configure_native_dir(cache_dir.string());
    auto sess = GpakStreamSession::open_url(file_url, 0, &cache);
    ML_CHECK(sess.has_value());
    if (sess) {
        ML_CHECK(sess->fetch_essential().has_value());
        ML_CHECK(sess->is_chunk_cached("assets/repeat.bin"));
        ML_CHECK(!sess->is_chunk_cached("assets/stream.bin"));
        auto sdec = sess->read_chunk_decoded("assets/repeat.bin");
        ML_CHECK(sdec.has_value() && *sdec == rep_data);

        const GpakChunkEntry* entry = nullptr;
        for (const auto& e : sess->entries()) {
            if (e.path == "assets/repeat.bin") entry = &e;
        }
        ML_CHECK(entry != nullptr);
        if (entry) {
            OpfsCacheBridge persisted;
            persisted.configure_native_dir(cache_dir.string());
            std::vector<std::byte> cached_raw;
            ML_CHECK(persisted.try_get(entry->content_hash, cached_raw));
            ML_CHECK(cached_raw.size() == entry->size);
        }

        // A fresh session reuses the persisted cached chunk (only header bytes fetched).
        OpfsCacheBridge persisted;
        persisted.configure_native_dir(cache_dir.string());
        auto sess2 = GpakStreamSession::open_url(file_url, packed->size(), &persisted);
        ML_CHECK(sess2.has_value());
        if (sess2) {
            const uint64_t before = sess2->bytes_streamed();
            ML_CHECK(sess2->fetch_essential().has_value());
            ML_CHECK(sess2->bytes_streamed() == before);
            auto d2 = sess2->read_chunk_decoded("assets/repeat.bin");
            ML_CHECK(d2.has_value() && *d2 == rep_data);
        }
    }

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    // 3. Real local HTTP server honoring Range: bytes=off-end with 206 responses.
    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    ML_CHECK(srv >= 0);
    if (srv >= 0) {
        int yes = 1;
        ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ML_CHECK(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        ML_CHECK(::listen(srv, 8) == 0);
        socklen_t alen = sizeof(addr);
        ::getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen);
        const uint16_t port = ntohs(addr.sin_port);

        std::atomic<bool> stop{false};
        std::atomic<int> served{0};
        std::thread server([&]() {
            while (!stop.load()) {
                pollfd pfd{srv, POLLIN, 0};
                if (::poll(&pfd, 1, 20) <= 0) continue;
                const int c = ::accept(srv, nullptr, nullptr);
                if (c < 0) continue;
                std::string req;
                char buf[1024];
                while (req.find("\r\n\r\n") == std::string::npos) {
                    const ssize_t n = ::recv(c, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    req.append(buf, static_cast<size_t>(n));
                }
                uint64_t off = 0, len = packed->size();
                const std::string range_key = "Range: bytes=";
                const size_t rp = req.find(range_key);
                if (rp != std::string::npos) {
                    const size_t b = rp + range_key.size();
                    const size_t dash = req.find('-', b);
                    const size_t eol = req.find("\r\n", b);
                    if (dash != std::string::npos && eol != std::string::npos) {
                        off = std::strtoull(req.substr(b, dash - b).c_str(), nullptr, 10);
                        const uint64_t end = std::strtoull(req.substr(dash + 1, eol - dash - 1).c_str(), nullptr, 10);
                        len = (end >= off) ? (end - off + 1) : 0;
                    }
                }
                if (off > packed->size()) off = packed->size();
                if (off + len > packed->size()) len = packed->size() - off;
                std::string resp = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " +
                                   std::to_string(off) + "-" + std::to_string(off + (len ? len - 1 : 0)) +
                                   "/" + std::to_string(packed->size()) + "\r\nContent-Length: " +
                                   std::to_string(len) + "\r\nConnection: close\r\n\r\n";
                if (len > 0) {
                    resp.append(reinterpret_cast<const char*>(packed->data() + off), static_cast<size_t>(len));
                }
                size_t sent = 0;
                while (sent < resp.size()) {
                    const ssize_t n = ::send(c, resp.data() + sent, resp.size() - sent, 0);
                    if (n <= 0) break;
                    sent += static_cast<size_t>(n);
                }
                ::close(c);
                served.fetch_add(1);
            }
        });

        const std::string http_url = "http://127.0.0.1:" + std::to_string(port) + "/game.gpak";
        auto ht = http_range_total_size(http_url);
        ML_CHECK(ht.has_value() && *ht == packed->size());
        auto hs = GpakStreamSession::open_url(http_url, 0);
        ML_CHECK(hs.has_value());
        if (hs) {
            ML_CHECK(hs->fetch_essential().has_value());
            ML_CHECK(hs->is_chunk_cached("assets/repeat.bin"));
            TaskGraph tg;
            (void)hs->request_chunk_async(tg, "assets/stream.bin");
            tg.tick();
            ML_CHECK(hs->is_chunk_cached("assets/stream.bin"));
            auto hdec = hs->read_chunk_decoded("assets/stream.bin");
            ML_CHECK(hdec.has_value() && *hdec == rep_data);
        }
        stop.store(true);
        server.join();
        ::close(srv);
        ML_CHECK(served.load() >= 2);
    }
#endif

    fs::remove_all(tmp, ec);
    std::printf("  Range streaming   : file:// + HTTP 206 + persisted OPFS cache verified\n");
}

// ---- M3: PBR texture slots, BC7/ASTC hardware compression, FXAA/TAA, Flex UI & CJK ----
void test_m3_pbr_compression_and_ui() {
    using namespace moonlite;
    std::printf("[Test] M3 PBR maps + BC7/ASTC KTX2 + AA + Flex/Scroll/Text UI + CJK glyphs...\n");

    // 1. KTX2 BC7 mode-6 / ASTC void-extent compression + decode + memory reduction
    constexpr uint32_t kW = 64, kH = 64;
    std::vector<uint8_t> rgba(size_t(kW) * kH * 4);
    for (uint32_t y = 0; y < kH; ++y) {
        for (uint32_t x = 0; x < kW; ++x) {
            const size_t o = (size_t(y) * kW + x) * 4;
            rgba[o + 0] = static_cast<uint8_t>(x * 4);
            rgba[o + 1] = static_cast<uint8_t>(y * 4);
            rgba[o + 2] = static_cast<uint8_t>(((x ^ y) * 2) & 0xFF);
            rgba[o + 3] = 255;
        }
    }
    auto raw_ktx_bytes = test_pack_ktx(kW, kH, rgba, true, false,
                                                         render::Ktx2Compression::None);
    ML_CHECK(raw_ktx_bytes.has_value());
    auto raw_ktx = render::Ktx2Texture::parse(*raw_ktx_bytes);
    ML_CHECK(raw_ktx.has_value());
    const uint64_t raw_stored = raw_ktx ? raw_ktx->stored_bytes() : 0;

    auto bc7_bytes = test_pack_ktx(kW, kH, rgba, true, false,
                                                     render::Ktx2Compression::BC7);
    ML_CHECK(bc7_bytes.has_value());
    auto bc7_ktx = render::Ktx2Texture::parse(*bc7_bytes);
    ML_CHECK(bc7_ktx.has_value());
    if (bc7_ktx) {
        ML_CHECK(bc7_ktx->vk_format == render::Ktx2Texture::kVkFormatBC7UnormBlock);
        ML_CHECK(bc7_ktx->compression() == render::Ktx2Compression::BC7);
        ML_CHECK(bc7_ktx->stored_bytes() * 100ULL <= raw_stored * 30ULL); // >= 70% memory reduction
        auto dec = bc7_ktx->decode_level_rgba8(0);
        ML_CHECK(dec.has_value() && dec->size() == rgba.size());
        if (dec) {
            uint64_t err_sum = 0;
            for (size_t i = 0; i < rgba.size(); ++i) {
                err_sum += static_cast<uint64_t>(std::abs(int((*dec)[i]) - int(rgba[i])));
            }
            const double mean_err = double(err_sum) / double(rgba.size());
            ML_CHECK(mean_err < 16.0);
        }
    }
    // BC7 + Zstd supercompression roundtrip
    auto bc7_zstd_bytes = test_pack_ktx(kW, kH, rgba, true, true,
                                                          render::Ktx2Compression::BC7);
    ML_CHECK(bc7_zstd_bytes.has_value());
    auto bc7_zstd = render::Ktx2Texture::parse(*bc7_zstd_bytes);
    ML_CHECK(bc7_zstd.has_value());
    if (bc7_zstd) {
        ML_CHECK(bc7_zstd->supercompression_scheme == render::Ktx2Texture::kSupercompressionZstd);
        ML_CHECK(bc7_zstd->decode_level_rgba8(0).has_value());
    }

    // ASTC void-extent blocks: 4:1 reduction and exact constant color decode.
    constexpr uint32_t kAw = 32, kAh = 32;
    std::vector<uint8_t> astc_px(size_t(kAw) * kAh * 4);
    for (size_t i = 0; i < size_t(kAw) * kAh; ++i) {
        astc_px[i * 4 + 0] = 40;
        astc_px[i * 4 + 1] = 120;
        astc_px[i * 4 + 2] = 200;
        astc_px[i * 4 + 3] = 255;
    }
    auto astc_bytes = test_pack_ktx(kAw, kAh, astc_px, false, false,
                                                      render::Ktx2Compression::ASTC4x4);
    ML_CHECK(astc_bytes.has_value());
    auto astc_ktx = render::Ktx2Texture::parse(*astc_bytes);
    ML_CHECK(astc_ktx.has_value());
    if (astc_ktx) {
        ML_CHECK(astc_ktx->vk_format == render::Ktx2Texture::kVkFormatAstc4x4UnormBlock);
        ML_CHECK(astc_ktx->compression() == render::Ktx2Compression::ASTC4x4);
        ML_CHECK(astc_ktx->stored_bytes() * 4ULL == uint64_t(kAw) * kAh * 4ULL);
        auto dec = astc_ktx->decode_level_rgba8(0);
        ML_CHECK(dec.has_value() && *dec == astc_px);
    }

    // RHI compressed texture upload path
    {
        rhi::RhiDevice rhi_dev;
        auto rtex = rhi_dev.create_texture(rhi::TextureDesc{
            "BC7Upload", 16, 16, 1, 1, rhi::TextureFormat::BC7RGBAUnorm, false, false, false, true});
        std::vector<uint8_t> blocks(4 * 4 * 16, 0x40);
        ML_CHECK(rhi_dev.write_texture_mip_compressed(rtex, 0, 16, 16,
                                                      rhi::TextureFormat::BC7RGBAUnorm, blocks)
                     .has_value());
        ML_CHECK(!rhi_dev.write_texture_mip_compressed(rtex, 0, 16, 16,
                                                       rhi::TextureFormat::BC7RGBAUnorm,
                                                       std::span<const uint8_t>(blocks.data(), 8))
                      .has_value());
    }

    // 2. MaterialAssetDoc v2 round-trip + v1 backwards compatibility
    MaterialAssetDoc mat;
    mat.name = "PbrMetal";
    mat.base_color[0] = 0.6f;
    mat.roughness = 0.28f;
    mat.metallic = 0.85f;
    mat.ao = 0.9f;
    mat.albedo_ktx2_path = "tex/albedo.ktx2";
    mat.normal_ktx2_path = "tex/normal.ktx2";
    mat.metallic_roughness_ktx2_path = "tex/orm.ktx2";
    mat.ao_ktx2_path = "tex/ao.ktx2";
    mat.normal_scale = 0.55f;
    auto mat_bytes = mat.serialize();
    ML_CHECK(mat_bytes.has_value());
    if (mat_bytes) {
        auto rt = MaterialAssetDoc::deserialize(*mat_bytes);
        ML_CHECK(rt.has_value());
        if (rt) {
            ML_CHECK(rt->name == "PbrMetal");
            ML_CHECK(rt->normal_ktx2_path == "tex/normal.ktx2");
            ML_CHECK(rt->metallic_roughness_ktx2_path == "tex/orm.ktx2");
            ML_CHECK(rt->ao_ktx2_path == "tex/ao.ktx2");
            ML_CHECK(std::fabs(rt->normal_scale - 0.55f) < 1e-6f);

            // v1 bytes: same doc with empty v2 fields, version patched to 1 and v2 tail removed.
            MaterialAssetDoc legacy = mat;
            legacy.name = "Legacy";
            legacy.normal_ktx2_path.clear();
            legacy.metallic_roughness_ktx2_path.clear();
            legacy.ao_ktx2_path.clear();
            legacy.normal_scale = 1.0f;
            auto legacy_bytes = legacy.serialize();
            ML_CHECK(legacy_bytes.has_value());
            if (legacy_bytes) {
                // 3 empty strings (12B) + 4B normal_scale = 16 v2-only trailing bytes
                const uint32_t v1 = 1u;
                std::memcpy(legacy_bytes->data() + 4, &v1, sizeof(v1));
                legacy_bytes->resize(legacy_bytes->size() - 16);
                auto v1doc = MaterialAssetDoc::deserialize(*legacy_bytes);
                ML_CHECK(v1doc.has_value());
                if (v1doc) {
                    ML_CHECK(v1doc->name == "Legacy");
                    ML_CHECK(v1doc->albedo_ktx2_path == "tex/albedo.ktx2");
                    ML_CHECK(v1doc->normal_ktx2_path.empty());
                    ML_CHECK(std::fabs(v1doc->normal_scale - 1.0f) < 1e-6f);
                }
            }
        }
    }

    // 3. MaterialRegistry resolves all four PBR texture slots into one material bind group
    {
        Vfs vfs;
        auto add_tex = [&](const char* path, uint8_t r, uint8_t g, uint8_t b) {
            std::vector<uint8_t> px(8 * 8 * 4);
            for (size_t i = 0; i < 8 * 8; ++i) {
                px[i * 4 + 0] = r;
                px[i * 4 + 1] = g;
                px[i * 4 + 2] = b;
                px[i * 4 + 3] = 255;
            }
            auto packed = test_pack_ktx(8, 8, px, false, true);
            ML_CHECK(packed.has_value());
            if (packed) vfs.put_overlay_file(path, *packed);
        };
        add_tex("tex/albedo.ktx2", 200, 180, 160);
        add_tex("tex/normal.ktx2", 128, 128, 255);
        add_tex("tex/orm.ktx2", 255, 90, 200);
        add_tex("tex/ao.ktx2", 220, 220, 220);
        auto mb = mat.serialize();
        ML_CHECK(mb.has_value());
        if (mb) vfs.put_overlay_file("materials/pbr.mat", *mb);

        rhi::RhiDevice rhi_dev;
        render::ForwardPlusRenderer renderer;
        ML_CHECK(renderer.initialize(rhi_dev, false).has_value());
        MaterialRegistry registry(vfs, renderer, rhi_dev);
        const uint32_t id = registry.resolve("pbr");
        ML_CHECK(id == MaterialRegistry::kFirstId);
        const auto md = renderer.material_desc(id);
        ML_CHECK(md.albedo_tex_id > 0);
        ML_CHECK(md.normal_tex_id > 0);
        ML_CHECK(md.metallic_roughness_tex_id > 0);
        ML_CHECK(md.ao_tex_id > 0);
        ML_CHECK(md.albedo_tex_id != md.normal_tex_id);
        ML_CHECK(md.normal_tex_id != md.metallic_roughness_tex_id);
        ML_CHECK(std::fabs(md.normal_scale - 0.55f) < 1e-6f);
        ML_CHECK(renderer.texture_count() >= 5);

        // Pipeline prewarm task + AA shader contracts
        TaskGraph tg;
        const TaskId prewarm = renderer.register_pipeline_prewarm(tg, rhi_dev);
        tg.tick();
        ML_CHECK(tg.state(prewarm) == TaskState::Completed);

        render::SceneFxState fx{};
        fx.fxaa_enabled = true;
        fx.taa_enabled = true;
        renderer.set_scene_fx(fx);
        ML_CHECK(renderer.scene_fx().fxaa_enabled && renderer.scene_fx().taa_enabled);

        const std::string pbr_wgsl(render::shaders::kPbrForwardWgsl);
        ML_CHECK(pbr_wgsl.find("normalTex") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("metallicRoughnessTex") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("aoTex") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("texFlags") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("perturb_normal") != std::string::npos);
        const std::string post_wgsl(render::shaders::kPostFxWgsl);
        ML_CHECK(post_wgsl.find("taaHistoryTex") != std::string::npos);
        ML_CHECK(post_wgsl.find("aaParams") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("spotShadowAtlas") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("sample_spot_shadow") != std::string::npos);
        ML_CHECK(pbr_wgsl.find("directionCone") != std::string::npos);

        // Spot light cone + shadow pass executes through the render graph.
        EcsWorld world;
        const EntityId ent = world.spawn();
        world.add_component(ent, Transform{{0.0f, 0.0f, 0.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1});
        world.add_component(ent, WorldTransform{});
        world.add_component(ent, MeshRenderer{1, 1, 1});
        TransformSystem transforms;
        transforms.update(world);
        render::CameraState cam;
        cam.position = {0.0f, 1.0f, 3.0f};
        cam.target = {0.0f, 0.0f, 0.0f};
        render::PointLight spot{};
        spot.position = {1.0f, 2.0f, 2.0f};
        spot.radius = 8.0f;
        spot.color = {1.0f, 0.9f, 0.8f};
        spot.intensity = 4.0f;
        spot.direction = {-0.3f, -1.0f, -0.5f};
        spot.inner_cone_cos = 0.92f;
        spot.outer_cone_cos = 0.75f;
        spot.cast_shadow = true;
        rhi::RenderGraph spot_graph;
        renderer.build_and_render(rhi_dev, spot_graph, world, transforms, cam, std::span<const render::PointLight>(&spot, 1), 64, 64);
        ML_CHECK(renderer.last_stats().shadowed_lights == 1);
        ML_CHECK(renderer.last_stats().active_lights == 1);
        ML_CHECK(renderer.last_stats().fxaa_enabled && renderer.last_stats().taa_enabled);
    }

    // 4. Dynamic TTF glyph fallback (Latin extended + CJK when a CJK font is installed)
    {
        const std::filesystem::path latin_font = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
        ML_CHECK(std::filesystem::exists(latin_font));
        if (std::filesystem::exists(latin_font)) {
            std::vector<std::byte> ttf;
            if (std::FILE* f = std::fopen(latin_font.string().c_str(), "rb")) {
                std::fseek(f, 0, SEEK_END);
                const long sz = std::ftell(f);
                std::rewind(f);
                if (sz > 0) {
                    ttf.resize(static_cast<size_t>(sz));
                    const size_t got = std::fread(ttf.data(), 1, ttf.size(), f);
                    if (got != ttf.size()) ttf.clear();
                }
                std::fclose(f);
            }
            ML_CHECK(!ttf.empty());
            auto atlas = render::FontAtlas::load_ttf(ttf, 24.0f, 512, 512);
            ML_CHECK(atlas.has_value());
            if (atlas) {
                const Vec2 before = atlas->measure_text("caf");
                const size_t dyn_before = atlas->dynamic_glyph_count();
                const render::GlyphMetrics* g = atlas->ensure_glyph(0x00E9); // é
                ML_CHECK(g != nullptr && g->width > 0.0f);
                ML_CHECK(atlas->dynamic_glyph_count() == dyn_before + 1);
                ML_CHECK(atlas->glyph(0x00E9) == g);
                ML_CHECK(atlas->measure_text("caf\xC3\xA9").x > before.x);

                // Engine VFS font loading path (used by bundled Web/store projects).
                platform::HeadlessPlatformHost host;
                EngineConfig cfg;
                cfg.enable_webgpu = false;
                MoonLiteEngine engine(host, cfg);
                ML_CHECK(engine.initialize().has_value());
                engine.vfs().put_overlay_file("fonts/ui.ttf", ttf);
                ML_CHECK(engine.load_ui_font_from_vfs("fonts/ui.ttf", 16.0f));
                ML_CHECK(engine.renderer().ui_font_loaded());
            }
        }
        const char* cjk_fonts[] = {
            "/usr/share/fonts/truetype/arphic/uming.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        };
        for (const char* font_path : cjk_fonts) {
            if (!std::filesystem::exists(font_path)) continue;
            std::vector<std::byte> ttf;
            if (std::FILE* f = std::fopen(font_path, "rb")) {
                std::fseek(f, 0, SEEK_END);
                const long sz = std::ftell(f);
                std::rewind(f);
                if (sz > 0) {
                    ttf.resize(static_cast<size_t>(sz));
                    const size_t got = std::fread(ttf.data(), 1, ttf.size(), f);
                    if (got != ttf.size()) ttf.clear();
                }
                std::fclose(f);
            }
            if (ttf.empty()) continue;
            auto atlas = render::FontAtlas::load_ttf(ttf, 24.0f, 512, 512);
            ML_CHECK(atlas.has_value());
            if (!atlas) continue;
            const bool all_ok = atlas->ensure_glyphs("中文界面");
            ML_CHECK(all_ok);
            ML_CHECK(atlas->dynamic_glyph_count() >= 4);
            const auto* g = atlas->glyph(0x4E2D); // 中
            ML_CHECK(g != nullptr && g->width > 0.0f);
            ML_CHECK(atlas->measure_text("中文").x > 5.0f);
            // Pixel region of the rasterized CJK glyph must contain coverage alpha.
            const uint32_t u = std::min<uint32_t>(atlas->width() - 1,
                                                  static_cast<uint32_t>(g->u0 * float(atlas->width())));
            const uint32_t v = std::min<uint32_t>(atlas->height() - 1,
                                                  static_cast<uint32_t>(g->v0 * float(atlas->height())));
            bool has_ink = false;
            for (uint32_t y = v; y < std::min(atlas->height(), v + 32) && !has_ink; ++y) {
                for (uint32_t x = u; x < std::min(atlas->width(), u + 32); ++x) {
                    if (atlas->rgba8()[(size_t(y) * atlas->width() + x) * 4 + 3] > 0) {
                        has_ink = true;
                        break;
                    }
                }
            }
            ML_CHECK(has_ink);
            break;
        }
    }

    // 4b. Renderer TTF/CJK UI font pipeline: alpha glyph atlas replaces built-in MSDF ASCII table.
    {
        rhi::RhiDevice font_rhi;
        render::ForwardPlusRenderer font_renderer;
        ML_CHECK(font_renderer.initialize(font_rhi, false).has_value());
        ML_CHECK(!font_renderer.ui_font_loaded());
        const bool loaded = font_renderer.load_ui_font_system(font_rhi, 16.0f);
        const std::string ui_wgsl(render::shaders::kUiOverlayWgsl);
        ML_CHECK(ui_wgsl.find("tex_0.w") != std::string::npos);
        if (loaded) {
            ML_CHECK(font_renderer.ui_font_loaded());
            const render::FontAtlas* fatlas = font_renderer.ui_font_atlas();
            ML_CHECK(fatlas != nullptr);
            font_renderer.queue_ui_text(8.0f, 8.0f, 1.0f, "\xE4\xB8\xAD\xE6\x96\x87 HUD", 1.0f, 1.0f, 1.0f, 1.0f);
            if (fatlas) ML_CHECK(fatlas->dynamic_glyph_count() >= 2);
        } else {
            // Native Linux CI images may omit system CJK fonts; VFS-loaded project fonts still work.
            const std::filesystem::path latin = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
            if (std::filesystem::exists(latin)) {
                std::vector<std::byte> ttf;
                if (std::FILE* f = std::fopen(latin.string().c_str(), "rb")) {
                    std::fseek(f, 0, SEEK_END);
                    const long sz = std::ftell(f);
                    std::rewind(f);
                    if (sz > 0) {
                        ttf.resize(static_cast<size_t>(sz));
                        const size_t got = std::fread(ttf.data(), 1, ttf.size(), f);
                        if (got != ttf.size()) ttf.clear();
                    }
                    std::fclose(f);
                }
                if (!ttf.empty()) {
                    ML_CHECK(font_renderer.load_ui_font_ttf(font_rhi, ttf, 16.0f));
                    ML_CHECK(font_renderer.ui_font_loaded());
                }
            }
        }
    }

    // 5. UiContext: Flexbox row layout, scroll container, UTF-8 text input, CJK shaping hook
    {
        ui::UiContext ui;
        ui.begin_frame(1280.0f, 720.0f, 0.0f, 0.0f, false);
        ui.begin_panel("Flex", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 300.0f, 200.0f);
        ui::UiFlexStyle flex{};
        flex.direction = ui::UiFlexDirection::Row;
        flex.align = ui::UiAlign::Center;
        flex.justify = ui::UiJustify::Start;
        flex.gap = 10.0f;
        ui.begin_flex("row", flex, 3, 30.0f);
        (void)ui.button("A");
        const ui::UiRect r1 = ui.last_item_rect();
        (void)ui.button("B");
        const ui::UiRect r2 = ui.last_item_rect();
        (void)ui.button("C");
        const ui::UiRect r3 = ui.last_item_rect();
        ui.end_flex();
        ML_CHECK(r1.w > 20.0f);
        ML_CHECK(std::fabs(r1.w - r2.w) < 0.01f && std::fabs(r2.w - r3.w) < 0.01f);
        ML_CHECK(r2.x > r1.x + r1.w + 8.0f);
        ML_CHECK(r3.x > r2.x + r2.w + 8.0f);
        ML_CHECK(std::fabs((r3.x + r3.w) - (10.0f + 300.0f - 10.0f)) < 1.0f);
        ML_CHECK(r1.y > 46.0f); // vertically centered in a 30px flex box? container row y=46, h=30 -> button h=26 centered y=48
        ui.end_panel();

        // Text input: click to focus, type UTF-8 Chinese, backspace edits one codepoint.
        std::string text_value;
        ui.begin_frame(1280.0f, 720.0f, 60.0f, 56.0f, true);
        ui.begin_panel("Input", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 220.0f, 160.0f);
        (void)ui.text_input("Name", text_value);
        ui.end_panel();
        ML_CHECK(ui.text_input_active());

        ui::UiFrameInput type_in{};
        type_in.text = "\xE4\xBD\xA0\xE5\xA5\xBD"; // 你好
        ui.begin_frame(1280.0f, 720.0f, 60.0f, 56.0f, false, type_in);
        ui.begin_panel("Input", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 220.0f, 160.0f);
        ML_CHECK(ui.text_input("Name", text_value));
        ui.end_panel();
        ML_CHECK(text_value == "\xE4\xBD\xA0\xE5\xA5\xBD");

        ui::UiFrameInput back_in{};
        back_in.backspace = true;
        ui.begin_frame(1280.0f, 720.0f, 60.0f, 56.0f, false, back_in);
        ui.begin_panel("Input", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 220.0f, 160.0f);
        ML_CHECK(ui.text_input("Name", text_value));
        ui.end_panel();
        ML_CHECK(text_value == "\xE4\xBD\xA0"); // 你

        // Scroll container: wheel scroll moves/clips children and clamps to content height.
        float scroll_y = 0.0f;
        ui::UiFrameInput wheel{};
        wheel.scroll_delta = 120.0f;
        ui.begin_frame(1280.0f, 720.0f, 60.0f, 60.0f, false, wheel);
        ui.begin_panel("Scroll", ui::UiAnchor::TopLeft, 10.0f, 10.0f, 220.0f, 200.0f);
        ui.begin_scroll("list", 40.0f, scroll_y);
        for (int i = 0; i < 6; ++i) {
            const std::string label = "Row" + std::to_string(i);
            (void)ui.button(label);
            if (i == 0) ML_CHECK(ui.last_item_rect().y < 46.0f); // scrolled above viewport top
        }
        ui.end_scroll();
        ui.end_panel();
        ML_CHECK(scroll_y > 0.0f);
        ML_CHECK(scroll_y <= 160.0f); // content (6 * 32 = 192) - viewport 40
    }

    std::printf("  PBR/BC7/ASTC      : >=70%% memory reduction, normal/ORM/AO maps + FXAA/TAA contracts\n");
    std::printf("  UI M3             : Flex row, scroll clamp, UTF-8 input + dynamic glyph atlas verified\n");
}

// ---- M4: NavMesh pathfinding + Luau debug hook/DAP/flame graph + runtime profiler ----
void test_m4_navmesh_debugger_and_profiler() {
    using namespace moonlite;
    std::printf("[Test] M4 NavMesh + Luau debug hook/DAP + flame graph + runtime profiler...\n");

    // 1. NavMesh A* around obstacles, corner safety, unreachable islands and terrain rasterization.
    {
        std::vector<uint8_t> blocked(8 * 8, 0);
        for (int z = 0; z < 7; ++z) blocked[static_cast<size_t>(z) * 8 + 4] = 1;
        auto mesh = navmesh::NavMesh::build_from_grid(8, 8, 1.0f, blocked);
        ML_CHECK(mesh.has_value());
        if (mesh) {
            const auto path = mesh->find_path({0.5f, 0.0f, 0.5f}, {7.5f, 0.0f, 0.5f});
            ML_CHECK(path.valid);
            ML_CHECK(path.points.size() >= 2);
            ML_CHECK(path.length > 8.0f); // must detour around the wall through the z=7 gap
            ML_CHECK(mesh->is_walkable(0, 0));
            ML_CHECK(!mesh->is_walkable(4, 0));
            ML_CHECK(mesh->line_of_sight(0, 0, 3, 0));
            ML_CHECK(!mesh->line_of_sight(0, 0, 7, 0));

            Vec3 nearest{};
            ML_CHECK(mesh->nearest_walkable({4.5f, 0.0f, 3.5f}, nearest));
            ML_CHECK(!mesh->is_walkable(4, 3));
        }

        std::vector<uint8_t> wall(8 * 8, 0);
        for (int z = 0; z < 8; ++z) wall[static_cast<size_t>(z) * 8 + 4] = 1;
        auto blocked_mesh = navmesh::NavMesh::build_from_grid(8, 8, 1.0f, wall);
        ML_CHECK(blocked_mesh.has_value());
        if (blocked_mesh) {
            const auto none = blocked_mesh->find_path({0.5f, 0.0f, 0.5f}, {7.5f, 0.0f, 0.5f});
            ML_CHECK(!none.valid);
            ML_CHECK(none.points.empty());
        }

        // Obstacle inflation + terrain rasterization.
        navmesh::NavMeshBuildInput input;
        input.bounds_min = {0.0f, 0.0f, 0.0f};
        input.bounds_max = {10.0f, 1.0f, 10.0f};
        input.obstacles.push_back(navmesh::NavMeshObstacle{{4.0f, 0.0f, 0.0f}, {5.0f, 1.0f, 8.0f}, true});
        navmesh::NavMeshConfig cfg;
        cfg.cell_size = 1.0f;
        cfg.agent_radius = 0.4f;
        auto obstacle_mesh = navmesh::NavMesh::build(input, cfg);
        ML_CHECK(obstacle_mesh.has_value());
        if (obstacle_mesh) {
            const auto path = obstacle_mesh->find_path({1.0f, 0.0f, 4.0f}, {9.0f, 0.0f, 4.0f});
            ML_CHECK(path.valid);
            ML_CHECK(path.length > 8.5f);
            ML_CHECK(!obstacle_mesh->is_walkable(4, 4));
        }

        navmesh::NavMeshBuildInput terrain;
        terrain.bounds_min = {0.0f, 0.0f, 0.0f};
        terrain.bounds_max = {4.0f, 2.0f, 4.0f};
        terrain.rasterize_terrain = true;
        terrain.vertices = {{0, 0, 0}, {4, 0, 0}, {4, 0, 4}, {0, 0, 4}};
        terrain.indices = {0, 1, 2, 0, 2, 3};
        auto terrain_mesh = navmesh::NavMesh::build(terrain, cfg);
        ML_CHECK(terrain_mesh.has_value());
        if (terrain_mesh) {
            ML_CHECK(terrain_mesh->walkable_cells() == 16);
            const auto tpath = terrain_mesh->find_path({0.5f, 0.0f, 0.5f}, {3.5f, 0.0f, 3.5f});
            ML_CHECK(tpath.valid);
        }
    }

    // 2. Luau debug hook: breakpoint -> stack/locals -> step over -> continue loop -> finish.
    {
        EcsWorld dbg_world;
        Vfs dbg_vfs;
        script::LuauVm vm(dbg_world, dbg_vfs);
        ML_CHECK(vm.initialize().has_value());
        int pause_callbacks = 0;
        vm.set_debug_hook_callback([&](const script::DebugPauseState&) { ++pause_callbacks; });
        vm.set_debugger_enabled(true);
        ML_CHECK(vm.add_breakpoint("dbg_script", 2) != 0);

        const char* src =
            "local function add(a, b)\n"
            "    local sum = a + b\n"
            "    return sum\n"
            "end\n"
            "local total = 0\n"
            "for i = 1, 3 do\n"
            "    total = add(total, i)\n"
            "end\n"
            "persistent.result = total\n";
        auto run = vm.exec_source(src, "dbg_script");
        ML_CHECK(run.has_value());
        ML_CHECK(vm.debug_paused());
        ML_CHECK(pause_callbacks == 1);
        const auto& state = vm.debug_state();
        ML_CHECK(state.reason == script::DebugPauseReason::Breakpoint);
        ML_CHECK(state.chunk == "dbg_script");
        ML_CHECK(state.line == 2);
        ML_CHECK(state.stack.size() >= 2);
        bool saw_local = false;
        for (const auto& local : state.locals) {
            if (local.name == "a" || local.name == "b") saw_local = true;
        }
        ML_CHECK(saw_local);

        auto step = vm.debug_step_over();
        ML_CHECK(step.has_value());
        ML_CHECK(vm.debug_paused());
        ML_CHECK(vm.debug_state().reason == script::DebugPauseReason::Step);
        ML_CHECK(vm.debug_state().line == 3);

        int guard = 0;
        while (vm.debug_paused() && guard++ < 12) {
            auto cont = vm.debug_continue();
            ML_CHECK(cont.has_value());
        }
        ML_CHECK(!vm.debug_paused());
        ML_CHECK(guard > 0);
        auto verify = vm.exec_source("assert(persistent.result == 6, 'debug loop result')", "dbg_check");
        ML_CHECK(verify.has_value());
        vm.debug_abort();
        vm.clear_breakpoints();
        vm.set_debugger_enabled(false);

        // 3. Debug-hook sampled per-script flame graph.
        vm.set_profiling_enabled(true);
        vm.reset_script_profile();
        const char* prof_src =
            "local function inner(x)\n"
            "    return x * 2\n"
            "end\n"
            "local s = 0\n"
            "for i = 1, 60 do\n"
            "    s = s + inner(i)\n"
            "end\n"
            "persistent.prof = s\n";
        auto prof_run = vm.exec_source(prof_src, "prof_script");
        ML_CHECK(prof_run.has_value());
        const auto snapshot = vm.script_profile_snapshot();
        ML_CHECK(!snapshot.roots.empty());
        ML_CHECK(!snapshot.scripts.empty());
        ML_CHECK(snapshot.total_ms > 0.0);
        if (!snapshot.roots.empty()) {
            ML_CHECK(snapshot.roots.front().name == "prof_script");
            ML_CHECK(snapshot.roots.front().calls > 0);
        }
        bool saw_prof = false;
        for (const auto& s : snapshot.scripts) {
            if (s.module == "prof_script") saw_prof = true;
        }
        ML_CHECK(saw_prof);
        ML_CHECK(!vm.script_flame_graph().empty());
    }

    // 4. DAP wire protocol: initialize/setBreakpoints/stopped/stackTrace/scopes/variables/next/continue.
    {
        EcsWorld dap_world;
        Vfs dap_vfs;
        script::LuauVm vm(dap_world, dap_vfs);
        ML_CHECK(vm.initialize().has_value());
        script::DapSession dap(vm);
        auto send = [&](std::string_view json) { return dap.handle_framed(script::DapSession::frame(json)); };

        std::string out = send(R"({"seq":1,"type":"request","command":"initialize"})");
        ML_CHECK(out.find("\"type\":\"response\"") != std::string::npos);
        ML_CHECK(out.find("\"event\":\"initialized\"") != std::string::npos);
        ML_CHECK(out.find("\"supportsConfigurationDoneRequest\":true") != std::string::npos);

        out = send(R"({"seq":2,"type":"request","command":"setBreakpoints","arguments":{"source":{"name":"dap_main.luau","path":"scripts/dap_main.luau"},"breakpoints":[{"line":2}]}})");
        ML_CHECK(out.find("\"verified\":true") != std::string::npos);

        const char* dap_src =
            "local function compute(x)\n"
            "    local y = x * 2\n"
            "    return y\n"
            "end\n"
            "local sum = compute(21)\n"
            "persistent.dap_result = sum\n";
        auto launch = dap.launch_source(dap_src, "dap_main");
        ML_CHECK(launch.has_value());
        ML_CHECK(vm.debug_paused());
        ML_CHECK(vm.debug_state().line == 2);

        out = send(R"({"seq":3,"type":"request","command":"threads"})");
        ML_CHECK(out.find("\"event\":\"stopped\"") != std::string::npos);
        ML_CHECK(out.find("\"reason\":\"breakpoint\"") != std::string::npos);
        ML_CHECK(out.find("\"threads\":") != std::string::npos);

        out = send(R"({"seq":4,"type":"request","command":"stackTrace","arguments":{"threadId":1}})");
        ML_CHECK(out.find("\"stackFrames\"") != std::string::npos);
        ML_CHECK(out.find("\"line\":2") != std::string::npos);
        ML_CHECK(out.find("dap_main") != std::string::npos);

        out = send(R"({"seq":5,"type":"request","command":"scopes","arguments":{"frameId":1}})");
        ML_CHECK(out.find("\"variablesReference\":1") != std::string::npos);
        out = send(R"({"seq":6,"type":"request","command":"variables","arguments":{"variablesReference":1}})");
        ML_CHECK(out.find("\"variables\"") != std::string::npos);
        ML_CHECK(out.find("\"name\":\"x\"") != std::string::npos);

        out = send(R"({"seq":7,"type":"request","command":"next","arguments":{"threadId":1}})");
        ML_CHECK(out.find("\"event\":\"stopped\"") != std::string::npos);
        ML_CHECK(out.find("\"reason\":\"step\"") != std::string::npos);
        ML_CHECK(vm.debug_paused());
        ML_CHECK(vm.debug_state().line == 3);

        out = send(R"({"seq":8,"type":"request","command":"continue","arguments":{"threadId":1}})");
        ML_CHECK(out.find("\"allThreadsContinued\":true") != std::string::npos);
        ML_CHECK(out.find("\"event\":\"terminated\"") != std::string::npos);
        ML_CHECK(!vm.debug_paused());
        ML_CHECK(vm.exec_source("assert(persistent.dap_result == 42, 'dap compute result')", "dap_check").has_value());
        out = send(R"({"seq":9,"type":"request","command":"disconnect"})");
        ML_CHECK(out.find("\"command\":\"disconnect\"") != std::string::npos);
    }

    // 4b. DAP launch flow: launch + configurationDone starts the configured module and stops.
    {
        namespace fs = std::filesystem;
        const fs::path pdir = fs::temp_directory_path() / "moonlite_m4_dap_launch";
        std::error_code ec;
        fs::remove_all(pdir, ec);
        fs::create_directories(pdir / "scripts", ec);
        if (std::FILE* f = std::fopen((pdir / "scripts" / "dap_mod.luau").string().c_str(), "wb")) {
            const char* src =
                "local M = {}\n"
                "function M.on_update(dt)\n"
                "    local x = 41\n"
                "    persistent.dap_launch = x + 1\n"
                "end\n"
                "return M\n";
            std::fwrite(src, 1, std::strlen(src), f);
            std::fclose(f);
        }
        EcsWorld w;
        Vfs v;
        v.mount_host_root(pdir.string());
        script::LuauVm vm(w, v);
        ML_CHECK(vm.initialize().has_value());
        script::DapSession dap(vm);
        dap.configure_launch("dap_mod", "on_update", 1.0 / 60.0);
        auto send = [&](std::string_view json) { return dap.handle_framed(script::DapSession::frame(json)); };
        (void)send(R"({"seq":1,"type":"request","command":"initialize"})");
        auto bp_out = send(R"({"seq":2,"type":"request","command":"setBreakpoints","arguments":{"source":{"name":"dap_mod.luau","path":"scripts/dap_mod.luau"},"breakpoints":[{"line":4}]}})");
        ML_CHECK(bp_out.find("\"verified\":true") != std::string::npos);
        auto launch_out = send(R"({"seq":3,"type":"request","command":"launch","arguments":{}})");
        ML_CHECK(launch_out.find("\"success\":true") != std::string::npos);
        auto cfg_out = send(R"({"seq":4,"type":"request","command":"configurationDone"})");
        ML_CHECK(cfg_out.find("\"event\":\"stopped\"") != std::string::npos);
        ML_CHECK(vm.debug_paused());
        ML_CHECK(vm.debug_state().line == 4);
        auto cont_out = send(R"({"seq":5,"type":"request","command":"continue"})");
        ML_CHECK(cont_out.find("\"event\":\"terminated\"") != std::string::npos);
        ML_CHECK(!vm.debug_paused());
        ML_CHECK(vm.exec_source("assert(persistent.dap_launch == 42)", "dap_launch_check").has_value());
        fs::remove_all(pdir, ec);
    }

    // 4c. NavMesh integrated into MoonLiteEngine + Luau bindings.
    {
        platform::HeadlessPlatformHost host;
        EngineConfig cfg;
        cfg.enable_webgpu = false;
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());
        auto probe = engine.luau().exec_source(R"LUANAV(
local cells = {}
for z = 0, 7 do
    for x = 0, 7 do
        if x == 4 and z ~= 7 then cells[#cells + 1] = "1" else cells[#cells + 1] = "0" end
    end
end
local blocked = table.concat(cells)
assert(moonlite.navmesh_build(8, 8, 1.0, blocked), "navmesh build")
assert(moonlite.navmesh_has(), "navmesh active")
assert(not moonlite.navmesh_walkable(4.5, 0.5))
assert(moonlite.navmesh_walkable(0.5, 0.5))
local path = moonlite.navmesh_path(0.5, 0.0, 0.5, 7.5, 0.0, 0.5)
assert(path ~= nil and #path >= 2, "navmesh path")
local length = 0.0
for i = 2, #path do
    local dx = path[i].x - path[i - 1].x
    local dz = path[i].z - path[i - 1].z
    length = length + math.sqrt(dx * dx + dz * dz)
end
assert(length > 8.0, "path detours around the wall")
)LUANAV", "navmesh_integration");
        ML_CHECK(probe.has_value());
        ML_CHECK(engine.has_navmesh());
        navmesh::NavPath cpp_path;
        ML_CHECK(engine.navmesh_find_path({0.5f, 0.0f, 0.5f}, {7.5f, 0.0f, 0.5f}, cpp_path));
        ML_CHECK(cpp_path.valid && cpp_path.length > 8.0f);
    }

    // 5. Runtime frame profiler + built-in profiler UI panel + engine integration.
    {
        core::FrameProfiler pf;
        pf.set_enabled(true);
        for (uint64_t f = 0; f < 5; ++f) {
            pf.begin_frame(f, 1.0 / 60.0);
            pf.record("Render", 2.0);
            pf.record("Render", 0.5);
            pf.record("Script", 1.0);
            pf.record_script("main", 1.0, 2.0, 2);
            pf.set_script_memory(4096, 8192, 256);
            pf.set_render_counters(12, 3, 9);
            pf.set_physics_bodies(7);
            pf.set_audio_emitters(2);
            core::FlameNode root;
            root.name = "main";
            root.self_ms = 1.0;
            root.total_ms = 2.0;
            root.calls = 2;
            pf.set_flame_roots({root});
            pf.end_frame();
        }
        const auto& frame = pf.last_frame();
        ML_CHECK(pf.history().size() == 5);
        ML_CHECK(frame.scopes.size() == 2);
        ML_CHECK(frame.scopes[0].name == "Render");
        ML_CHECK(std::fabs(frame.scopes[0].ms - 2.5) < 1e-6);
        ML_CHECK(frame.scopes[0].calls == 2);
        ML_CHECK(frame.scripts.size() == 1 && frame.scripts[0].module == "main");
        ML_CHECK(frame.flame_roots.size() == 1 && frame.flame_roots[0].total_ms == 2.0);
        ML_CHECK(frame.visible_instances == 12 && frame.physics_bodies == 7 && frame.audio_emitters == 2);
        ML_CHECK(frame.script_live_bytes == 4096 && frame.script_peak_bytes == 8192);
        ML_CHECK(std::fabs(pf.average_frame_ms() - 1000.0 / 60.0) < 0.1);
        ML_CHECK(std::fabs(pf.average_fps() - 60.0) < 0.5);
        ML_CHECK(pf.p95_frame_ms() > 16.0 && pf.max_frame_ms() > 16.0);

        ui::UiContext ui;
        ui.begin_frame(1280.0f, 720.0f, 0.0f, 0.0f, false);
        ui::ProfilerPanel panel;
        ui::ProfilerPanelState state;
        panel.draw(ui, pf, state);
        ML_CHECK(ui.last_frame_rect_count() > 0);
        ML_CHECK(ui.last_frame_text_count() >= 5);
        state.visible = false;
        ui.begin_frame(1280.0f, 720.0f, 0.0f, 0.0f, false);
        panel.draw(ui, pf, state);
        ML_CHECK(ui.last_frame_rect_count() == 0);

        namespace fs = std::filesystem;
        const fs::path pdir = fs::temp_directory_path() / "moonlite_m4_prof_project";
        std::error_code ec;
        fs::remove_all(pdir, ec);
        fs::create_directories(pdir / "scripts", ec);
        if (std::FILE* f = std::fopen((pdir / "scripts" / "main.luau").string().c_str(), "wb")) {
            const char* project_script =
                "local function on_init()\n"
                "    persistent.m4_init = true\n"
                "end\n"
                "local function on_update(dt)\n"
                "    persistent.m4_updates = (persistent.m4_updates or 0) + 1\n"
                "end\n"
                "return { on_init = on_init, on_update = on_update }\n";
            std::fwrite(project_script, 1, std::strlen(project_script), f);
            std::fclose(f);
        }
        platform::HeadlessPlatformHost host;
        EngineConfig cfg;
        cfg.enable_webgpu = false;
        cfg.enable_profiler = true;
        cfg.enable_script_profiling = true;
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());
        ML_CHECK(engine.boot_project_dir(pdir.string(), "main").has_value());
        for (int i = 0; i < 2; ++i) engine.tick(1.0 / 60.0);
        const auto& last = engine.profiler().last_frame();
        ML_CHECK(last.dt_ms > 16.0 && last.cpu_ms >= 0.0);
        bool has_render = false, has_script = false, has_physics = false;
        for (const auto& s : last.scopes) {
            if (s.name == "Render") has_render = true;
            if (s.name == "Script") has_script = true;
            if (s.name == "Physics") has_physics = true;
        }
        ML_CHECK(has_render && has_script && has_physics);
        ML_CHECK(last.script_live_bytes > 0);
        ML_CHECK(!last.scripts.empty());
        ML_CHECK(!last.flame_roots.empty());
        ML_CHECK(engine.profiler().history().size() >= 2);
        fs::remove_all(pdir, ec);
    }

    std::printf("  NavMesh           : A* + obstacle inflation + terrain rasterization + LOS smoothing\n");
    std::printf("  Luau debug/DAP    : breakpoints, locals/stack, step over/continue, DAP stack/scopes/next\n");
    std::printf("  Profiler/flame    : hook-sampled flame graph + frame percentiles + UI panel + engine ticks\n");
}

// ---- M5: Host Protocol v1 + 16-player netcode (prediction/interpolation) + signed UGC mods ----
void test_m5_host_protocol_netcode_and_mods() {
    using namespace moonlite;
    std::printf("[Test] M5 Host Protocol v1 + 16-player netcode + signed UGC mod sandbox...\n");

    // 1. Host Protocol v1: hello, cloud save, leaderboard, IAP, multiplayer envelopes + base64 + responses.
    {
        platform::WebPlatformHost web;
        web.configure_protocol("core_breach", "session-42");
        web.send_host_hello();
        ML_CHECK(web.sent_messages().size() == 1);
        auto hello = platform::HostProtocolV1::parse(web.sent_messages().back());
        ML_CHECK(hello.has_value());
        ML_CHECK(hello && hello->version == 1 && hello->type == "event" && hello->method == "host.hello");
        ML_CHECK(hello && hello->payload_json.find("core_breach") != std::string::npos);
        ML_CHECK(hello && hello->payload_json.find("webtransport") != std::string::npos);
        ML_CHECK(hello && hello->payload_json.find("cloud_save") != std::string::npos);
        web.clear_sent_messages();

        std::vector<std::byte> save = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        ML_CHECK(web.write_cloud_save("slot1", save).has_value());
        auto read_back = web.read_cloud_save("slot1");
        ML_CHECK(read_back.has_value() && *read_back == save);
        ML_CHECK(web.submit_leaderboard("weekly", 1337).has_value());
        auto iap = web.purchase_iap("starter_pack");
        ML_CHECK(iap.has_value() && !*iap); // async host approval pending
        std::vector<std::byte> relay = {std::byte{9}, std::byte{8}, std::byte{7}};
        ML_CHECK(web.send_multiplayer_message("state", relay).has_value());

        const auto& msgs = web.sent_messages();
        ML_CHECK(msgs.size() == 4);
        auto save_msg = platform::HostProtocolV1::parse(msgs[0]);
        auto board_msg = platform::HostProtocolV1::parse(msgs[1]);
        auto iap_msg = platform::HostProtocolV1::parse(msgs[2]);
        auto net_msg = platform::HostProtocolV1::parse(msgs[3]);
        ML_CHECK(save_msg && save_msg->type == "request" && save_msg->method == "host.cloudSave.write");
        ML_CHECK(save_msg && save_msg->id == 1 && save_msg->payload_json.find("AQIDBA==") != std::string::npos);
        ML_CHECK(board_msg && board_msg->method == "host.leaderboard.submit" &&
                 board_msg->payload_json.find("1337") != std::string::npos);
        ML_CHECK(iap_msg && iap_msg->method == "host.iap.purchase" &&
                 iap_msg->payload_json.find("starter_pack") != std::string::npos);
        ML_CHECK(net_msg && net_msg->method == "host.multiplayer.send" &&
                 net_msg->payload_json.find("CQgH") != std::string::npos);
        ML_CHECK(platform::HostProtocolV1::base64_encode(save) == "AQIDBA==");
        auto decoded = platform::HostProtocolV1::base64_decode("AQIDBA==");
        ML_CHECK(decoded.has_value() && *decoded == save);
        ML_CHECK(!platform::HostProtocolV1::base64_decode("!!bad").has_value());

        const std::string resp = platform::HostProtocolV1::make_response(1, true, "{\"saved\":true}");
        auto parsed_resp = platform::HostProtocolV1::parse_response(resp, 1);
        ML_CHECK(parsed_resp.has_value() && parsed_resp->ok && parsed_resp->id == 1);
        ML_CHECK(!platform::HostProtocolV1::parse_response(resp, 99).has_value());
        web.inject_host_message(resp);
        platform::HostProtocolEnvelope injected{};
        ML_CHECK(web.take_host_response(1, injected));
        ML_CHECK(injected.payload_json.find("saved") != std::string::npos);
        ML_CHECK(web.protocol_version() == 1);

        // Bidirectional host responses: IAP approval and remote cloud-save read.
        const std::string iap_resp = platform::HostProtocolV1::make_response(3, true, "{\"purchased\":true}");
        web.inject_host_message(iap_resp);
        auto iap_ok = web.purchase_iap("starter_pack");
        ML_CHECK(iap_ok.has_value() && *iap_ok);
        ML_CHECK(web.sent_messages().size() == 4); // cached result, no duplicate request

        auto remote_missing = web.read_cloud_save("remote_slot");
        ML_CHECK(!remote_missing.has_value());
        ML_CHECK(web.sent_messages().size() == 5);
        const std::string remote_resp = platform::HostProtocolV1::make_response(
            5, true, "{\"data\":\"" + platform::HostProtocolV1::base64_encode(save) + "\"}");
        web.inject_host_message(remote_resp);
        auto remote_read = web.read_cloud_save("remote_slot");
        ML_CHECK(remote_read.has_value() && *remote_read == save);
        ML_CHECK(web.sent_messages().size() == 5);
        web.inject_host_message(platform::HostProtocolV1::make_response(2, true, "{}"));
        web.inject_host_message(platform::HostProtocolV1::make_response(4, true, "{}"));
        ML_CHECK(web.pending_host_requests() == 0);
        ML_CHECK(web.host_messages_received() >= 3);
        ML_CHECK(web.last_leaderboard_ok());
    }

    // 2. 16-player authoritative netcode over loopback transport.
    {
        using namespace net;
        LoopbackNetwork hub;
        auto server_transport = hub.create_endpoint(0);
        NetServer server(*server_transport);
        ML_CHECK(server.start());

        std::vector<std::unique_ptr<NetTransport>> transports;
        std::vector<std::unique_ptr<NetClient>> clients;
        for (uint64_t i = 1; i <= kMaxPlayers; ++i) {
            transports.push_back(hub.create_endpoint(i));
            clients.push_back(std::make_unique<NetClient>(*transports.back()));
            ML_CHECK(clients.back()->connect(0));
        }
        server.poll_inputs(); // process 16 hellos, send welcomes
        for (auto& c : clients) c->poll();
        ML_CHECK(server.players().size() == kMaxPlayers);

        for (size_t i = 0; i < clients.size(); ++i) {
            NetInput in{};
            in.dt = 1.0f / 60.0f;
            in.move_x = 1.0f;
            ML_CHECK(clients[i]->send_input(in));
            ML_CHECK(clients[i]->predicted_local().position.x > 0.0f);
        }
        server.tick(1.0f / 60.0f);
        ML_CHECK(server.players().size() == kMaxPlayers);
        for (auto& c : clients) c->poll();
        for (size_t i = 0; i < clients.size(); ++i) {
            const NetSnapshot* snap = clients[i]->latest_snapshot();
            ML_CHECK(snap != nullptr && snap->players.size() == kMaxPlayers);
            ML_CHECK(clients[i]->last_ack_seq() == 1);
            ML_CHECK(clients[i]->pending_input_count() == 0);
            ML_CHECK(clients[i]->predicted_local().position.x > 0.0f);
        }

        // 17th peer is rejected without disturbing the 16 active players.
        auto extra_transport = hub.create_endpoint(17);
        NetClient extra(*extra_transport);
        ML_CHECK(extra.connect(0));
        NetInput extra_in{};
        extra_in.move_x = 1.0f;
        (void)extra.send_input(extra_in);
        server.poll_inputs();
        ML_CHECK(server.rejected_peers() == 1);
        ML_CHECK(server.players().size() == kMaxPlayers);
    }

    // 3. Client-side prediction, server reconciliation and snapshot interpolation.
    {
        using namespace net;
        LoopbackNetwork hub;
        auto server_transport = hub.create_endpoint(0);
        NetServer server(*server_transport);
        ML_CHECK(server.start());
        auto client_transport = hub.create_endpoint(3);
        NetClient client(*client_transport);
        ML_CHECK(client.connect(0));
        server.poll_inputs();
        client.poll();

        NetInput in1{};
        in1.dt = 1.0f / 60.0f;
        in1.move_x = 1.0f;
        ML_CHECK(client.send_input(in1));
        NetInput in2 = in1;
        ML_CHECK(client.send_input(in2));
        ML_CHECK(client.pending_input_count() == 2);
        const float predicted_x = client.predicted_local().position.x;
        ML_CHECK(std::fabs(predicted_x - (2.0f * kPlayerSpeed / 60.0f)) < 1e-4f);

        // Authoritative snapshot acknowledges only seq 1 and corrects position to x=10.
        NetSnapshot correction{};
        correction.tick = 7;
        correction.server_time_ms = 1000;
        PlayerState authoritative{};
        authoritative.peer_id = 3;
        authoritative.position = {10.0f, 0.0f, 0.0f};
        authoritative.last_input_seq = 1;
        correction.players.push_back(authoritative);
        client.apply_snapshot(correction);
        ML_CHECK(client.last_ack_seq() == 1);
        ML_CHECK(client.pending_input_count() == 1); // seq 2 replayed on top of authoritative state
        ML_CHECK(std::fabs(client.predicted_local().position.x - (10.0f + kPlayerSpeed / 60.0f)) < 1e-4f);

        // Remote snapshot interpolation between t=2000 (x=0) and t=2100 (x=2).
        NetSnapshot a{};
        a.tick = 20;
        a.server_time_ms = 2000;
        PlayerState remote_a{};
        remote_a.peer_id = 99;
        remote_a.position = {0.0f, 0.0f, 0.0f};
        a.players.push_back(remote_a);
        NetSnapshot b = a;
        b.tick = 26;
        b.server_time_ms = 2100;
        b.players[0].position = {2.0f, 0.0f, 0.0f};
        client.apply_snapshot(a);
        client.apply_snapshot(b);
        Vec3 sampled{};
        ML_CHECK(client.sample_remote(99, 2050, 0, sampled));
        ML_CHECK(std::fabs(sampled.x - 1.0f) < 1e-4f);
        ML_CHECK(client.sample_remote(99, 2100, 100, sampled));
        ML_CHECK(std::fabs(sampled.x - 0.0f) < 1e-4f);
        ML_CHECK(client.sample_remote(99, 3000, 0, sampled));
        ML_CHECK(std::fabs(sampled.x - 2.0f) < 1e-4f);
    }

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    // 3b. Native LAN UDP transport loopback smoke: packet delivery both directions.
    {
        using namespace net;
        UdpTransport server_link(true);
        ML_CHECK(server_link.start_server(0));
        const uint16_t port = server_link.bound_port();
        ML_CHECK(port != 0);
        UdpTransport client_link(false, 1);
        ML_CHECK(client_link.connect("udp://127.0.0.1:" + std::to_string(port)));
        std::vector<std::byte> ping = {std::byte{0x11}, std::byte{0x22}, std::byte{0x33}};
        ML_CHECK(client_link.send(0, ping, true));
        NetPacket got{};
        bool got_ping = false;
        for (int tries = 0; tries < 200 && !got_ping; ++tries) {
            std::vector<NetPacket> pkts;
            server_link.poll(pkts);
            if (!pkts.empty()) {
                got = std::move(pkts.front());
                got_ping = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ML_CHECK(got_ping);
        ML_CHECK(got.from == 1);
        ML_CHECK(got.data == ping);
        std::vector<std::byte> pong = {std::byte{0xAA}, std::byte{0xBB}};
        ML_CHECK(server_link.send(got.from, pong, false));
        bool got_pong = false;
        for (int tries = 0; tries < 200 && !got_pong; ++tries) {
            std::vector<NetPacket> pkts;
            client_link.poll(pkts);
            if (!pkts.empty()) {
                ML_CHECK(pkts.front().data == pong);
                got_pong = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ML_CHECK(got_pong);
    }
#endif

    // 4. Signed UGC mod sandbox + memory/CPU circuit breakers (MLSG + ModVmPool).
    {
        EcsWorld mod_world;
        Vfs mod_vfs;
        script::ModVmPool pool(mod_world, mod_vfs);
        const Hash256 key = blake3_256("moonlite-m5-mod-signing-key");
        auto compile_sign = [&](std::string_view src) {
            auto bc = script::LuauVm::compile_source(src, 1);
            ML_CHECK(bc.has_value());
            if (!bc) return std::vector<std::byte>{};
            return script::LuauVm::sign_bytecode(key, *bc);
        };

        const char* good_src =
            "local M = {}\n"
            "function M.on_init() persistent.mod_loaded = true end\n"
            "function M.on_update(dt) persistent.ticks = (persistent.ticks or 0) + 1 end\n"
            "return M\n";
        auto signed_good = compile_sign(good_src);
        ML_CHECK(!signed_good.empty());
        auto loaded = pool.load_signed_mod("mod_good", signed_good, script::ModLimits{2ULL * 1024 * 1024, 5.0}, key);
        ML_CHECK(loaded.has_value());
        ML_CHECK(pool.mod_status("mod_good") == script::ModStatus::Loaded);
        ML_CHECK(pool.active_mod_count() == 1);
        auto tick_ok = pool.tick_mod("mod_good", 1.0 / 60.0);
        ML_CHECK(tick_ok.status == script::ModStatus::Loaded && tick_ok.executed);
        auto* good_vm = pool.find_mod("mod_good");
        ML_CHECK(good_vm != nullptr);
        if (good_vm) {
            ML_CHECK(good_vm->exec_source("assert(moonlite.cloud_save == nil and moonlite.leaderboard == nil and "
                                          "moonlite.iap == nil and moonlite.multiplayer == nil)", "mod_caps").has_value());
            ML_CHECK(good_vm->exec_source("assert(persistent.mod_loaded == true and persistent.ticks == 1)",
                                          "mod_tick_check").has_value());
        }

        // Tampered payload and wrong signing key are rejected before VM creation.
        auto tampered = signed_good;
        tampered.back() ^= std::byte{0xFF};
        auto bad = pool.load_signed_mod("mod_bad", tampered, script::ModLimits{}, key);
        ML_CHECK(!bad.has_value());
        ML_CHECK(pool.mod_status("mod_bad") == script::ModStatus::SignatureRejected);
        auto wrong_key = pool.load_signed_mod("mod_bad2", signed_good, script::ModLimits{},
                                              blake3_256("wrong-signing-key"));
        ML_CHECK(!wrong_key.has_value());
        ML_CHECK(pool.mod_status("mod_bad2") == script::ModStatus::SignatureRejected);
        ML_CHECK(pool.active_mod_count() == 1);

        // Memory limit fuse.
        const char* mem_src =
            "local M = {}\n"
            "function M.on_update()\n"
            "    local t = {}\n"
            "    for i = 1, 20000 do t[i] = string.rep('x', 1024) end\n"
            "end\n"
            "return M\n";
        auto signed_mem = compile_sign(mem_src);
        ML_CHECK(pool.load_signed_mod("mod_mem", signed_mem, script::ModLimits{1024ULL * 1024, 50.0}, key).has_value());
        auto mem_res = pool.tick_mod("mod_mem", 1.0 / 60.0, 100.0);
        ML_CHECK(mem_res.status == script::ModStatus::FusedMemory);
        ML_CHECK(mem_res.error_code == ErrorCode::ScriptMemoryLimit);
        ML_CHECK(pool.mod_status("mod_mem") == script::ModStatus::FusedMemory);
        ML_CHECK(pool.active_mod_count() == 1);
        auto mem_again = pool.tick_mod("mod_mem", 1.0 / 60.0, 100.0);
        ML_CHECK(!mem_again.executed && mem_again.status == script::ModStatus::FusedMemory);

        // CPU watchdog fuse on an infinite loop.
        const char* cpu_src =
            "local M = {}\n"
            "function M.on_update()\n"
            "    local x = 0\n"
            "    while true do x = x + 1 end\n"
            "end\n"
            "return M\n";
        auto signed_cpu = compile_sign(cpu_src);
        ML_CHECK(pool.load_signed_mod("mod_cpu", signed_cpu, script::ModLimits{2ULL * 1024 * 1024, 2.0}, key).has_value());
        auto cpu_res = pool.tick_mod("mod_cpu", 1.0 / 60.0, 2.0);
        ML_CHECK(cpu_res.status == script::ModStatus::FusedCpu);
        ML_CHECK(cpu_res.error_code == ErrorCode::ScriptTimeout);
        ML_CHECK(pool.mod_status("mod_cpu") == script::ModStatus::FusedCpu);
        ML_CHECK(pool.active_mod_count() == 1);
        pool.unload_mod("mod_good");
        ML_CHECK(pool.active_mod_count() == 0);
        ML_CHECK(pool.mod_status("mod_good") == script::ModStatus::Unloaded);

        // Engine runtime integration: load/tick/unload signed mods through MoonLiteEngine.
        platform::HeadlessPlatformHost host;
        EngineConfig cfg;
        cfg.enable_webgpu = false;
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());
        ML_CHECK(engine.load_signed_mod("engine_mod", signed_good,
                                        script::ModLimits{2ULL * 1024 * 1024, 5.0}, key).has_value());
        ML_CHECK(engine.mod_status("engine_mod") == script::ModStatus::Loaded);
        for (int f = 0; f < 3; ++f) engine.tick(1.0 / 60.0);
        auto* engine_mod_vm = engine.mods().find_mod("engine_mod");
        ML_CHECK(engine_mod_vm != nullptr);
        if (engine_mod_vm) {
            auto ok = engine_mod_vm->exec_source(
                "assert(persistent.ticks == 3, 'engine ticked loaded mod')", "engine_mod_check");
            ML_CHECK(ok.has_value());
        }
        engine.unload_mod("engine_mod");
        ML_CHECK(engine.mod_status("engine_mod") == script::ModStatus::Unloaded);
    }

    // 5. Store launch sample #2: pure-Luau multiplayer-capable Relay Arena boots and simulates.
    {
        namespace fs = std::filesystem;
        const fs::path samples_root = find_samples_root();
        if (samples_root.empty()) {
            std::printf("  Skipped store samples: game-samples checkout not found\n");
        } else {
            const fs::path sample = samples_root / "relay_arena_luau";
            ML_CHECK(fs::exists(sample / "scripts" / "main.luau"));
            ML_CHECK(fs::exists(samples_root / "store_host" / "index.html"));
            ML_CHECK(fs::exists(samples_root / "store_host" / "host.js"));
            platform::HeadlessPlatformHost host;
            EngineConfig cfg;
            cfg.enable_webgpu = false;
            cfg.dev_flags.push_back({"autoplay", "1"});
            MoonLiteEngine engine(host, cfg);
            ML_CHECK(engine.initialize().has_value());
            engine.luau().grant_capability("cloud_save", true);
            engine.luau().grant_capability("leaderboard", true);
            engine.luau().grant_capability("iap", true);
            engine.luau().grant_capability("multiplayer", true);
            ML_CHECK(engine.boot_project_dir(sample.string(), "main").has_value());
            ML_CHECK(engine.scenes().scene_entity_count("RelayArena") == 14);
            for (int f = 0; f < 60; ++f) engine.tick(1.0 / 60.0);
            auto check = engine.luau().exec_source(
                "assert(persistent.relay_ticks == 60, 'relay update ticks')\n"
                "assert(persistent.relay_goal >= 1, 'autoplay scored a goal')\n",
                "relay_sample_check");
            ML_CHECK(check.has_value());
        }
    }

    // 5b. Native WebSocket transport (browser-compatible reliable path): full server/client roundtrip.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    {
        using namespace net;
        WebSocketTransport server_transport(true);
        ML_CHECK(server_transport.start_server(0));
        const uint16_t ws_port = server_transport.bound_port();
        ML_CHECK(ws_port > 0);
        NetServer ws_server(server_transport);
        ML_CHECK(ws_server.start(ws_port));
        std::atomic<bool> stop_pump{false};
        std::thread pump([&]() {
            while (!stop_pump.load()) {
                ws_server.tick(1.0f / 60.0f);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        WebSocketTransport client_transport(false);
        ML_CHECK(client_transport.connect("ws://127.0.0.1:" + std::to_string(ws_port) + "/"));
        ML_CHECK(client_transport.is_connected());
        NetClient ws_client(client_transport);
        ML_CHECK(ws_client.connect(0));
        for (int i = 0; i < 300 && ws_client.latest_snapshot() == nullptr; ++i) {
            ws_client.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ML_CHECK(ws_client.local_peer_id() != 0);
        ML_CHECK(ws_client.latest_snapshot() != nullptr);
        NetInput ws_in{};
        ws_in.dt = 1.0f / 60.0f;
        ws_in.move_x = 1.0f;
        ML_CHECK(ws_client.send_input(ws_in));
        for (int i = 0; i < 300 && ws_client.last_ack_seq() == 0; ++i) {
            ws_client.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ML_CHECK(ws_client.last_ack_seq() >= 1);
        ML_CHECK(ws_client.predicted_local().position.x > 0.0f);
        stop_pump.store(true);
        pump.join();
        ws_client.disconnect();
        client_transport.disconnect();
        ws_server.stop();
        ML_CHECK(!client_transport.is_connected());
    }
#endif

    // 6. Engine multiplayer runtime + Luau net bindings: host/join/tick/inputs/players over UDP.
    {
        platform::HeadlessPlatformHost host_s;
        platform::HeadlessPlatformHost host_c;
        EngineConfig cfg;
        cfg.enable_webgpu = false;
        MoonLiteEngine server(host_s, cfg);
        MoonLiteEngine client(host_c, cfg);
        ML_CHECK(server.initialize().has_value());
        ML_CHECK(client.initialize().has_value());
        const uint16_t port = server.net_host(0);
        ML_CHECK(port > 0);
        ML_CHECK(server.net_bound_port() == port);
        ML_CHECK(server.net_connected());
        auto join_script = client.luau().exec_source(
            "assert(moonlite.net_join('127.0.0.1:" + std::to_string(port) + "'), 'net_join')\n"
            "assert(moonlite.net_connected(), 'client connected flag')\n",
            "net_join_lua");
        ML_CHECK(join_script.has_value());
        for (int f = 0; f < 8; ++f) {
            server.tick(1.0 / 60.0);
            client.tick(1.0 / 60.0);
        }
        script::NetPlayerPacket splayers[16]{};
        script::NetPlayerPacket cplayers[16]{};
        ML_CHECK(server.net_poll_players(std::span<script::NetPlayerPacket>(splayers, 16)) == 1);
        ML_CHECK(client.net_poll_players(std::span<script::NetPlayerPacket>(cplayers, 16)) == 1);
        ML_CHECK(client.net_local_id() != 0);
        auto net_input = client.luau().exec_source(
            "assert(moonlite.net_send_input(1.0, 0.0), 'send input')\n"
            "local players = moonlite.net_players()\n"
            "assert(#players >= 1, 'client snapshot players')\n",
            "net_input_lua");
        ML_CHECK(net_input.has_value());
        for (int f = 0; f < 8; ++f) {
            server.tick(1.0 / 60.0);
            client.tick(1.0 / 60.0);
        }
        script::NetPlayerPacket moved[16]{};
        const size_t n = server.net_poll_players(std::span<script::NetPlayerPacket>(moved, 16));
        ML_CHECK(n == 1);
        if (n == 1) ML_CHECK(moved[0].position[0] > 0.0f);
        auto table_probe = client.luau().exec_source(
            "local players = moonlite.net_players()\n"
            "assert(#players >= 1 and players[1].x ~= nil and players[1].id ~= nil)\n",
            "net_players_table_lua");
        ML_CHECK(table_probe.has_value());
        client.net_disconnect();
        ML_CHECK(!client.net_connected());
        server.net_disconnect();
        ML_CHECK(!server.net_connected());
    }

    std::printf("  Host Protocol v1  : hello/cloud/leaderboard/IAP/multiplayer envelopes + base64 + responses\n");
    std::printf("  Netcode           : 16 peers, 17th rejected, prediction/reconciliation + snapshot interpolation\n");
    std::printf("  UGC mods          : MLSG signature gate + memory fuse + CPU watchdog fuse + no capabilities\n");
    std::printf("  Store samples     : Core Breach + Relay Arena pure-Luau multiplayer boot verified (when game-samples checkout is present)\n");
}

#if MOONLITE_HAS_FORGE_LIB
void test_m1_luau_lsp_scaffold() {
    using namespace moonlite;
    std::printf("[Test] M1 luau-lsp project scaffold (forge new -> runs out of the box)...\n");

    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "moonlite_m1_scaffold";
    std::error_code ec;
    fs::remove_all(dir, ec);

    auto read_text = [](const fs::path& p) {
        std::string out;
        if (std::FILE* f = std::fopen(p.string().c_str(), "rb")) {
            char buf[4096];
            size_t n = 0;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
            std::fclose(f);
        }
        return out;
    };

    forge::ProjectScaffoldOptions opts;
    opts.dir = dir.string();
    opts.title = "Scaffold Demo";
    const auto scaffolded = forge::scaffold_project(opts);
    ML_CHECK(scaffolded.has_value());
    if (!scaffolded) {
        const auto msg = scaffolded.error().message;
        std::fprintf(stderr, "  scaffold failed: %.*s\n", static_cast<int>(msg.size()), msg.data());
        return;
    }

    // 1. Every file luau-lsp and the runtime need is present
    const char* expected[] = {
        "scripts/main.luau", "scenes/main.scene", "moonlite.d.luau",
        "sourcemap.json", ".vscode/settings.json", ".vscode/extensions.json", "moonlite.json",
    };
    for (const char* rel : expected) ML_CHECK(fs::exists(dir / rel));
    ML_CHECK(!fs::exists(dir / "scenes" / "main.scene.txt"));

    // 2. luau-lsp wiring: sourcemap require resolution + engine type definitions
    const std::string settings = read_text(dir / ".vscode" / "settings.json");
    ML_CHECK(settings.find("luau-lsp.sourcemap.sourcemapFile") != std::string::npos);
    ML_CHECK(settings.find("sourcemap.json") != std::string::npos);
    ML_CHECK(settings.find("moonlite.d.luau") != std::string::npos);
    ML_CHECK(settings.find("\"moonlite\"") != std::string::npos);
    ML_CHECK(read_text(dir / ".vscode" / "extensions.json").find("JohnnyMorganz.luau-lsp") !=
             std::string::npos);
    const std::string sourcemap = read_text(dir / "sourcemap.json");
    ML_CHECK(sourcemap.find("requirePathAliases") != std::string::npos);
    ML_CHECK(sourcemap.find("scripts/main") != std::string::npos);

    // 3. The type definitions are exactly what the engine generates
    const std::string dts = read_text(dir / "moonlite.d.luau");
    ML_CHECK(dts == script::LuauVm::generate_d_luau());
    ML_CHECK(dts.find("export type InputState") != std::string::npos);
    ML_CHECK(dts.find("declare moonlite") != std::string::npos);

    // 4. The generated entry module compiles
    const std::string entry_src = read_text(dir / "scripts" / "main.luau");
    ML_CHECK(script::LuauVm::compile_source(entry_src, 2).has_value());

    // 5. The scaffolded project boots and ticks with no build step (scheduler + bindings alive)
    {
        platform::HeadlessPlatformHost host;
        EngineConfig cfg;
        cfg.enable_webgpu = false;
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());
        ML_CHECK(engine.boot_project_dir(dir.string(), "main").has_value());
        ML_CHECK(engine.scenes().scene_entity_count("Main") == 2);
        for (int f = 0; f < 180; ++f) engine.tick(1.0 / 60.0);
        const auto probe = engine.luau().exec_source(
            "assert(persistent.frames == 180, 'on_update ran every frame')\n"
            "assert(persistent.fx_fired == true, 'moonlite.task + wait fired the FX burst')\n",
            "scaffold_probe");
        ML_CHECK(probe.has_value());
        if (!probe) {
            const auto msg = probe.error().message;
            std::fprintf(stderr, "  scaffold probe failed: %.*s\n", static_cast<int>(msg.size()),
                         msg.data());
        }
    }

    // 6. Custom entry module, and refusal to clobber a non-empty directory
    const fs::path dir2 = fs::temp_directory_path() / "moonlite_m1_scaffold_entry";
    fs::remove_all(dir2, ec);
    forge::ProjectScaffoldOptions opts2;
    opts2.dir = dir2.string();
    opts2.title = "Custom Entry";
    opts2.entry = "game";
    ML_CHECK(forge::scaffold_project(opts2).has_value());
    ML_CHECK(fs::exists(dir2 / "scripts" / "game.luau"));
    ML_CHECK(read_text(dir2 / "sourcemap.json").find("scripts/game") != std::string::npos);
    ML_CHECK(!forge::scaffold_project(opts2).has_value()); // non-empty target is refused
    ML_CHECK(!forge::scaffold_project(forge::ProjectScaffoldOptions{}).has_value()); // no dir

    std::printf("  Scaffold          : %zu files, luau-lsp wiring + out-of-the-box run verified\n",
                sizeof(expected) / sizeof(expected[0]));
}

// ---- M4 Forge visual editor: hierarchy, picking, gizmo, inspector undo, PIE rollback ----
void test_m4_forge_editor() {
    using namespace moonlite;
    std::printf("[Test] M4 Forge editor: hierarchy/picking/gizmo/inspector/PIE rollback...\n");

    EcsWorld world;
    forge::EditorSession editor(world);
    Transform cube_t{};
    cube_t.position = {0.0f, 0.0f, 0.0f};
    cube_t.scale = {1.0f, 1.0f, 1.0f};
    const EntityId cube = editor.create_entity("Cube", cube_t);
    ML_CHECK(!cube.is_null());
    Transform lamp_t{};
    lamp_t.position = {3.0f, 0.0f, 0.0f};
    lamp_t.scale = {0.4f, 0.4f, 0.4f};
    const EntityId lamp = editor.create_entity("Lamp", lamp_t);
    ML_CHECK(editor.set_parent(lamp, cube));

    // 1. Hierarchy tree with depth/selection flags.
    auto rows = editor.hierarchy();
    ML_CHECK(rows.size() == 2);
    bool saw_cube = false, saw_lamp = false;
    for (const auto& row : rows) {
        if (row.name == "Cube") { saw_cube = true; ML_CHECK(row.depth == 0); }
        if (row.name == "Lamp") { saw_lamp = true; ML_CHECK(row.depth == 1); ML_CHECK(row.parent == cube); }
    }
    ML_CHECK(saw_cube && saw_lamp);

    // 2. Attach components and edit material/light with undo/redo.
    ML_CHECK(editor.attach_mesh(cube, 1u, 2u));
    RenderMaterial mat{};
    mat.base_color = {0.2f, 0.4f, 0.6f};
    mat.roughness = 0.9f;
    mat.metallic = 0.1f;
    ML_CHECK(editor.set_material(cube, mat, true));
    LightComponent light{};
    light.color = {1.0f, 0.8f, 0.5f};
    light.intensity = 2.0f;
    light.radius = 12.0f;
    light.flags = 1u;
    ML_CHECK(editor.set_light(cube, light, true));

    forge::InspectorSnapshot insp{};
    ML_CHECK(editor.inspect_entity(cube, insp));
    ML_CHECK(insp.valid && insp.has_mesh && insp.has_material && insp.has_light);
    ML_CHECK(std::fabs(insp.material.roughness - 0.9f) < 1e-5f);
    ML_CHECK(std::fabs(insp.light.intensity - 2.0f) < 1e-5f);

    LightComponent brighter = light;
    brighter.intensity = 5.0f;
    ML_CHECK(editor.set_light(cube, brighter, true));
    ML_CHECK(editor.inspect_entity(cube, insp) && std::fabs(insp.light.intensity - 5.0f) < 1e-5f);
    ML_CHECK(editor.undo_last());
    ML_CHECK(editor.inspect_entity(cube, insp) && std::fabs(insp.light.intensity - 2.0f) < 1e-5f);
    ML_CHECK(editor.redo_last());
    ML_CHECK(editor.inspect_entity(cube, insp) && std::fabs(insp.light.intensity - 5.0f) < 1e-5f);

    // 3. Viewport picking via camera ray.
    render::CameraState cam{};
    cam.position = {0.0f, 2.0f, 6.0f};
    cam.target = {0.0f, 0.0f, 0.0f};
    cam.fov_y_rad = 1.04719755f;
    cam.aspect = 1280.0f / 720.0f;
    const EntityId picked = editor.pick_entity(cam, 640.0f, 360.0f, 1280.0f, 720.0f);
    ML_CHECK(picked == cube);
    editor.select(picked);
    ML_CHECK(editor.selected() == cube);
    ML_CHECK(editor.pick_entity(cam, 2.0f, 2.0f, 1280.0f, 720.0f).is_null());

    float px = 0.0f, py = 0.0f;
    ML_CHECK(editor.world_to_screen(cam, cube_t.position, 1280.0f, 720.0f, px, py));
    ML_CHECK(std::fabs(px - 640.0f) < 1.0f && std::fabs(py - 360.0f) < 1.0f);

    // 4. 3D transform gizmo: translate/rotate/scale each coalesced into one undo command.
    ML_CHECK(editor.begin_gizmo_drag(cube, forge::GizmoMode::Translate, forge::GizmoAxis::X,
                                     editor.screen_ray(cam, 640.0f, 360.0f, 1280.0f, 720.0f)));
    float sx = 0.0f, sy = 0.0f;
    ML_CHECK(editor.world_to_screen(cam, {2.0f, 0.0f, 0.0f}, 1280.0f, 720.0f, sx, sy));
    ML_CHECK(editor.update_gizmo_drag(editor.screen_ray(cam, sx, sy, 1280.0f, 720.0f)));
    ML_CHECK(editor.end_gizmo_drag());
    ML_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x - 2.0f) < 0.2f);
    ML_CHECK(editor.undo_last());
    ML_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x) < 1e-4f);
    ML_CHECK(editor.redo_last());
    ML_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x - 2.0f) < 0.2f);

    // Rotation around Y from +X toward +Z.
    ML_CHECK(editor.set_transform(cube, cube_t, false));
    editor.undo().clear();
    ML_CHECK(editor.world_to_screen(cam, {1.0f, 0.0f, 0.0f}, 1280.0f, 720.0f, sx, sy));
    ML_CHECK(editor.begin_gizmo_drag(cube, forge::GizmoMode::Rotate, forge::GizmoAxis::Y,
                                     editor.screen_ray(cam, sx, sy, 1280.0f, 720.0f)));
    ML_CHECK(editor.world_to_screen(cam, {0.0f, 0.0f, 1.0f}, 1280.0f, 720.0f, sx, sy));
    ML_CHECK(editor.update_gizmo_drag(editor.screen_ray(cam, sx, sy, 1280.0f, 720.0f)));
    ML_CHECK(editor.end_gizmo_drag());
    const Quat rot = world.try_get<Transform>(cube)->rotation;
    ML_CHECK(std::fabs(rot.y) > 0.5f);
    ML_CHECK(editor.undo_last());
    ML_CHECK(std::fabs(world.try_get<Transform>(cube)->rotation.y) < 1e-4f);

    // Scale along X.
    editor.undo().clear();
    ML_CHECK(editor.world_to_screen(cam, {0.0f, 0.0f, 0.0f}, 1280.0f, 720.0f, sx, sy));
    ML_CHECK(editor.begin_gizmo_drag(cube, forge::GizmoMode::Scale, forge::GizmoAxis::X,
                                     editor.screen_ray(cam, sx, sy, 1280.0f, 720.0f)));
    ML_CHECK(editor.world_to_screen(cam, {1.0f, 0.0f, 0.0f}, 1280.0f, 720.0f, sx, sy));
    ML_CHECK(editor.update_gizmo_drag(editor.screen_ray(cam, sx, sy, 1280.0f, 720.0f)));
    ML_CHECK(editor.end_gizmo_drag());
    ML_CHECK(std::fabs(world.try_get<Transform>(cube)->scale.x - 2.0f) < 0.2f);
    ML_CHECK(editor.undo_last());
    ML_CHECK(std::fabs(world.try_get<Transform>(cube)->scale.x - 1.0f) < 1e-4f);

    // 5. Scene persistence (.scene binary) keeps names/components and reloads cleanly.
    const forge::SceneDocument doc = editor.capture_scene("M4Scene");
    ML_CHECK(doc.entities.size() == 2);
    auto bytes = doc.serialize();
    ML_CHECK(bytes.has_value());
    auto decoded = forge::SceneDocument::deserialize(*bytes);
    ML_CHECK(decoded.has_value() && decoded->entities.size() == 2);
    if (decoded) {
        EcsWorld world2;
        forge::EditorSession editor2(world2);
        ML_CHECK(editor2.load_scene(*decoded));
        auto rows2 = editor2.hierarchy();
        ML_CHECK(rows2.size() == 2);
        bool cube2 = false;
        for (const auto& row : rows2) {
            if (row.name == "Cube") {
                cube2 = true;
                forge::InspectorSnapshot snap{};
                ML_CHECK(editor2.inspect_entity(row.id, snap));
                ML_CHECK(snap.has_mesh && snap.has_material && snap.has_light);
            }
        }
        ML_CHECK(cube2);
    }

    // 6. Play-in-Editor mutation rollback restores transform/components/names.
    editor.undo().clear();
    ML_CHECK(editor.set_transform(cube, cube_t, false));
    ML_CHECK(editor.enter_play());
    ML_CHECK(editor.is_playing());
    if (auto* t = world.try_get_mut<Transform>(cube)) {
        t->position = {9.0f, 9.0f, 9.0f};
        t->scale = {4.0f, 4.0f, 4.0f};
    }
    ML_CHECK(editor.exit_play_rollback());
    ML_CHECK(!editor.is_playing());
    bool restored = false;
    auto rows_after = editor.hierarchy();
    ML_CHECK(rows_after.size() == 2);
    for (const auto& row : rows_after) {
        if (row.name == "Cube") {
            forge::InspectorSnapshot snap{};
            ML_CHECK(editor.inspect_entity(row.id, snap));
            if (std::fabs(snap.transform.position.x) < 1e-4f &&
                std::fabs(snap.transform.scale.x - 1.0f) < 1e-4f) {
                restored = true;
            }
        }
    }
    ML_CHECK(restored);

    // 7. Optional legacy EditorApp shell (MOONLITE_BUILD_EDITOR_HARNESS=ON).
#if defined(MOONLITE_HAS_EDITOR_HARNESS) && MOONLITE_HAS_EDITOR_HARNESS
    {
        namespace fs = std::filesystem;
        const fs::path proj = fs::temp_directory_path() / "moonlite_m4_editor_app";
        std::error_code ec;
        fs::remove_all(proj, ec);
        forge::ProjectScaffoldOptions sopts;
        sopts.dir = proj.string();
        sopts.title = "Editor App Demo";
        ML_CHECK(forge::scaffold_project(sopts).has_value());
        forge::EditorOptions eopts;
        eopts.project_dir = proj.string();
        eopts.enable_webgpu = false;
        eopts.width = 640;
        eopts.height = 360;
        eopts.max_frames = 2;
        forge::EditorApp app;
        auto init_res = app.initialize(std::move(eopts));
        ML_CHECK(init_res.has_value());
        if (init_res) {
            ML_CHECK(app.editor().hierarchy().size() >= 2);
            ML_CHECK(app.profiler_visible());
            app.set_profiler_visible(false);
            app.frame(1.0 / 60.0);
            ML_CHECK(app.frames_rendered() == 1);
            app.set_profiler_visible(true);
            app.frame(1.0 / 60.0);
            ML_CHECK(app.ui().last_frame_rect_count() > 0);
            ML_CHECK(app.ui().last_frame_text_count() >= 5);
            if (!app.editor().hierarchy().empty()) {
                app.editor().select(app.editor().hierarchy().front().id);
                ML_CHECK(app.editor().selected_valid());
            }
            ML_CHECK(app.save_scene());
            std::vector<std::byte> saved;
            if (std::FILE* f = std::fopen((proj / "scenes" / "main.scene").string().c_str(), "rb")) {
                std::fseek(f, 0, SEEK_END);
                const long sz = std::ftell(f);
                std::rewind(f);
                saved.resize(static_cast<size_t>(sz > 0 ? sz : 0));
                if (!saved.empty()) {
                    const size_t got = std::fread(saved.data(), 1, saved.size(), f);
                    ML_CHECK(got == saved.size());
                }
                std::fclose(f);
            }
            auto doc = forge::SceneDocument::deserialize(saved);
            ML_CHECK(doc.has_value() && doc->entities.size() >= 2);
        }
        fs::remove_all(proj, ec);
    }
#endif

    std::printf("  Forge editor      : hierarchy + GPU-era CPU pick + gizmo T/R/S undo + PIE rollback\n");
#if defined(MOONLITE_HAS_EDITOR_HARNESS) && MOONLITE_HAS_EDITOR_HARNESS
    std::printf("  Forge editor app  : project scene load + UiContext panels + profiler + save verified\n");
#else
    std::printf("  Forge editor app  : disabled (set MOONLITE_BUILD_EDITOR_HARNESS=ON to build visual harness)\n");
#endif
}
#endif

void test_localization_subsystem() {
    using namespace moonlite;
    std::printf("[Test] Localization subsystem (locales/catalogs/fallback/Luau bindings)...\n");

    // Pure registry behaviour
    localization::Localization loc("en-US");
    ML_CHECK(loc.locale() == "en-US");
    ML_CHECK(localization::Localization::normalize_locale(" zh_cn ") == "zh-CN");
    ML_CHECK(localization::Localization::normalize_locale("EN-us") == "en-US");
    ML_CHECK(localization::Localization::normalize_locale("zh-hans-cn") == "zh-Hans-CN");
    ML_CHECK(localization::Localization::normalize_locale("  ").empty());
    ML_CHECK(localization::Localization::normalize_locale("zh/C" ).empty());
    ML_CHECK(localization::Localization::base_language("zh-CN") == "zh");

    loc.register_locale("en-US", "English");
    loc.register_locale("zh-CN", "简体中文");
    ML_CHECK(loc.locales().size() == 2);
    loc.add_catalog_entry("en-US", "menu.start", "Start");
    loc.add_catalog_entry("en-US", "menu.only_en", "English only");
    loc.add_catalog_entry("zh-CN", "menu.start", "开始");
    ML_CHECK(loc.catalog_size("zh-CN") == 1);
    ML_CHECK(loc.translate("menu.start") == "Start");
    ML_CHECK(loc.translate("menu.only_en") == "English only");
    ML_CHECK(loc.translate("missing.key") == "missing.key");
    ML_CHECK(loc.has_key("menu.start") && !loc.has_key("missing.key"));

    // Locale switching with base-language resolution (zh / zh-Hans-CN -> zh-CN)
    ML_CHECK(loc.set_locale("zh-Hans-CN"));
    ML_CHECK(loc.locale() == "zh-CN");
    ML_CHECK(loc.translate("menu.start") == "开始");
    ML_CHECK(loc.translate("menu.only_en") == "English only"); // active locale falls back to en-US
    ML_CHECK(loc.set_locale("zh"));
    ML_CHECK(loc.locale() == "zh-CN");
    ML_CHECK(!loc.set_locale(""));
    ML_CHECK(loc.set_locale("fr-FR"));
    ML_CHECK(loc.locale() == "fr-FR");
    ML_CHECK(loc.translate("menu.start") == "Start"); // unknown locale -> fallback catalog
    const uint64_t rev_before = loc.revision();
    loc.set_locale("fr-FR");
    ML_CHECK(loc.revision() == rev_before);

    // Engine integration + Luau bindings
    {
        platform::HeadlessPlatformHost host;
        EngineConfig cfg{};
        cfg.enable_webgpu = false;
        cfg.render_to_surface = false;
        cfg.enable_native_audio = false;
        cfg.enable_profiler = false;
        cfg.script_config.default_cpu_deadline_ms = 20.0;
        cfg.dev_flags = {{"locale", "zh-CN"}};
        MoonLiteEngine engine(host, cfg);
        ML_CHECK(engine.initialize().has_value());
        ML_CHECK(engine.localization().locale() == "zh-CN");
        auto& vm = engine.luau();
        ML_CHECK(vm.exec_source(R"LUA(
assert(moonlite.get_locale() == "zh-CN")
moonlite.register_locale("zh-CN", "简体中文")
moonlite.register_locale("en-US", "English")
local n_zh = moonlite.load_catalog("zh-CN", { ["menu.start"] = "开始", ["hud.hp"] = "生命 {value}" })
assert(n_zh == 2, tostring(n_zh))
local n_en = moonlite.load_catalog("en-US", { ["menu.start"] = "Start", ["hud.hp"] = "HP {value}" })
assert(n_en == 2, tostring(n_en))
assert(moonlite.tr("menu.start") == "开始")
assert(moonlite.tr("unknown.key") == "unknown.key")
local list = moonlite.locales()
assert(#list == 2, tostring(#list))
assert(list[1].code == "zh-CN" and list[1].name == "简体中文", tostring(list[1].code))
assert(moonlite.set_locale("en-US") == true)
assert(moonlite.get_locale() == "en-US")
assert(moonlite.tr("menu.start") == "Start")
assert(moonlite.tr("hud.hp") == "HP {value}")
assert(moonlite.set_locale("zh-cn") == true)
assert(moonlite.get_locale() == "zh-CN")
assert(moonlite.set_locale("zh_CN") == true)
assert(moonlite.get_locale() == "zh-CN")
assert(moonlite.set_locale("!") == false)
assert(moonlite.measure_text("ABC", 1.0) > 0)
assert(moonlite.measure_text("中文", 1.0) > 0)
)LUA", "i18n_bindings").has_value());
        ML_CHECK(engine.localization().translate("menu.start") == "开始");
        ML_CHECK(vm.exec_source("assert(moonlite.tr('menu.start') == '开始')", "i18n_bindings_check").has_value());
    }
}

void test_webgl2_capabilities_and_shaders() {
    using namespace moonlite;

    rhi::AdapterCapabilities gl2_caps;
    gl2_caps.backend = rhi::GraphicsBackend::WebGL2;
    gl2_caps.supports_compute = false;
    gl2_caps.supports_storage_buffers = false;
    gl2_caps.supports_indirect_draw = false;
    gl2_caps.supports_indirect_first_instance = false;
    gl2_caps.supports_r32uint_render_target = false;
    gl2_caps.supports_color_buffer_float = true;
    gl2_caps.software_adapter = false;
    gl2_caps.recommended_tier = rhi::QualityTier::Medium;
    gl2_caps.adapter_name = "SimulatedWebGL2";

    ML_CHECK(gl2_caps.is_webgl2());
    ML_CHECK(!gl2_caps.is_software_adapter());
    ML_CHECK(gl2_caps.resolution_scale() > 0.5f);

    const char* const glsl_sources[] = {
        render::webgl2_shaders::kPbrForwardLiteGlslVs,
        render::webgl2_shaders::kPbrForwardLiteGlslFs,
        render::webgl2_shaders::kPostFxLiteGlslVs,
        render::webgl2_shaders::kPostFxLiteGlslFs,
        render::webgl2_shaders::kUiOverlayGlslVs,
        render::webgl2_shaders::kUiOverlayGlslFs,
        render::webgl2_shaders::kSkyboxGlslVs,
        render::webgl2_shaders::kSkyboxGlslFs,
        render::webgl2_shaders::kObjectIdPickGlslVs,
        render::webgl2_shaders::kObjectIdPickGlslFs,
        render::webgl2_shaders::kEditorGizmoGlslVs,
        render::webgl2_shaders::kEditorGizmoGlslFs,
    };
    for (const char* src : glsl_sources) {
        ML_CHECK(src != nullptr);
        ML_CHECK(std::string_view(src).find("#version 300 es") != std::string_view::npos);
    }

    rhi::RhiDevice rhi(gl2_caps);
    EcsWorld world;
    const EntityId cube = world.spawn();
    world.add_component(cube, Transform{{0.0f, 0.0f, 0.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1});
    world.add_component(cube, WorldTransform{});
    world.add_component(cube, MeshRenderer{1, 1, 1});
    TransformSystem transforms;
    transforms.update(world);

    render::ForwardPlusRenderer renderer;
    ML_CHECK(renderer.initialize(rhi, false).has_value());
    rhi::RenderGraph rg;
    render::CameraState cam;
    cam.position = {0.0f, 1.5f, 4.0f};
    cam.target = {0.0f, 0.0f, 0.0f};
    renderer.build_and_render(rhi, rg, world, transforms, cam, {}, 320, 240);

    const auto& rstats = renderer.last_stats();
    ML_CHECK(rstats.csm_cascades == 0);
    ML_CHECK(!rstats.gtao_enabled);
    ML_CHECK(!rstats.bloom_enabled);
    ML_CHECK(!rstats.hiz_enabled);
    ML_CHECK(rstats.visible_instances == 1);
    ML_CHECK(rstats.executed_passes > 0);
    ML_CHECK(rhi.stats().compute_dispatches_this_frame == 0);
}

} // namespace

int main() {
    test_core_and_blake3();
    test_ecs_and_quarantine();
    test_luau_trampoline_and_resources();
    test_luau_sandbox_isolation_and_rollback();
    test_buffer_protocol_and_steady_gc();
    test_gpak_rendergraph_physics_anim_audio();
#if !defined(__EMSCRIPTEN__) && MOONLITE_HAS_WEBGPU
    test_real_webgpu_slang_forward_plus();
#endif
#if MOONLITE_HAS_FORGE_LIB
    test_forge_gltf_and_websocket_hot_reload();
    test_m1_asset_hot_reload();
    test_m1_luau_lsp_scaffold();
#endif
    test_extended_subsystems_and_security();
    test_p0_p1_production_features();
    test_m1_scene_data_model();
    test_m1_script_bindings();
    test_localization_subsystem();
    test_m1_core_breach_luau();
    test_m2_native_audio_output();
    test_m2_ogg_opus_decoder();
    test_m2_gamepad_and_touch_input();
    test_m2_http_range_streaming();
    test_m3_pbr_compression_and_ui();
    test_m4_navmesh_debugger_and_profiler();
#if MOONLITE_HAS_FORGE_LIB
    test_m4_forge_editor();
#endif
    test_m5_host_protocol_netcode_and_mods();
    test_webgl2_capabilities_and_shaders();
    run_benchmarks();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nFAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nALL MOONLITE TESTS PASSED!\n");
    return 0;
}
