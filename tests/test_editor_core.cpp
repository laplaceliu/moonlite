#include "moonlite/editor/editor_core.hpp"
#include "moonlite/editor/reflection_export.hpp"
#include "moonlite/editor/studio_runtime.hpp"
#include "moonlite/editor/studio_snapshot.hpp"
#include "moonlite/ecs/components.hpp"
#include "moonlite/ecs/reflection.hpp"
#include "moonlite/platform/platform_host.hpp"
#include "moonlite/platform/worker_platform_host.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

#define EC_CHECK(expr)                                                           \
    do {                                                                         \
        if (!(expr)) {                                                           \
            std::fprintf(stderr, "EDITOR CORE CHECK FAILED: %s (%s:%d)\n",       \
                         #expr, __FILE__, __LINE__);                             \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

void test_editor_session_core() {
    using namespace moonlite;
    EcsWorld world;
    editor::EditorSession session(world);

    const EntityId cube = session.create_entity("Cube", Transform{{0.0f, 1.0f, 0.0f}, Quat::identity(), {1, 1, 1}, 1});
    EC_CHECK(!cube.is_null());
    EC_CHECK(session.hierarchy().size() == 1);
    EC_CHECK(session.entity_name(cube) == "Cube");

    // Transform undo/redo
    Transform moved = *world.try_get<Transform>(cube);
    moved.position = {2.0f, 1.0f, 0.0f};
    EC_CHECK(session.set_transform(cube, moved, true));
    EC_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x - 2.0f) < 1e-4f);
    EC_CHECK(session.undo_last());
    EC_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x) < 1e-4f);
    EC_CHECK(session.redo_last());
    EC_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x - 2.0f) < 1e-4f);

    // Gizmo translate drag commits one undo entry
    session.set_transform(cube, Transform{{0, 1, 0}, Quat::identity(), {1, 1, 1}, 1}, false);
    session.undo().clear();
    render::CameraState cam{};
    cam.position = {0.0f, 2.0f, 6.0f};
    cam.target = {0.0f, 0.0f, 0.0f};
    float px = 0.0f, py = 0.0f;
    EC_CHECK(session.world_to_screen(cam, {0.0f, 1.0f, 0.0f}, 1280.0f, 720.0f, px, py));
    EC_CHECK(session.begin_gizmo_drag(cube, editor::GizmoMode::Translate, editor::GizmoAxis::X,
                                      session.screen_ray(cam, px, py, 1280.0f, 720.0f)));
    float px2 = px + 80.0f;
    EC_CHECK(session.update_gizmo_drag(session.screen_ray(cam, px2, py, 1280.0f, 720.0f)));
    EC_CHECK(session.end_gizmo_drag());
    EC_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x) > 0.01f);
    EC_CHECK(session.undo_last());
    EC_CHECK(std::fabs(world.try_get<Transform>(cube)->position.x) < 1e-4f);

    // Scene capture / restore preserves names and play rollback
    auto scene = session.capture_scene("Core");
    auto bytes = scene.serialize();
    EC_CHECK(bytes.has_value());
    auto decoded = editor::SceneDocument::deserialize(*bytes);
    EC_CHECK(decoded.has_value());
    if (decoded) {
        EC_CHECK(decoded->name == "Core");
        EC_CHECK(decoded->entities.size() == 1);
        EC_CHECK(decoded->entities[0].name == "Cube");
    }

    EC_CHECK(session.enter_play());
    session.create_entity("Temp", Transform{{5, 0, 0}, Quat::identity(), {1, 1, 1}, 1});
    EC_CHECK(session.hierarchy().size() == 2);
    EC_CHECK(session.exit_play_rollback());
    const auto restored = session.hierarchy();
    EC_CHECK(restored.size() == 1);
    EC_CHECK(session.entity_name(restored[0].id) == "Cube");
}

void test_studio_runtime_headless() {
    using namespace moonlite;
    editor::StudioRuntimeConfig cfg{};
    cfg.width = 320;
    cfg.height = 180;
    cfg.enable_jolt = true;
    cfg.enable_scripting = true;

    editor::StudioRuntime runtime(cfg);
    platform::HeadlessPlatformHost host(platform::ViewportConfig{320, 180, 1.0f, "test"});
    auto init = runtime.initialize(host);
    EC_CHECK(init.has_value());
    EC_CHECK(runtime.initialized());

    const char* hello_src = "return {}\n";
    std::vector<std::byte> hello_bytes(reinterpret_cast<const std::byte*>(hello_src),
                                       reinterpret_cast<const std::byte*>(hello_src) + 10);
    runtime.vfs().put_overlay_file("scripts/hello.luau", std::move(hello_bytes));
    EC_CHECK(runtime.vfs().exists("scripts/hello.luau"));

    const EntityId cube = runtime.editor().create_entity(
        "Cube", Transform{{0.0f, 1.0f, 0.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1});
    EC_CHECK(runtime.editor().attach_mesh(cube, 1, 1));
    for (int i = 0; i < 3; ++i) EC_CHECK(runtime.tick(1.0 / 60.0) >= 0);

    auto saved = runtime.save_scene("RuntimeScene");
    EC_CHECK(saved.has_value());
    if (saved) {
        auto parsed = editor::SceneDocument::deserialize(*saved);
        EC_CHECK(parsed.has_value());
        if (parsed) EC_CHECK(parsed->entities.size() == 1);
    }

    EC_CHECK(runtime.play_control(1)); // Play
    EC_CHECK(runtime.is_playing());
    EC_CHECK(runtime.play_control(2)); // Pause
    EC_CHECK(runtime.is_paused());
    EC_CHECK(runtime.play_control(3)); // Step
    (void)runtime.tick(1.0 / 60.0);
    EC_CHECK(runtime.play_control(0)); // Eject / rollback
    EC_CHECK(!runtime.is_playing());
    EC_CHECK(runtime.editor().hierarchy().size() == 1);

    // Command bus JSON dispatch + undo/redo through StudioRuntime
    {
        auto created = runtime.commands().dispatch_json(
            R"([{"type":"EntityCreate","label":"AI Hero","jsonArgs":{"name":"Hero","position":[2,3,4]}}])");
        EC_CHECK(created.ok && created.applied == 1);
        EC_CHECK(runtime.editor().hierarchy().size() == 2);
        EC_CHECK(runtime.commands().can_undo());
        EC_CHECK(runtime.commands().undo());
        EC_CHECK(runtime.editor().hierarchy().size() == 1);
        EC_CHECK(runtime.commands().redo());
        EC_CHECK(runtime.editor().hierarchy().size() == 2);
    }

    runtime.shutdown();
    EC_CHECK(!runtime.initialized());
}

void test_reflection_and_schema() {
    using namespace moonlite;
    const auto& transform = ecs::schema_of<Transform>();
    EC_CHECK(std::string_view(transform.name) == "Transform");
    EC_CHECK(transform.field_count == 3);
    const ecs::FieldDesc* pos = ecs::find_field(transform, "position");
    EC_CHECK(pos != nullptr);
    if (pos) {
        EC_CHECK(pos->offset == offsetof(Transform, position));
        EC_CHECK(pos->type == ecs::FieldType::Vec3);
    }
    const auto* material = ecs::find_component_schema("RenderMaterial");
    EC_CHECK(material != nullptr);
    EC_CHECK(ecs::find_component_schema(ecs::schema_of<RenderMaterial>().id) != nullptr);
    const ecs::FieldDesc* roughness = material ? ecs::find_field(*material, "roughness") : nullptr;
    EC_CHECK(roughness != nullptr && roughness->offset == offsetof(RenderMaterial, roughness));
    const std::string schema = editor::export_reflection_schema_json();
    EC_CHECK(schema.find("\"Transform\"") != std::string::npos);
    EC_CHECK(schema.find("\"RenderMaterial\"") != std::string::npos);
    EC_CHECK(schema.find("\"roughness\"") != std::string::npos);
}

void test_editor_command_bus() {
    using namespace moonlite;
    EcsWorld world;
    editor::EditorSession session(world);
    editor::EditorCommandBus bus(world, session);
    bus.set_merge_window_ms(300);

    auto created = bus.dispatch_json(
        R"([{"type":"EntityCreate","label":"Create Cube","jsonArgs":{"name":"Cube","position":[1,2,3],"scale":[2,2,2]}}])");
    EC_CHECK(created.ok && created.applied == 1);
    EC_CHECK(session.hierarchy().size() == 1);
    const EntityId id = session.hierarchy().front().id;
    EC_CHECK(session.entity_name(id) == "Cube");
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.y - 2.0f) < 1e-4f);
    EC_CHECK(bus.can_undo());

    const std::string ref = "{\"index\":" + std::to_string(id.index) + ",\"generation\":" +
                            std::to_string(id.gen) + "}";
    const std::string merge_key = "transform:" + std::to_string(id.index) + ":position";
    const std::string move1 = "[{\"type\":\"TransformSet\",\"label\":\"Move\",\"entity\":" + ref +
                              ",\"mergeKey\":\"" + merge_key + "\",\"jsonArgs\":{\"position\":[4,2,3]}}]";
    const std::string move2 = "[{\"type\":\"TransformSet\",\"label\":\"Move\",\"entity\":" + ref +
                              ",\"mergeKey\":\"" + merge_key + "\",\"jsonArgs\":{\"position\":[5,2,3]}}]";
    EC_CHECK(bus.dispatch_json(move1).ok);
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.x - 4.0f) < 1e-4f);
    EC_CHECK(bus.dispatch_json(move2).ok);
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.x - 5.0f) < 1e-4f);
    EC_CHECK(bus.undo_labels().size() == 2); // create + coalesced move
    EC_CHECK(bus.undo());
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.x - 1.0f) < 1e-4f);
    EC_CHECK(bus.redo());
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.x - 5.0f) < 1e-4f);

    const std::string add_mat = "[{\"type\":\"ComponentAdd\",\"entity\":" + ref +
                                ",\"component\":\"RenderMaterial\",\"jsonArgs\":{\"base_color\":[0.2,0.3,0.4],\"roughness\":0.5,\"metallic\":0.1}}]";
    EC_CHECK(bus.dispatch_json(add_mat).ok);
    EC_CHECK(world.try_get<RenderMaterial>(id) != nullptr);
    EC_CHECK(std::fabs(world.try_get<RenderMaterial>(id)->roughness - 0.5f) < 1e-4f);
    const std::string set_rough = "[{\"type\":\"ComponentSetField\",\"entity\":" + ref +
                                  ",\"component\":\"RenderMaterial\",\"field\":\"roughness\",\"jsonArgs\":{\"value\":0.9}}]";
    EC_CHECK(bus.dispatch_json(set_rough).ok);
    EC_CHECK(std::fabs(world.try_get<RenderMaterial>(id)->roughness - 0.9f) < 1e-4f);
    EC_CHECK(bus.undo());
    EC_CHECK(std::fabs(world.try_get<RenderMaterial>(id)->roughness - 0.5f) < 1e-4f);
    EC_CHECK(bus.redo());

    const std::string select = "[{\"type\":\"SelectionSet\",\"entity\":" + ref + "}]";
    EC_CHECK(bus.dispatch_json(select).ok);
    EC_CHECK(session.selected() == id);

    const size_t labels_before_txn = bus.undo_labels().size();
    EC_CHECK(bus.begin_transaction("AI: move+rename"));
    const std::string txn_cmds =
        "[{\"type\":\"EntityRename\",\"entity\":" + ref + ",\"jsonArgs\":{\"name\":\"Hero\"}}," +
        "{\"type\":\"TransformSet\",\"entity\":" + ref + ",\"jsonArgs\":{\"position\":[9,8,7]}}]";
    auto txn_res = bus.dispatch_json(txn_cmds);
    EC_CHECK(txn_res.ok && txn_res.applied == 2);
    EC_CHECK(bus.commit_transaction());
    EC_CHECK(bus.undo_labels().size() == labels_before_txn + 1);
    EC_CHECK(session.entity_name(id) == "Hero");
    EC_CHECK(bus.undo());
    EC_CHECK(session.entity_name(id) == "Cube");
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.x - 5.0f) < 1e-4f);
    EC_CHECK(bus.redo());
    EC_CHECK(session.entity_name(id) == "Hero");
    EC_CHECK(std::fabs(world.try_get<Transform>(id)->position.x - 9.0f) < 1e-4f);

    const std::string bad = "[{\"type\":\"ComponentAdd\",\"entity\":" + ref +
                            ",\"component\":\"NoSuchComponent\",\"jsonArgs\":{}}]";
    auto bad_res = bus.dispatch_json(bad);
    EC_CHECK(!bad_res.ok);
}

void test_mscn_v2_and_prefab() {
    using namespace moonlite;
    SceneAsset scene{};
    scene.name = "Arena";
    scene.kind = SceneDocKind::Scene;
    SceneEntityTemplate lamp{};
    lamp.name = "Lamp";
    lamp.transform.position = {1.0f, 2.0f, 3.0f};
    lamp.has_mesh = true;
    lamp.mesh = MeshRenderer{2u, 3u, 1u};
    lamp.mesh_ref.guid = "8f14e45fceea167a5a36dedd4bea2543";
    lamp.mesh_ref.path = "assets/lamp.mesh";
    lamp.mesh_ref.runtime_id = 7u;
    lamp.material_ref.guid = "material-guid";
    lamp.material_ref.path = "assets/lamp.mat";
    lamp.has_light = true;
    lamp.light.color = {0.2f, 0.9f, 1.0f};
    lamp.light.intensity = 4.5f;
    scene.entities.push_back(lamp);

    const auto bytes = scene.serialize_binary();
    EC_CHECK(bytes.size() >= 12);
    uint32_t magic = 0;
    if (bytes.size() >= 4) std::memcpy(&magic, bytes.data(), sizeof(magic));
    EC_CHECK(magic == SceneAsset::kMagic);
    auto decoded = SceneAsset::deserialize_binary(bytes);
    EC_CHECK(decoded.has_value());
    if (decoded) {
        EC_CHECK(decoded->kind == SceneDocKind::Scene);
        EC_CHECK(decoded->name == "Arena");
        EC_CHECK(decoded->entities.size() == 1);
        if (!decoded->entities.empty()) {
            const auto& e = decoded->entities[0];
            EC_CHECK(e.name == "Lamp");
            EC_CHECK(e.has_light && std::fabs(e.light.intensity - 4.5f) < 1e-4f);
            EC_CHECK(e.mesh_ref.guid == "8f14e45fceea167a5a36dedd4bea2543");
            EC_CHECK(e.mesh_ref.path == "assets/lamp.mesh");
            EC_CHECK(e.mesh_ref.runtime_id == 7u);
            EC_CHECK(e.material_ref.guid == "material-guid");
        }
    }

    Prefab prefab;
    prefab.name = "CratePrefab";
    prefab.entities = scene.entities;
    const auto pbytes = prefab.serialize_binary();
    auto pdec = Prefab::deserialize_binary(pbytes);
    EC_CHECK(pdec.has_value());
    if (pdec) {
        EC_CHECK(pdec->name == "CratePrefab");
        EC_CHECK(pdec->entities.size() == 1);
        EC_CHECK(pdec->entities[0].mesh_ref.guid == lamp.mesh_ref.guid);
    }
    EC_CHECK(!Prefab::deserialize_binary(bytes).has_value());

    editor::SceneDocument prefab_doc = editor::SceneDocument::from_prefab(prefab);
    EC_CHECK(prefab_doc.kind == SceneDocKind::Prefab);
    auto prefab_serialized = prefab_doc.serialize();
    EC_CHECK(prefab_serialized.has_value());
    if (prefab_serialized) {
        auto roundtrip = editor::SceneDocument::load_scene_or_prefab(*prefab_serialized);
        EC_CHECK(roundtrip.has_value());
        if (roundtrip) {
            EC_CHECK(roundtrip->kind == SceneDocKind::Prefab);
            EC_CHECK(roundtrip->name == "CratePrefab");
            EC_CHECK(roundtrip->entities.size() == 1);
        }
    }

    // Legacy MLSC v1/v2 stream remains readable.
    std::vector<std::byte> legacy;
    auto put_u32 = [&](uint32_t v) {
        const auto* b = reinterpret_cast<const std::byte*>(&v);
        legacy.insert(legacy.end(), b, b + sizeof(v));
    };
    auto put_i32 = [&](int32_t v) { put_u32(static_cast<uint32_t>(v)); };
    auto put_str = [&](std::string_view s) {
        put_u32(static_cast<uint32_t>(s.size()));
        const auto* b = reinterpret_cast<const std::byte*>(s.data());
        legacy.insert(legacy.end(), b, b + s.size());
    };
    auto put_pod = [&](const auto& v) {
        const auto* b = reinterpret_cast<const std::byte*>(&v);
        legacy.insert(legacy.end(), b, b + sizeof(v));
    };
    put_u32(SceneAsset::kLegacyMagic);
    put_u32(2u);
    put_str("Legacy");
    put_u32(1u);
    put_str("Box");
    put_i32(-1);
    const Vec3 pos{1.0f, 2.0f, 3.0f};
    const Quat rot = Quat::identity();
    const Vec3 scale{1.0f, 1.0f, 1.0f};
    put_pod(pos);
    put_pod(rot);
    put_pod(scale);
    put_u32(0u);
    auto ldec = SceneAsset::deserialize_binary(legacy);
    EC_CHECK(ldec.has_value());
    if (ldec) {
        EC_CHECK(ldec->kind == SceneDocKind::Scene);
        EC_CHECK(ldec->name == "Legacy");
        EC_CHECK(ldec->entities.size() == 1);
        if (!ldec->entities.empty()) EC_CHECK(ldec->entities[0].name == "Box");
    }
}

void test_snapshot_ring() {
    using namespace moonlite;
    editor::StudioRuntimeConfig cfg{};
    cfg.enable_scripting = false;
    cfg.enable_jolt = false;
    editor::StudioRuntime runtime(cfg);
    platform::HeadlessPlatformHost host(platform::ViewportConfig{320, 180, 1.0f, "snapshot"});
    EC_CHECK(runtime.initialize(host).has_value());

    const EntityId cube = runtime.editor().create_entity(
        "Cube", Transform{{0.0f, 1.0f, 0.0f}, Quat::identity(), {1.0f, 1.0f, 1.0f}, 1});
    EC_CHECK(runtime.commands().dispatch_json(
        "[{\"type\":\"ComponentAdd\",\"entity\":{\"index\":" +
        std::to_string(cube.index) + ",\"generation\":" + std::to_string(cube.gen) +
        "},\"component\":\"RenderMaterial\",\"jsonArgs\":{\"roughness\":0.4}}]").ok);
    EC_CHECK(runtime.tick(1.0 / 60.0) >= 0);
    runtime.editor().select(cube);

    std::vector<uint8_t> ring(4096);
    EC_CHECK(runtime.publish_snapshot(ring));
    auto records = editor::read_snapshot_records(ring, false);
    EC_CHECK(records.size() >= 3);
    std::string entities, selection, profiler;
    for (const auto& rec : records) {
        const std::string payload(rec.payload.begin(), rec.payload.end());
        if (rec.type == editor::SnapshotRecordType::EntitySnapshot) entities = payload;
        else if (rec.type == editor::SnapshotRecordType::SelectionSnapshot) selection = payload;
        else if (rec.type == editor::SnapshotRecordType::ProfilerFrame) profiler = payload;
    }
    EC_CHECK(entities.find("\"Cube\"") != std::string::npos);
    EC_CHECK(entities.find("\"Transform\"") != std::string::npos);
    EC_CHECK(entities.find("\"RenderMaterial\"") != std::string::npos);
    EC_CHECK(selection.find("\"primary\":") != std::string::npos);
    EC_CHECK(profiler.find("\"scopes\":[") != std::string::npos);
    EC_CHECK(profiler.find("\"Render\"") != std::string::npos);
    EC_CHECK(profiler.find("\"archetypes\":[") != std::string::npos);
    EC_CHECK(profiler.find("\"passes\":[") != std::string::npos);
    auto advanced = editor::read_snapshot_records(ring, true);
    EC_CHECK(advanced.size() == records.size());
    EC_CHECK(editor::read_snapshot_records(ring, false).empty());
    // Publishing again appends to the existing ring instead of resetting the header.
    EC_CHECK(runtime.publish_snapshot(ring));
    auto appended = editor::read_snapshot_records(ring, true);
    EC_CHECK(appended.size() >= 3);

    // Small ring wrap/drop keeps framing valid, including pad records at the tail.
    std::vector<uint8_t> small(256);
    EC_CHECK(editor::SnapshotRingWriter::initialize(small));
    editor::SnapshotRingWriter writer(small);
    EC_CHECK(writer.valid());
    const uint32_t sizes[] = {24u, 64u, 96u, 40u, 120u, 16u};
    for (uint32_t i = 0; i < 24; ++i) {
        const char tag = static_cast<char>('A' + (i % 26));
        const std::string payload(sizes[i % 6], tag);
        (void)writer.write_record(editor::SnapshotRecordType::EntitySnapshot, payload);
    }
    auto small_records = editor::read_snapshot_records(small, true);
    EC_CHECK(!small_records.empty());
    for (const auto& rec : small_records) {
        EC_CHECK(!rec.payload.empty());
        if (rec.payload.empty()) continue;
        const uint8_t tag = rec.payload[0];
        for (uint8_t b : rec.payload) {
            EC_CHECK(b == tag);
        }
        const int idx = static_cast<int>(tag - 'A');
        EC_CHECK(idx >= 0 && idx < 26);
        if (idx >= 0 && idx < 26) {
            EC_CHECK(rec.payload.size() == sizes[idx % 6]);
        }
    }
    EC_CHECK(writer.dropped() > 0);

    runtime.shutdown();
}

void test_play_rollback_and_commands() {
    using namespace moonlite;
    editor::StudioRuntimeConfig cfg{};
    cfg.width = 320;
    cfg.height = 180;
    cfg.enable_jolt = true;
    cfg.enable_scripting = true;
    editor::StudioRuntime runtime(cfg);
    platform::HeadlessPlatformHost host(platform::ViewportConfig{320, 180, 1.0f, "play"});
    EC_CHECK(runtime.initialize(host).has_value());

    const char* script_src =
        "local M = {}\n"
        "function M.on_init(e, dt)\n"
        "    persistent.count = (persistent.count or 0) + 1\n"
        "    for i = 1, persistent.count do\n"
        "        local x = moonlite.spawn()\n"
        "        moonlite.add_transform(x, vector.create(i, 2, 3))\n"
        "    end\n"
        "end\n"
        "function M.on_update(e, dt)\n"
        "    persistent.updates = (persistent.updates or 0) + 1\n"
        "end\n"
        "return M\n";
    runtime.vfs().put_overlay_file(
        "scripts/spin.luau",
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(script_src),
                               reinterpret_cast<const std::byte*>(script_src) + std::strlen(script_src)));

    editor::SceneDocument doc;
    doc.name = "PlayScene";
    SceneEntityTemplate floor;
    floor.name = "Floor";
    floor.transform.position = {0.0f, 0.0f, 0.0f};
    floor.has_physics_body = true;
    floor.physics_body.shape = 1;
    floor.physics_body.motion = 0; // Static
    floor.physics_body.half_extents = {5.0f, 0.5f, 5.0f};
    floor.physics_body.restitution = 0.1f;
    floor.has_audio_emitter = true;
    floor.audio_emitter.gain = 0.5f;
    floor.audio_emitter.frequency_hz = 330.0f;
    floor.audio_emitter.loop = 1;
    floor.has_script = true;
    floor.script.module = "spin";
    doc.entities.push_back(floor);
    auto bytes = doc.serialize();
    EC_CHECK(bytes.has_value());
    EC_CHECK(runtime.open_scene(*bytes));
    EC_CHECK(runtime.editor().hierarchy().size() == 1);
    const auto floor_id = runtime.editor().hierarchy().front().id;
    const auto* floor_rb = runtime.world().try_get<RigidBodyComponent>(floor_id);
    EC_CHECK(floor_rb != nullptr);
    if (floor_rb) {
        EC_CHECK(std::fabs(floor_rb->half_extents.x - 5.0f) < 1e-4f);
        EC_CHECK(floor_rb->motion == 0);
    }
    const auto* floor_audio = runtime.world().try_get<AudioEmitterComponent>(floor_id);
    EC_CHECK(floor_audio != nullptr);
    if (floor_audio) EC_CHECK(std::fabs(floor_audio->gain - 0.5f) < 1e-4f);
    if (runtime.physics().using_jolt()) EC_CHECK(runtime.physics().body_count() == 1);

    runtime.editor().select(floor_id);

    // Titlebar Play/Pause/Step/Eject through the command bus.
    EC_CHECK(runtime.commands().dispatch_json(R"([{"type":"PlayEnter","label":"Play"}])").ok);
    EC_CHECK(runtime.is_playing());
    EC_CHECK(runtime.editor().hierarchy().size() == 2); // on_init spawned one entity
    EC_CHECK(runtime.commands().dispatch_json(R"([{"type":"PlayPause"}])").ok);
    EC_CHECK(runtime.is_paused());
    EC_CHECK(runtime.commands().dispatch_json(R"([{"type":"PlayStep"}])").ok);
    EC_CHECK(runtime.tick(1.0 / 60.0) >= 0);
    EC_CHECK(runtime.commands().dispatch_json(R"([{"type":"ScriptReload","module":"spin"}])").ok);
    if (const auto* tr = runtime.world().try_get<Transform>(floor_id)) {
        EC_CHECK(std::fabs(tr->position.y) < 1e-4f);
    }
    EC_CHECK(runtime.commands().dispatch_json(R"([{"type":"PlayExit","label":"Eject"}])").ok);
    EC_CHECK(!runtime.is_playing());
    EC_CHECK(runtime.editor().hierarchy().size() == 1);
    const auto restored = runtime.editor().hierarchy();
    EC_CHECK(restored.size() == 1 && restored.front().name == "Floor");
    EC_CHECK(runtime.editor().selected_valid());
    if (runtime.editor().selected_valid()) EC_CHECK(runtime.editor().entity_name(runtime.editor().selected()) == "Floor");
    const auto* restored_rb = runtime.world().try_get<RigidBodyComponent>(restored.front().id);
    EC_CHECK(restored_rb != nullptr && restored_rb->body_id != 0);
    if (runtime.physics().using_jolt()) EC_CHECK(runtime.physics().body_count() == 1);
    const auto* restored_audio = runtime.world().try_get<AudioEmitterComponent>(restored.front().id);
    EC_CHECK(restored_audio != nullptr && restored_audio->emitter_id == 0);
    if (restored_audio) EC_CHECK(std::fabs(restored_audio->gain - 0.5f) < 1e-4f);
    EC_CHECK(runtime.commands().undo_labels().empty());

    // Second Play starts from a fresh Luau VM (persistent.count reset to 1).
    EC_CHECK(runtime.play_control(1));
    EC_CHECK(runtime.editor().hierarchy().size() == 2);
    EC_CHECK(runtime.play_control(0));
    EC_CHECK(runtime.editor().hierarchy().size() == 1);

    runtime.shutdown();
}

void test_asset_resolver_and_scene_refs() {
    using namespace moonlite;
    editor::StudioRuntimeConfig cfg{};
    cfg.enable_scripting = false;
    cfg.enable_jolt = false;
    editor::StudioRuntime runtime(cfg);
    platform::HeadlessPlatformHost host(platform::ViewportConfig{320, 180, 1.0f, "assets"});
    EC_CHECK(runtime.initialize(host).has_value());

    auto mesh_bytes = render::MeshAsset::serialize(render::MeshAsset::make_unit_cube());
    EC_CHECK(mesh_bytes.has_value());
    runtime.vfs().put_overlay_file("assets/meshes/cube.mesh", *mesh_bytes);
    MaterialAssetDoc mat_doc;
    mat_doc.name = "HeroMat";
    mat_doc.roughness = 0.3f;
    mat_doc.metallic = 0.7f;
    auto mat_bytes = mat_doc.serialize();
    EC_CHECK(mat_bytes.has_value());
    runtime.vfs().put_overlay_file("assets/mats/hero.mat", *mat_bytes);

    const std::string mesh_guid = "0123456789abcdef0123456789abcdef";
    const std::string mat_guid = "fedcba9876543210fedcba9876543210";
    runtime.assets().bind(mesh_guid, "assets/meshes/cube.mesh", AssetType::Mesh);
    runtime.assets().bind(mat_guid, "assets/mats/hero.mat", AssetType::Material);
    auto mesh_id = runtime.assets().resolve_mesh(mesh_guid);
    EC_CHECK(mesh_id.has_value() && *mesh_id != 0);
    auto mat_id = runtime.assets().resolve_material(mat_guid);
    EC_CHECK(mat_id.has_value() && *mat_id != 0);

    editor::SceneDocument doc;
    SceneEntityTemplate hero;
    hero.name = "Hero";
    hero.has_mesh = true;
    hero.mesh_ref.guid = mesh_guid;
    hero.mesh_ref.path = "assets/meshes/cube.mesh";
    hero.material_ref.guid = mat_guid;
    hero.material_ref.path = "assets/mats/hero.mat";
    doc.entities.push_back(hero);
    auto bytes = doc.serialize();
    EC_CHECK(bytes.has_value());
    EC_CHECK(runtime.open_scene(*bytes));
    const auto rows = runtime.editor().hierarchy();
    EC_CHECK(rows.size() == 1);
    if (!rows.empty()) {
        const auto* mr = runtime.world().try_get<MeshRenderer>(rows.front().id);
        EC_CHECK(mr != nullptr && mr->mesh_id != 0 && mr->material_id != 0);
        const auto* refs = runtime.world().try_get<AssetRefComponent>(rows.front().id);
        EC_CHECK(refs != nullptr);
        if (refs) {
            EC_CHECK(std::string(refs->mesh_guid) == mesh_guid);
            EC_CHECK(std::string(refs->material_guid) == mat_guid);
        }
    }
    auto saved = runtime.editor().capture_scene("Saved").serialize();
    EC_CHECK(saved.has_value());
    if (saved) {
        auto parsed = editor::SceneDocument::deserialize(*saved);
        EC_CHECK(parsed.has_value());
        if (parsed && !parsed->entities.empty()) {
            EC_CHECK(parsed->entities[0].mesh_ref.guid == mesh_guid);
            EC_CHECK(parsed->entities[0].material_ref.guid == mat_guid);
            EC_CHECK(parsed->entities[0].mesh.mesh_id != 0);
        }
    }

    // Moving the asset rebinds the same GUID to the new VFS path; scene GUID resolution follows it.
    runtime.vfs().put_overlay_file("assets/meshes/moved_cube.mesh", *mesh_bytes);
    runtime.assets().bind(mesh_guid, "assets/meshes/moved_cube.mesh", AssetType::Mesh);
    EC_CHECK(runtime.assets().path_for(mesh_guid) == "assets/meshes/moved_cube.mesh");
    editor::SceneDocument moved;
    SceneEntityTemplate hero2;
    hero2.name = "Hero2";
    hero2.mesh_ref.guid = mesh_guid;
    hero2.mesh_ref.path = "assets/meshes/old.mesh";
    moved.entities.push_back(hero2);
    auto moved_bytes = moved.serialize();
    EC_CHECK(moved_bytes.has_value());
    EC_CHECK(runtime.open_scene(*moved_bytes));
    const auto moved_rows = runtime.editor().hierarchy();
    EC_CHECK(moved_rows.size() == 1);
    if (!moved_rows.empty()) {
        const auto* mr2 = runtime.world().try_get<MeshRenderer>(moved_rows.front().id);
        EC_CHECK(mr2 != nullptr && mr2->mesh_id != 0);
    }
    runtime.shutdown();
}

void test_debug_session_controller() {
    using namespace moonlite;
    editor::StudioRuntimeConfig cfg{};
    cfg.width = 320;
    cfg.height = 180;
    cfg.enable_scripting = true;
    cfg.enable_jolt = false;
    editor::StudioRuntime runtime(cfg);
    platform::HeadlessPlatformHost host(platform::ViewportConfig{320, 180, 1.0f, "debug"});
    EC_CHECK(runtime.initialize(host).has_value());
    auto* debug = runtime.debug_session();
    EC_CHECK(debug != nullptr);
    if (!debug) return;

    const char* dbg_src =
        "local M = {}\n"                    // 1
        "function M.on_init(e, dt)\n"     // 2
        "    local a = 10\n"               // 3
        "    persistent.init = a\n"        // 4
        "end\n"                            // 5
        "function M.on_update(dt)\n"      // 6
        "    local x = 41\n"               // 7
        "    local y = x + 1\n"            // 8
        "    persistent.dbg = y\n"         // 9
        "end\n"                            // 10
        "return M\n";
    runtime.vfs().put_overlay_file(
        "scripts/dbg.luau",
        std::vector<std::byte>(reinterpret_cast<const std::byte*>(dbg_src),
                               reinterpret_cast<const std::byte*>(dbg_src) + std::strlen(dbg_src)));
    const EntityId actor = runtime.editor().create_entity(
        "Actor", Transform{{0, 0, 0}, Quat::identity(), {1, 1, 1}, 1});
    (void)actor;

    auto has = [](const std::vector<std::string>& msgs, std::string_view needle) {
        for (const auto& m : msgs) {
            if (m.find(needle) != std::string::npos) return true;
        }
        return false;
    };

    auto init_msgs = debug->handle_request(R"({"seq":1,"type":"request","command":"initialize","arguments":{}})");
    EC_CHECK(has(init_msgs, "\"event\":\"initialized\""));
    auto bp_msgs = debug->handle_request(
        R"({"seq":2,"type":"request","command":"setBreakpoints","arguments":{"source":{"name":"dbg.luau","path":"scripts/dbg.luau"},"breakpoints":[{"line":9}]}})");
    EC_CHECK(has(bp_msgs, "\"verified\":true"));
    auto launch_msgs = debug->handle_request(
        R"({"seq":3,"type":"request","command":"launch","arguments":{"program":"scripts/dbg.luau","function":"on_update","dt":0.0166667}})");
    EC_CHECK(has(launch_msgs, "\"success\":true"));
    EC_CHECK(runtime.is_playing());
    auto cfg_msgs = debug->handle_request(
        R"({"seq":4,"type":"request","command":"configurationDone","arguments":{}})");
    EC_CHECK(has(cfg_msgs, "\"event\":\"stopped\""));
    EC_CHECK(has(cfg_msgs, "\"reason\":\"breakpoint\""));
    EC_CHECK(debug->paused());

    auto stack_msgs = debug->handle_request(
        R"({"seq":5,"type":"request","command":"stackTrace","arguments":{"threadId":1}})");
    EC_CHECK(has(stack_msgs, "\"line\":9"));
    EC_CHECK(has(stack_msgs, "dbg"));
    auto vars_msgs = debug->handle_request(
        R"({"seq":6,"type":"request","command":"variables","arguments":{"variablesReference":1}})");
    EC_CHECK(has(vars_msgs, "\"name\":\"dt\""));
    EC_CHECK(has(vars_msgs, "\"value\":\"0.0166667\""));

    auto cont_msgs = debug->handle_request(
        R"({"seq":7,"type":"request","command":"continue","arguments":{"threadId":1}})");
    EC_CHECK(has(cont_msgs, "\"event\":\"terminated\""));
    EC_CHECK(!debug->paused());
    auto disc_msgs = debug->handle_request(
        R"({"seq":8,"type":"request","command":"disconnect","arguments":{}})");
    EC_CHECK(has(disc_msgs, "\"command\":\"disconnect\""));
    EC_CHECK(!runtime.is_playing());
    EC_CHECK(!debug->paused());
    EC_CHECK(runtime.editor().hierarchy().size() == 1);
    EC_CHECK(runtime.editor().attach_script(runtime.editor().hierarchy().front().id, "dbg"));

    // PIE tick-driven breakpoint: set a breakpoint before Play and poll the async stop event.
    auto init2 = debug->handle_request(R"({"seq":9,"type":"request","command":"initialize","arguments":{}})");
    EC_CHECK(has(init2, "\"event\":\"initialized\""));
    (void)debug->handle_request(
        R"({"seq":10,"type":"request","command":"setBreakpoints","arguments":{"source":{"name":"dbg.luau","path":"scripts/dbg.luau"},"breakpoints":[{"line":4}]}})");
    EC_CHECK(runtime.play_control(1));
    EC_CHECK(debug->paused());
    EC_CHECK(runtime.tick(1.0 / 60.0) >= 0);
    std::string evt;
    bool got_event = false;
    while (debug->poll_event(evt)) {
        if (evt.find("\"event\":\"stopped\"") != std::string::npos &&
            evt.find("\"reason\":\"breakpoint\"") != std::string::npos) {
            got_event = true;
            break;
        }
    }
    EC_CHECK(got_event);
    EC_CHECK(runtime.play_control(0));
    EC_CHECK(!runtime.is_playing());
    EC_CHECK(!debug->paused());
    EC_CHECK(runtime.editor().hierarchy().size() == 1);
    runtime.shutdown();
}

void test_command_service_json_rpc() {
    using namespace moonlite;
    EcsWorld world;
    editor::EditorSession session(world);
    editor::EditorCommandBus bus(world, session);
    editor::EditorCommandService service(bus);

    std::string commands = "[";
    for (int i = 0; i < 10; ++i) {
        if (i > 0) commands += ",";
        commands += "{\"type\":\"EntityCreate\",\"jsonArgs\":{\"name\":\"AI_" +
                    std::to_string(i) + "\",\"position\":[" + std::to_string(i) + ",0,0]}}";
    }
    commands += "]";
    const std::string txn_req =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"command.transaction\",\"params\":{\"label\":\"AI: build arena\",\"commands\":" +
        commands + "}}";
    const std::string txn_resp = service.handle_json_rpc(txn_req);
    EC_CHECK(txn_resp.find("\"ok\":true") != std::string::npos);
    EC_CHECK(txn_resp.find("\"applied\":10") != std::string::npos);
    EC_CHECK(session.hierarchy().size() == 10);

    const std::string state = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":2,"method":"command.state"})");
    EC_CHECK(state.find("\"canUndo\":true") != std::string::npos);
    EC_CHECK(state.find("\"AI: build arena\"") != std::string::npos);
    EC_CHECK(state.find("\"undoLabels\":[\"AI: build arena\"]") != std::string::npos);

    const std::string undo = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":3,"method":"command.undo"})");
    EC_CHECK(undo.find("\"applied\":true") != std::string::npos);
    EC_CHECK(session.hierarchy().empty());
    const std::string redo = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":4,"method":"command.redo"})");
    EC_CHECK(redo.find("\"applied\":true") != std::string::npos);
    EC_CHECK(session.hierarchy().size() == 10);

    const std::string dispatch = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":5,"method":"command.dispatch","params":{"commands":[{"type":"EntityCreate","jsonArgs":{"name":"Solo"}}]}})");
    EC_CHECK(dispatch.find("\"applied\":1") != std::string::npos);
    EC_CHECK(session.hierarchy().size() == 11);

    const std::string bad = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":6,"method":"command.dispatch","params":{"commands":[{"type":"ComponentAdd","entity":{"index":0,"generation":1},"component":"NoSuch"}]}})");
    EC_CHECK(bad.find("-32001") != std::string::npos);
    const std::string unknown = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":7,"method":"nope"})");
    EC_CHECK(unknown.find("-32601") != std::string::npos);
    const std::string notification = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","method":"command.undo"})");
    EC_CHECK(notification.empty());
    EC_CHECK(session.hierarchy().size() == 10);

    const std::string begin = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":8,"method":"command.beginTransaction","params":{"label":"manual"}})");
    EC_CHECK(begin.find("\"ok\":true") != std::string::npos);
    EC_CHECK(bus.in_transaction());
    const std::string commit = service.handle_json_rpc(
        R"({"jsonrpc":"2.0","id":9,"method":"command.commitTransaction"})");
    EC_CHECK(commit.find("\"ok\":true") != std::string::npos);
    EC_CHECK(!bus.in_transaction());
}

void test_asset_manager_async_vfs_request() {
    using namespace moonlite;
    Vfs vfs;
    TaskGraph tasks;
    AssetManager assets(vfs, tasks);
    auto cube = render::MeshAsset::serialize(render::MeshAsset::make_unit_cube());
    EC_CHECK(cube.has_value());
    if (!cube) return;

    auto handle = assets.load_mesh("assets/deferred.mesh", true);
    EC_CHECK(handle.valid());
    tasks.tick();
    EC_CHECK(assets.state(handle) == AssetState::Loading);
    EC_CHECK(assets.loading_count() == 1);

    std::string request;
    EC_CHECK(vfs.pop_async_request(request));
    EC_CHECK(request == "assets/deferred.mesh");
    EC_CHECK(!vfs.pop_async_request(request));

    assets.tick();
    EC_CHECK(assets.state(handle) == AssetState::Loading);
    EC_CHECK(vfs.pop_async_request(request));
    EC_CHECK(request == "assets/deferred.mesh");

    vfs.put_overlay_file("assets/deferred.mesh", *cube);
    assets.tick();
    EC_CHECK(assets.state(handle) == AssetState::Ready);
    EC_CHECK(assets.loading_count() == 0);
    EC_CHECK(assets.get_mesh(handle) != nullptr);

    vfs.remove_overlay_file("assets/deferred.mesh");
    EC_CHECK(assets.invalidate_path("assets/deferred.mesh"));
    EC_CHECK(assets.state(handle) == AssetState::Loading);
    EC_CHECK(vfs.pop_async_request(request));
    EC_CHECK(request == "assets/deferred.mesh");
    vfs.put_overlay_file("assets/deferred.mesh", *cube);
    assets.tick();
    EC_CHECK(assets.state(handle) == AssetState::Ready);

    vfs.request_async_file("scripts/late.luau");
    vfs.request_async_file("scripts/late.luau");
    EC_CHECK(vfs.pending_async_requests() == 1);
    vfs.clear_async_requests();
    EC_CHECK(vfs.pending_async_requests() == 0);
}

void test_worker_platform_host_input() {
    using namespace moonlite;
    platform::WorkerPlatformHost host(platform::ViewportConfig{640, 360, 1.0f, "worker"});
    platform::InputSnapshot in{};
    in.move_x = 1.0f;
    in.move_y = 0.5f;
    in.look_dx = 12.0f;
    in.look_dy = -4.0f;
    in.buttons_mask = platform::InputSnapshot::kBtnFire;
    in.mouse_x = 0.25f;
    in.mouse_y = 0.75f;
    host.push_input(in);
    EC_CHECK(host.poll_events());
    EC_CHECK(host.input_state().pressed_mask == platform::InputSnapshot::kBtnFire);
    EC_CHECK(std::fabs(host.input_state().move_y - 0.5f) < 1e-5f);
    EC_CHECK(host.poll_events());
    EC_CHECK(host.input_state().pressed_mask == 0u);

    // Runtime camera consumes worker input without DOM access.
    editor::StudioRuntimeConfig cfg{};
    cfg.enable_scripting = false;
    editor::StudioRuntime runtime(cfg);
    EC_CHECK(runtime.initialize(host).has_value());
    const Vec3 before = runtime.camera().position;
    (void)runtime.tick(0.5);
    EC_CHECK(Vec3::dot(runtime.camera().position - before,
                       runtime.camera().position - before) > 1e-6f);
    runtime.shutdown();
}

} // namespace

int main() {
    test_editor_session_core();
    test_reflection_and_schema();
    test_editor_command_bus();
    test_mscn_v2_and_prefab();
    test_snapshot_ring();
    test_play_rollback_and_commands();
    test_asset_resolver_and_scene_refs();
    test_debug_session_controller();
    test_command_service_json_rpc();
    test_asset_manager_async_vfs_request();
    test_studio_runtime_headless();
    test_worker_platform_host_input();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nEDITOR CORE FAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ALL EDITOR CORE TESTS PASSED!\n");
    return 0;
}
