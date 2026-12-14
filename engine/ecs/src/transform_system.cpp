#include "moonlite/ecs/transform_system.hpp"

#include <algorithm>

namespace moonlite {

void TransformSystem::update(EcsWorld& world) noexcept {
    const uint8_t back_idx = static_cast<uint8_t>(1u - front_idx_);
    auto& gpu_out = buffers_[back_idx];
    gpu_out.clear();

    // Pass 1: Entities without Parent (roots)
    world.each<Transform, WorldTransform>([&](EntityId id, Transform& t, WorldTransform& wt) {
        if (world.try_get<Parent>(id) != nullptr) return;
        wt.matrix = Mat4::from_trs(t.position, t.rotation, t.scale);
        t.dirty = 0;
        gpu_out.push_back(GpuTransformEntry{wt.matrix, static_cast<uint32_t>(id.to_bits()), 0, {}});
    });

    // Pass 2: Child entities sorted by topological depth
    struct ChildNode {
        EntityId id;
        EntityId parent;
        uint16_t depth;
        Transform* local;
        WorldTransform* world_t;
    };
    std::vector<ChildNode> children;
    world.each<Transform, WorldTransform, Parent>([&](EntityId id, Transform& t, WorldTransform& wt, Parent& p) {
        children.push_back(ChildNode{id, p.entity, p.depth, &t, &wt});
    });

    std::sort(children.begin(), children.end(), [](const ChildNode& a, const ChildNode& b) {
        return a.depth < b.depth;
    });

    for (const ChildNode& c : children) {
        const Mat4 local_m = Mat4::from_trs(c.local->position, c.local->rotation, c.local->scale);
        if (const auto* parent_wt = world.try_get<WorldTransform>(c.parent)) {
            c.world_t->matrix = parent_wt->matrix * local_m;
        } else {
            c.world_t->matrix = local_m;
        }
        c.local->dirty = 0;
        gpu_out.push_back(GpuTransformEntry{c.world_t->matrix, static_cast<uint32_t>(c.id.to_bits()), 0, {}});
    }

    front_idx_ = back_idx;
}

} // namespace moonlite
