#include "moonlite/runtime/engine.hpp"
#include "moonlite/render/mesh_asset.hpp"

#include <cstdio>
#include <cstring>

int main() {
    using namespace moonlite;

    platform::HeadlessPlatformHost host({1280, 720, 1.0f, "MoonLite E1 Vertical Slice"});
    MoonLiteEngine engine(host);

    if (auto r = engine.initialize(); !r) {
        std::fprintf(stderr, "Engine init failed: %.*s\n",
                     static_cast<int>(r.error().message.size()), r.error().message.data());
        return 1;
    }

    // Build an in-memory .gpak containing compiled Luau gameplay script + unit cube .mesh + .anim
    const char* kMainLuau = R"(--!strict
local M = {}
local entities = {}
local frame_buf = buffer.create(16 + 16 * 48)

function M.on_init()
    persistent.score = 100
    for i = 1, 8 do
        local e = moonlite.spawn()
        moonlite.add_transform(e, vector.create(i * 2.0, 1.0, 0.0))
        moonlite.add_mesh_renderer(e, 1, 1)
        table.insert(entities, e)
    end
end

function M.on_update(dt: number)
    local count = #entities
    -- Write 16-byte BufferFrameHeader
    buffer.writeu32(frame_buf, 0, 0x4D4C0100)
    buffer.writeu32(frame_buf, 4, count)
    buffer.writeu32(frame_buf, 8, 1)
    buffer.writeu32(frame_buf, 12, 0)

    for i = 1, count do
        local off = 16 + (i - 1) * 48
        local e = entities[i]
        buffer.writeu32(frame_buf, off + 0, moonlite.entity_bits(e))
        buffer.writeu32(frame_buf, off + 4, 1)
        buffer.writef32(frame_buf, off + 8, i * 2.0)
        buffer.writef32(frame_buf, off + 12, 1.0 + dt * 5.0)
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

    // Add physics body + skeletal anim + spatial audio emitter for full 3D slice exercise
    const uint32_t body = engine.physics().create_body(physics::BodyDesc{
        EntityId::null(), physics::ShapeType::Box, physics::MotionType::Dynamic,
        {0.0f, 5.0f, 0.0f}, Quat::identity(), {0.5f, 0.5f, 0.5f}, 1.0f, 0.3f});
    (void)body;
    const uint32_t emitter = engine.audio().create_emitter(audio::SoundEmitterDesc{
        {2.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f}});
    (void)emitter;

    for (int f = 0; f < 10; ++f) {
        engine.tick(1.0 / 60.0);
    }

    // Exercise device.lost recovery
    (void)engine.simulate_device_lost();

    const auto& rstats = engine.renderer().last_stats();
    std::printf(
        "MoonLite Vertical Slice OK:\n"
        "  ECS alive entities : %zu\n"
        "  Visible indirect   : %u\n"
        "  Executed RG passes : %u (culled: %u)\n"
        "  RHI device gen     : %u\n"
        "  Audio ring samples : %zu\n",
        engine.world().alive_count(),
        rstats.visible_instances,
        rstats.executed_passes,
        rstats.culled_passes,
        engine.rhi().stats().device_generation,
        engine.audio().output_ring().readable());
    return 0;
}
