#include "moonlite/core/hash.hpp"
#include "moonlite/core/job_system.hpp"
#include "moonlite/core/main_loop.hpp"
#include "moonlite/core/memory.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/render/ktx2_asset.hpp"
#include "moonlite/render/mesh_asset.hpp"
#include "moonlite/runtime/engine.hpp"
#include "moonlite/script/buffer_protocol.hpp"
#include "moonlite/script/luau_trampoline.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"
#include "moonlite/vfs/vfs.hpp"

#if MOONLITE_HAS_FORGE_LIB
#include "asset_importer.hpp"
#include "hot_reload_ws.hpp"
#include "scene_editor.hpp"
#endif

#include <lua.h>
#include <lualib.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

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
        {{1.5f, 2.0f, 2.0f}, 15.0f, {1.0f, 0.9f, 0.8f}, 6.0f},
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
    auto packed_ktx = render::Ktx2Texture::pack_rgba8(16, 16, ktx_px, true, true);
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
        sink += world.is_alive(ids[static_cast<size_t>(i) & 1023u]) ? 1u : 0u;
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

} // namespace

int main() {
    test_core_and_blake3();
    test_ecs_and_quarantine();
    test_luau_trampoline_and_resources();
    test_luau_sandbox_isolation_and_rollback();
    test_buffer_protocol_and_steady_gc();
    test_gpak_rendergraph_physics_anim_audio();
#if !defined(__EMSCRIPTEN__)
    test_real_webgpu_slang_forward_plus();
#endif
#if MOONLITE_HAS_FORGE_LIB
    test_forge_gltf_and_websocket_hot_reload();
#endif
    test_extended_subsystems_and_security();
    run_benchmarks();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nFAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nALL MOONLITE TESTS PASSED!\n");
    return 0;
}
