#pragma once

#include "moonlite/core/job_system.hpp"
#include "moonlite/core/math.hpp"
#include "moonlite/ecs/world.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace moonlite::physics {

enum class ShapeType : uint8_t {
    Sphere = 0,
    Box = 1,
    Capsule = 2,
    Mesh = 3,
    ConvexHull = 4,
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
    Vec3 half_extents{0.5f, 0.5f, 0.5f}; // Sphere: x=radius; Capsule: x=radius, y=half_height
    float mass{1.0f};
    float restitution{0.2f};
    bool is_sensor{false};
    std::vector<Vec3> mesh_vertices{};
    std::vector<uint32_t> mesh_indices{};
};

enum class CollisionEventType : uint8_t {
    Enter = 0,
    Stay = 1,
    Exit = 2,
};

struct CollisionEvent {
    EntityId entity_a{EntityId::null()};
    EntityId entity_b{EntityId::null()};
    uint32_t body_a{0};
    uint32_t body_b{0};
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    float impulse{0.0f};
    CollisionEventType type{CollisionEventType::Enter};
    bool is_sensor{false};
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

class PhysicsWorld;

// Virtual character controller backed by JPH::CharacterVirtual when bound to PhysicsWorld
struct CharacterVirtual {
    Vec3 position{0.0f, 1.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float radius{0.4f};
    float half_height{0.9f};
    bool grounded{false};

    void update(float dt, const Vec3& desired_velocity, float gravity = -9.81f, float floor_y = 0.0f) noexcept;
    void update_in_world(PhysicsWorld& world, float dt, const Vec3& desired_velocity, float gravity = -9.81f) noexcept;
};

// 3D Physics World backed by JoltPhysics + JobSystem (engine_design.md §4.3)
class PhysicsWorld {
public:
    explicit PhysicsWorld(JobSystem* external_jobs = nullptr) noexcept;
    ~PhysicsWorld() noexcept;

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    uint32_t create_body(const BodyDesc& desc) noexcept;
    void destroy_body(uint32_t body_id) noexcept;
    // Destroys every body and resets body slots/contact map (used by Play-Mode rollback).
    void clear() noexcept;
    void set_linear_velocity(uint32_t body_id, const Vec3& v) noexcept;
    void set_angular_velocity(uint32_t body_id, const Vec3& w) noexcept;
    void add_force(uint32_t body_id, const Vec3& force) noexcept;
    void add_impulse(uint32_t body_id, const Vec3& impulse) noexcept;
    Vec3 get_position(uint32_t body_id) const noexcept;
    Vec3 get_linear_velocity(uint32_t body_id) const noexcept;

    void step(float dt, JobSystem* jobs = nullptr) noexcept;
    void sync_to_ecs(EcsWorld& world) noexcept;
    std::vector<CollisionEvent> drain_collision_events() noexcept;

    // Batch Query APIs (eliminates per-ray FFI overhead from Luau)
    void raycast_batch(std::span<const RayQuery> queries, std::span<RaycastHit> out_hits, JobSystem* jobs = nullptr) const noexcept;
    uint32_t overlap_sphere(const OverlapQuery& query, std::span<uint32_t> out_body_ids) const noexcept;
    void sweep_batch(std::span<const SweepQuery> queries, std::span<RaycastHit> out_hits) const noexcept;

    void set_gravity(const Vec3& g) noexcept;
    size_t body_count() const noexcept;
    bool using_jolt() const noexcept;

    struct Impl;
    Impl* impl() noexcept { return impl_.get(); }

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace moonlite::physics
