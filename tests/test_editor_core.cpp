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
    test_studio_runtime_headless();
    test_worker_platform_host_input();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nEDITOR CORE FAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ALL EDITOR CORE TESTS PASSED!\n");
    return 0;
}
