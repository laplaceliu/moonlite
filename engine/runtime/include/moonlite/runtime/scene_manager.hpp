#pragma once

#include "moonlite/anim/animator.hpp"
#include "moonlite/audio/audio_engine.hpp"
#include "moonlite/core/error.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/physics/physics_world.hpp"
#include "moonlite/runtime/material_asset.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite {

// ---- Scene component descriptors (serialized in ".scene" v2) ----

struct ScenePhysicsBody {
    uint8_t shape{1};      // physics::ShapeType
    uint8_t motion{0};     // physics::MotionType
    uint8_t is_sensor{0};
    uint8_t _pad{0};
    Vec3 half_extents{0.5f, 0.5f, 0.5f};
    float mass{1.0f};
    float restitution{0.2f};
};

struct SceneLight {
    Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity{1.0f};
    float radius{10.0f};
    uint8_t enabled{1};
};

struct SceneAudioEmitter {
    float gain{1.0f};
    float frequency_hz{440.0f};
    float min_distance{1.0f};
    float max_distance{50.0f};
    uint8_t loop{0};
};

struct SceneAnimator {
    uint32_t animator_id{0}; // anim::AnimatorRegistry handle
    float speed{1.0f};
    std::string initial_state;
};

struct SceneScript {
    std::string module; // VFS require module name
};

struct SceneEntityTemplate {
    std::string name;
    int32_t parent_index{-1}; // index into entities[] or -1 for root
    Transform transform{};

    bool has_mesh{false};
    MeshRenderer mesh{};

    bool has_material{false};
    RenderMaterial material{};

    bool has_velocity{false};
    Velocity velocity{};

    bool has_physics_body{false};
    ScenePhysicsBody physics_body{};

    bool has_light{false};
    SceneLight light{};

    bool has_audio_emitter{false};
    SceneAudioEmitter audio_emitter{};

    bool has_animator{false};
    SceneAnimator animator{};

    bool has_script{false};
    SceneScript script{};

    // Optional named ".mat" reference resolved through MaterialRegistry at spawn time.
    std::string material_name;
};

struct Prefab {
    std::string name;
    std::vector<SceneEntityTemplate> entities;
};

struct SceneAsset {
    static constexpr uint32_t kMagic = 0x43534C4Du; // "MLSC"
    static constexpr uint32_t kVersion = 2u;

    std::string name;
    std::vector<SceneEntityTemplate> entities;

    std::vector<std::byte> serialize_binary() const noexcept;
    // Accepts v1 (mesh/material/velocity only) and v2 documents.
    static Result<SceneAsset> deserialize_binary(std::span<const std::byte> data) noexcept;
};

// Subsystems used while instantiating / releasing scene entities. All optional:
// with a default-constructed context only pure ECS components are created.
struct SceneSpawnContext {
    physics::PhysicsWorld* physics{nullptr};
    audio::AudioEngine* audio{nullptr};
    anim::AnimatorRegistry* animators{nullptr};
    MaterialRegistry* materials{nullptr};
};

// Runtime Scene & Prefab lifecycle manager:
// supports additive scene loading, scene switching with cleanup, and hierarchical Prefab instantiation.
class SceneManager {
public:
    SceneManager() noexcept = default;

    std::vector<EntityId> instantiate_prefab(EcsWorld& world,
                                             const Prefab& prefab,
                                             const Vec3& offset = {0.0f, 0.0f, 0.0f},
                                             EntityId root_parent = EntityId::null(),
                                             const SceneSpawnContext& ctx = {}) noexcept;

    std::vector<EntityId> load_additive(EcsWorld& world, const SceneAsset& scene,
                                        const SceneSpawnContext& ctx = {}) noexcept;
    std::vector<EntityId> switch_scene(EcsWorld& world, const SceneAsset& scene,
                                       const SceneSpawnContext& ctx = {}) noexcept;
    void unload_scene(EcsWorld& world, std::string_view scene_name,
                      const SceneSpawnContext& ctx = {}) noexcept;
    void unload_all(EcsWorld& world, const SceneSpawnContext& ctx = {}) noexcept;

    const std::string& active_scene() const noexcept { return active_scene_; }
    size_t loaded_scene_count() const noexcept { return loaded_scenes_.size(); }
    size_t scene_entity_count(std::string_view scene_name) const noexcept;

private:
    std::vector<EntityId> spawn_templates(EcsWorld& world,
                                          std::span<const SceneEntityTemplate> templates,
                                          const Vec3& offset,
                                          EntityId root_parent,
                                          const SceneSpawnContext& ctx) noexcept;
    static void release_entity_resources(EcsWorld& world, EntityId id, const SceneSpawnContext& ctx) noexcept;

    std::string active_scene_;
    std::unordered_map<std::string, std::vector<EntityId>> loaded_scenes_;
};

} // namespace moonlite
