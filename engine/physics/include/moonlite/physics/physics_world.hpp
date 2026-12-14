#pragma once

#include "moonlite/core/job_system.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/ecs/world.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace moonlite::physics {

enum class ShapeType : uint8_t {
    Sphere = 0,
    Box = 1,
    Capsule = 2,
};

enum class MotionType : uint8_t {
    Static = 0,
    Dynamic = 1,
    Kinematic = 2,
};

struct BodyDesc {
    EntityId entity{EntityId::null()};
    ShapeType shape{ShapeType::Box};
    MotionType motion{MotionType::Dynamic};
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{Quat::identity()};
    Vec3 half_extents{0.5f, 0.5f, 0.5f}; // For sphere: x=radius; capsule: x=radius, y=half_height
    float mass{1.0f};
    float restitution{0.2f};
};

struct RaycastHit {
    bool hit{false};
    float distance{0.0f};
    uint32_t body_id{0};
    EntityId entity{EntityId::null()};
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

struct RayQuery {
    Ray ray;
    float max_distance{100.0f};
};

struct OverlapQuery {
    Vec3 center;
    float radius{1.0f};
};

struct SweepQuery {
    Vec3 origin;
    Vec3 direction;
    float radius{0.5f};
    float max_distance{10.0f};
};

// Virtual character controller (Jolt CharacterVirtual equivalent)
struct CharacterVirtual {
    Vec3 position{0.0f, 1.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float radius{0.4f};
    float half_height{0.9f};
    bool grounded{false};

    void update(float dt, const Vec3& desired_velocity, float gravity = -9.81f, float floor_y = 0.0f) noexcept;
};

// 3D Physics World with JobSystem integration and batch query APIs (engine_design.md §4.3)
class PhysicsWorld {
public:
    uint32_t create_body(const BodyDesc& desc) noexcept;
    void destroy_body(uint32_t body_id) noexcept;
    void set_linear_velocity(uint32_t body_id, const Vec3& v) noexcept;
    Vec3 get_position(uint32_t body_id) const noexcept;

    void step(float dt, JobSystem* jobs = nullptr) noexcept;
    void sync_to_ecs(EcsWorld& world) noexcept;

    // Batch Query APIs (eliminates per-ray FFI overhead from Luau)
    void raycast_batch(std::span<const RayQuery> queries, std::span<RaycastHit> out_hits, JobSystem* jobs = nullptr) const noexcept;
    uint32_t overlap_sphere(const OverlapQuery& query, std::span<uint32_t> out_body_ids) const noexcept;
    void sweep_batch(std::span<const SweepQuery> queries, std::span<RaycastHit> out_hits) const noexcept;

    void set_gravity(const Vec3& g) noexcept { gravity_ = g; }
    size_t body_count() const noexcept;

private:
    struct Body {
        BodyDesc desc;
        Vec3 linear_vel{0.0f, 0.0f, 0.0f};
        bool alive{false};
    };
    Vec3 gravity_{0.0f, -9.81f, 0.0f};
    std::vector<Body> bodies_{Body{}};
};

} // namespace moonlite::physics
