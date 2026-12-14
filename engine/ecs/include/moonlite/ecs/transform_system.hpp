#pragma once

#include "moonlite/core/math.hpp"
#include "moonlite/ecs/world.hpp"

#include <cstdint>
#include <vector>

namespace moonlite {

struct GpuTransformEntry {
    Mat4 world_matrix{Mat4::identity()};
    uint32_t entity_bits{0};
    uint32_t flags{0};
    uint32_t _pad[2]{};
};
static_assert(sizeof(GpuTransformEntry) == 80);

// Hierarchical TransformSystem with double-buffered GPU instance output & zero-alloc scratch
class TransformSystem {
public:
    void update(EcsWorld& world) noexcept;

    const std::vector<GpuTransformEntry>& front_buffer() const noexcept {
        return buffers_[front_idx_];
    }

    uint32_t active_instance_count() const noexcept {
        return static_cast<uint32_t>(buffers_[front_idx_].size());
    }

    struct ChildNode {
        EntityId id;
        EntityId parent;
        uint16_t depth;
        Transform* local;
        WorldTransform* world_t;
    };

private:
    std::vector<GpuTransformEntry> buffers_[2];
    std::vector<ChildNode> child_scratch_;
    uint8_t front_idx_{0};
};

// C++ bulk movement/velocity integration system (engine_design.md §5)
class MovementSystem {
public:
    static uint32_t integrate_velocities(EcsWorld& world, float dt) noexcept;
};

} // namespace moonlite
