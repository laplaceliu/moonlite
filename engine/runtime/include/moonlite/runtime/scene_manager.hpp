#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/ecs/world.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace moonlite {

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
};

struct Prefab {
    std::string name;
    std::vector<SceneEntityTemplate> entities;
};

struct SceneAsset {
    std::string name;
    std::vector<SceneEntityTemplate> entities;

    std::vector<std::byte> serialize_binary() const noexcept;
    static Result<SceneAsset> deserialize_binary(std::span<const std::byte> data) noexcept;
};

// Runtime Scene & Prefab lifecycle manager:
// supports additive scene loading, scene switching with cleanup, and hierarchical Prefab instantiation.
class SceneManager {
public:
    SceneManager() noexcept = default;

    std::vector<EntityId> instantiate_prefab(EcsWorld& world,
                                             const Prefab& prefab,
                                             const Vec3& offset = {0.0f, 0.0f, 0.0f},
                                             EntityId root_parent = EntityId::null()) noexcept;

    std::vector<EntityId> load_additive(EcsWorld& world, const SceneAsset& scene) noexcept;
    std::vector<EntityId> switch_scene(EcsWorld& world, const SceneAsset& scene) noexcept;
    void unload_scene(EcsWorld& world, std::string_view scene_name) noexcept;
    void unload_all(EcsWorld& world) noexcept;

    const std::string& active_scene() const noexcept { return active_scene_; }
    size_t loaded_scene_count() const noexcept { return loaded_scenes_.size(); }
    size_t scene_entity_count(std::string_view scene_name) const noexcept;

private:
    std::vector<EntityId> spawn_templates(EcsWorld& world,
                                          std::span<const SceneEntityTemplate> templates,
                                          const Vec3& offset,
                                          EntityId root_parent) noexcept;

    std::string active_scene_;
    std::unordered_map<std::string, std::vector<EntityId>> loaded_scenes_;
};

} // namespace moonlite
