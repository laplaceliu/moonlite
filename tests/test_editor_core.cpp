#include "moonlite/editor/editor_core.hpp"
#include "moonlite/editor/studio_runtime.hpp"
#include "moonlite/ecs/components.hpp"
#include "moonlite/platform/platform_host.hpp"
#include "moonlite/platform/worker_platform_host.hpp"

#include <cmath>
#include <cstdio>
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

    runtime.shutdown();
    EC_CHECK(!runtime.initialized());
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
    test_studio_runtime_headless();
    test_worker_platform_host_input();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nEDITOR CORE FAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("ALL EDITOR CORE TESTS PASSED!\n");
    return 0;
}
