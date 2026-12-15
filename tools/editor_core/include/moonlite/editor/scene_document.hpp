#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/ecs/world.hpp"
#include "moonlite/runtime/scene_manager.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::editor {

// Editor-side scene document; serialized through the runtime's SceneAsset binary format so
// the runtime and editor share one ".scene" wire model.
struct SceneDocument {
    std::string name{"MainScene"};
    std::vector<SceneEntityTemplate> entities;

    SceneAsset to_scene_asset() const noexcept;
    static SceneDocument from_scene_asset(const SceneAsset& asset) noexcept;

    static SceneDocument capture_from_world(EcsWorld& world, std::string scene_name = "Scene") noexcept;
    void restore_to_world(EcsWorld& world) const noexcept;
    std::vector<EntityId> restore_to_world_ids(EcsWorld& world) const noexcept;
    Result<std::vector<std::byte>> serialize() const noexcept;
    static Result<SceneDocument> deserialize(std::span<const std::byte> data) noexcept;
};

} // namespace moonlite::editor
