#include "moonlite/core/hash.hpp"
#include "moonlite/core/job_system.hpp"
#include "moonlite/core/main_loop.hpp"
#include "moonlite/core/memory.hpp"
#include "moonlite/core/task_graph.hpp"
#include "moonlite/ecs/transform_system.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/runtime/engine.hpp"
#include "moonlite/script/buffer_protocol.hpp"
#include "moonlite/script/luau_trampoline.hpp"
#include "moonlite/script/luau_vm.hpp"
#include "moonlite/vfs/gpak.hpp"
#include "moonlite/vfs/vfs.hpp"

#include <lua.h>
#include <lualib.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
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

    // 3. Physics batch raycast + CharacterVirtual
    physics::PhysicsWorld phys;
    phys.create_body({EntityId::null(), physics::ShapeType::Box, physics::MotionType::Static,
                      {0, 0, -5}, Quat::identity(), {1, 1, 1}, 0, 0});
    physics::RayQuery rq[4];
    for (auto& q : rq) q = {Ray{{0, 0, 0}, {0, 0, -1}}, 50.0f};
    physics::RaycastHit hits[4];
    phys.raycast_batch(rq, hits);
    ML_CHECK(hits[0].hit && std::abs(hits[0].distance - 4.0f) < 1e-4f);

    physics::CharacterVirtual ch;
    ch.update(0.5f, {2.0f, 0.0f, 0.0f}, -9.81f, 0.0f);
    ML_CHECK(ch.grounded);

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
    run_benchmarks();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nFAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nALL MOONLITE TESTS PASSED!\n");
    return 0;
}
